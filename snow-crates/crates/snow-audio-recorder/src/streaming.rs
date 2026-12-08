use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Arc, Mutex, OnceLock};
use std::thread::JoinHandle;
use std::time::{Duration, Instant};

use crate::backend::{AudioRecorderEngine, EngineEvent};
use crate::error::{AudioError, AudioResult, RecvError, RecvTimeoutError, TryRecvError};
use crate::packet::{AudioEvent, AudioPacket};
use crate::session::AudioStreamConfig;
use crate::{AudioControlHandle, AudioSourceKind, control::GainProcessor};
use snow_core::recording_clock::RecordingClock;
use snow_core::stream_queue::StreamQueue;

#[derive(Debug)]
pub struct AudioStreamStats {
    pub packets_captured: AtomicU64,
    pub packets_dropped: AtomicU64,
    pub frames_captured: AtomicU64,
    pub frames_dropped: AtomicU64,
    pub source_restarts: AtomicU64,
    pub errors_recovered: AtomicU64,
    pub buffer_fill: AtomicU64,
}

impl Default for AudioStreamStats {
    fn default() -> Self {
        Self {
            packets_captured: AtomicU64::new(0),
            packets_dropped: AtomicU64::new(0),
            frames_captured: AtomicU64::new(0),
            frames_dropped: AtomicU64::new(0),
            source_restarts: AtomicU64::new(0),
            errors_recovered: AtomicU64::new(0),
            buffer_fill: AtomicU64::new(0),
        }
    }
}

#[derive(Clone, Debug, Default)]
pub struct AudioStreamStatsSnapshot {
    pub packets_captured: u64,
    pub packets_dropped: u64,
    pub frames_captured: u64,
    pub frames_dropped: u64,
    pub source_restarts: u64,
    pub errors_recovered: u64,
    pub buffer_fill: u64,
}

impl AudioStreamStats {
    pub fn snapshot(&self) -> AudioStreamStatsSnapshot {
        AudioStreamStatsSnapshot {
            packets_captured: self.packets_captured.load(Ordering::Relaxed),
            packets_dropped: self.packets_dropped.load(Ordering::Relaxed),
            frames_captured: self.frames_captured.load(Ordering::Relaxed),
            frames_dropped: self.frames_dropped.load(Ordering::Relaxed),
            source_restarts: self.source_restarts.load(Ordering::Relaxed),
            errors_recovered: self.errors_recovered.load(Ordering::Relaxed),
            buffer_fill: self.buffer_fill.load(Ordering::Relaxed),
        }
    }
}

#[derive(Clone, Copy, Debug)]
enum StreamStop {
    Drain(Instant),
    Discard,
}

impl StreamStop {
    fn requested(local: &OnceLock<Self>, recording: Option<&OnceLock<Instant>>) -> Option<Self> {
        let accepted = recording.and_then(OnceLock::get).copied();
        match (local.get().copied(), accepted) {
            (Some(Self::Drain(a)), Some(b)) => Some(Self::Drain(a.min(b))),
            (Some(request), _) => Some(request),
            (None, boundary) => boundary.map(Self::Drain),
        }
    }
}

#[derive(Clone, Copy)]
enum StreamPause {
    Delivery,
    Recording(Instant),
}

enum PauseSource {
    Manual(Option<StreamPause>),
    Clock(RecordingClock),
}

impl PauseSource {
    fn observed(&self) -> Option<StreamPause> {
        match self {
            Self::Clock(clock) => clock.paused_at().map(StreamPause::Recording),
            Self::Manual(paused) => *paused,
        }
    }
}

pub struct AudioStreamHandle {
    queue: Arc<StreamQueue<AudioEvent>>,
    stop_request: Arc<OnceLock<StreamStop>>,
    recording_stop: Option<Arc<OnceLock<Instant>>>,
    pause: Arc<Mutex<PauseSource>>,
    stats: Arc<AudioStreamStats>,
    join_handle: Option<JoinHandle<()>>,
    buffer_depth: usize,
    control: AudioControlHandle,
}

impl AudioStreamHandle {
    pub(crate) fn start(
        engine: Box<dyn AudioRecorderEngine>,
        config: AudioStreamConfig,
    ) -> AudioResult<Self> {
        let control = AudioControlHandle::new();
        config
            .cancellation
            .commit(|| control.initialize_sources(config.system.enabled, config.microphone.enabled))
            .map_err(|_| AudioError::Canceled)?;
        Self::start_with_controls(engine, config, control)
    }

    pub(crate) fn start_with_controls(
        mut engine: Box<dyn AudioRecorderEngine>,
        config: AudioStreamConfig,
        control: AudioControlHandle,
    ) -> AudioResult<Self> {
        if config.cancellation.is_canceled() {
            control.mark_stopped();
            return Err(AudioError::Canceled);
        }
        let buffer_depth = config.event_buffer_depth;
        let queue = Arc::new(StreamQueue::new(buffer_depth));
        let stop_request = Arc::new(OnceLock::new());
        let pause = Arc::new(Mutex::new(PauseSource::Manual(None)));
        let stats = Arc::new(AudioStreamStats::default());

        let worker_queue = Arc::clone(&queue);
        let worker_stop = Arc::clone(&stop_request);
        let worker_pause = Arc::clone(&pause);
        let worker_stats = Arc::clone(&stats);
        let worker_config = config.clone();
        let worker_control = control.clone();

        let join_handle = std::thread::Builder::new()
            .name("snow-audio-stream".into())
            .spawn(move || {
                snow_core::qos::apply_current_thread();
                stream_loop_with_controls(
                    &mut engine,
                    &worker_config,
                    &worker_queue,
                    &worker_stop,
                    &worker_pause,
                    &worker_stats,
                    &worker_control,
                );
            })
            .map_err(|err| {
                AudioError::platform(anyhow::anyhow!(
                    "failed to spawn audio stream thread: {err}"
                ))
            })?;

        Ok(Self {
            queue,
            stop_request,
            recording_stop: config.recording_stop,
            pause,
            stats,
            join_handle: Some(join_handle),
            buffer_depth,
            control,
        })
    }

    fn update_buffer_fill(&self, len: usize) {
        self.stats.buffer_fill.store(len as u64, Ordering::Release);
    }

    fn map_recv_outcome<E>(
        &self,
        outcome: Result<(AudioEvent, usize), E>,
    ) -> Result<AudioEvent, E> {
        outcome.map(|(event, len)| {
            self.update_buffer_fill(len);
            event
        })
    }

    fn join_worker(&mut self) {
        if let Some(join_handle) = self.join_handle.take() {
            let _ = join_handle.join();
        }
    }

    pub fn recv(&self) -> Result<AudioEvent, RecvError> {
        self.map_recv_outcome(self.queue.recv().map_err(map_recv_error))
    }

    pub fn try_recv(&self) -> Result<AudioEvent, TryRecvError> {
        self.map_recv_outcome(self.queue.try_recv().map_err(map_try_recv_error))
    }

    pub fn recv_timeout(&self, timeout: Duration) -> Result<AudioEvent, RecvTimeoutError> {
        self.map_recv_outcome(
            self.queue
                .recv_timeout(timeout)
                .map_err(map_recv_timeout_error),
        )
    }

    pub fn stop(&self) {
        self.stop_request
            .get_or_init(|| StreamStop::Drain(Instant::now()));
    }

    pub fn pause(&self) {
        *self.pause.lock().unwrap() = PauseSource::Manual(Some(StreamPause::Delivery));
    }

    /// Deliver delayed packets that can contain audio captured before Pause.
    /// The recording sink clips them against its recording clock.
    pub fn pause_recording_at(&self, at: Instant) {
        *self.pause.lock().unwrap() = PauseSource::Manual(Some(StreamPause::Recording(at)));
    }

    /// Follow the controller clock for delayed packets across Pause and Resume.
    pub fn follow_recording_clock(&self, clock: &RecordingClock) {
        *self.pause.lock().unwrap() = PauseSource::Clock(clock.clone());
    }

    pub fn resume(&self) {
        *self.pause.lock().unwrap() = PauseSource::Manual(None);
    }

    pub fn is_paused(&self) -> bool {
        self.pause.lock().unwrap().observed().is_some()
    }

    pub fn is_running(&self) -> bool {
        self.join_handle.as_ref().is_some_and(|j| !j.is_finished())
    }

    pub fn stats(&self) -> &Arc<AudioStreamStats> {
        &self.stats
    }

    pub fn control(&self) -> AudioControlHandle {
        self.control.clone()
    }

    pub fn buffer_fill_percent(&self) -> f64 {
        if self.buffer_depth == 0 {
            return 0.0;
        }
        let fill = self.stats.buffer_fill.load(Ordering::Relaxed);
        (fill as f64 / self.buffer_depth as f64).min(1.0)
    }

    pub fn stop_and_drain(self) -> Vec<AudioEvent> {
        self.stop_and_drain_at(Instant::now())
    }

    /// Preserve buffered input through the recorder's accepted stop boundary.
    pub fn stop_and_drain_at(mut self, stopped_at: Instant) -> Vec<AudioEvent> {
        self.stop_request
            .get_or_init(|| StreamStop::Drain(stopped_at));
        self.join_worker();
        let mut events = self.queue.drain();
        if let Some(StreamStop::Drain(at)) =
            StreamStop::requested(&self.stop_request, self.recording_stop.as_deref())
        {
            events.retain_mut(|event| event.truncate_at(at));
        }
        events
    }
}

impl Drop for AudioStreamHandle {
    fn drop(&mut self) {
        let _ = self.stop_request.set(StreamStop::Discard);
        self.join_worker();
        self.queue.close();
    }
}

impl snow_core::streaming::StreamHandle<AudioEvent> for AudioStreamHandle {
    type RecvError = crate::error::RecvError;
    type TryRecvError = crate::error::TryRecvError;
    type RecvTimeoutError = crate::error::RecvTimeoutError;

    fn recv(&self) -> Result<AudioEvent, Self::RecvError> {
        self.recv()
    }

    fn try_recv(&self) -> Result<AudioEvent, Self::TryRecvError> {
        self.try_recv()
    }

    fn recv_timeout(&self, timeout: Duration) -> Result<AudioEvent, Self::RecvTimeoutError> {
        self.recv_timeout(timeout)
    }

    fn stop(&self) {
        self.stop()
    }

    fn pause(&self) {
        self.pause()
    }

    fn resume(&self) {
        self.resume()
    }

    fn is_paused(&self) -> bool {
        self.is_paused()
    }

    fn is_running(&self) -> bool {
        self.is_running()
    }
}

impl snow_core::streaming::StreamStats for AudioStreamHandle {
    fn snapshot(&self) -> snow_core::streaming::StreamStatsSnapshot {
        snow_core::streaming::StreamStatsSnapshot {
            total_events: self.stats.packets_captured.load(Ordering::Relaxed),
            dropped_events: self.stats.packets_dropped.load(Ordering::Relaxed),
            buffer_fill_ratio: self.buffer_fill_percent(),
        }
    }
}

#[cfg(test)]
fn stream_loop(
    engine: &mut Box<dyn AudioRecorderEngine>,
    config: &AudioStreamConfig,
    queue: &StreamQueue<AudioEvent>,
    stop: &OnceLock<StreamStop>,
    pause: &Mutex<PauseSource>,
    stats: &AudioStreamStats,
) {
    stream_loop_with_controls(
        engine,
        config,
        queue,
        stop,
        pause,
        stats,
        &AudioControlHandle::new(),
    );
}

fn stream_loop_with_controls(
    engine: &mut Box<dyn AudioRecorderEngine>,
    config: &AudioStreamConfig,
    queue: &StreamQueue<AudioEvent>,
    stop: &OnceLock<StreamStop>,
    pause: &Mutex<PauseSource>,
    stats: &AudioStreamStats,
    control: &AudioControlHandle,
) {
    let requested_stop = || StreamStop::requested(stop, config.recording_stop.as_deref());
    let mut tail = Vec::new();
    let mut consecutive_errors = 0usize;
    let mut was_paused = false;
    let mut pause_started: Option<Instant> = None;
    let mut processors = [
        GainProcessor::new(control.gain_db(AudioSourceKind::System)),
        GainProcessor::new(control.gain_db(AudioSourceKind::Microphone)),
    ];

    loop {
        if config.cancellation.is_canceled() {
            break;
        }
        let drain_at = match requested_stop() {
            Some(StreamStop::Discard) => break,
            Some(StreamStop::Drain(at)) => Some(at),
            None => None,
        };

        let paused = pause.lock().unwrap().observed();
        if let Some(state) = paused {
            if !was_paused {
                let at = match state {
                    StreamPause::Delivery => Instant::now(),
                    StreamPause::Recording(at) => at,
                };
                pause_started = Some(at);
                push_event_with_drop_notice(queue, stats, AudioEvent::Paused { at });
                was_paused = true;
            }
            if drain_at.is_none()
                && matches!(state, StreamPause::Delivery)
                && !control.any_metering()
            {
                std::thread::sleep(Duration::from_millis(25));
                continue;
            }
        }

        if was_paused && paused.is_none() {
            let now = Instant::now();
            let gap = pause_started
                .map(|started| now.saturating_duration_since(started))
                .unwrap_or(Duration::ZERO);
            push_event_with_drop_notice(queue, stats, AudioEvent::Resumed { at: now, gap });
            was_paused = false;
            pause_started = None;
        }

        let polled = match drain_at {
            Some(at) => Ok(EngineEvent::Events(engine.drain_pending(at))),
            None => engine.poll(Duration::from_millis(100)),
        };
        if config.cancellation.is_canceled() {
            continue;
        }
        if let Some(states) = engine.source_states()
            && config
                .cancellation
                .commit(|| {
                    for (source, status) in [AudioSourceKind::System, AudioSourceKind::Microphone]
                        .into_iter()
                        .zip(states)
                    {
                        control.set_source_status(source, status);
                    }
                })
                .is_err()
        {
            continue;
        }
        match polled {
            Ok(EngineEvent::Idle) => {}
            Ok(EngineEvent::Events(events)) => {
                consecutive_errors = 0;
                for mut event in events {
                    let measurement = if let AudioEvent::Packet(packet) = &mut event {
                        processors[crate::control::source_index(packet.source)]
                            .process(packet, control)
                            .map(|measurement| (packet.source, measurement))
                    } else {
                        None
                    };
                    match &event {
                        AudioEvent::Packet(packet) => {
                            stats.packets_captured.fetch_add(1, Ordering::Relaxed);
                            stats
                                .frames_captured
                                .fetch_add(packet.frames as u64, Ordering::Relaxed);
                        }
                        AudioEvent::SourceRestarted { .. } => {
                            stats.source_restarts.fetch_add(1, Ordering::Relaxed);
                        }
                        _ => {}
                    }
                    if config
                        .cancellation
                        .commit(|| {
                            // Buffered PCM can outlive a failed endpoint. Publishing
                            // its meter during Stop would mark that endpoint Ready again.
                            if let Some((source, measurement)) = measurement
                                && requested_stop().is_none()
                            {
                                control.publish(
                                    source,
                                    measurement.peak,
                                    measurement.clipped,
                                    measurement.at,
                                );
                            }
                            let paused = pause.lock().unwrap().observed();
                            let deliver = match (&event, paused) {
                                (AudioEvent::Packet(packet), Some(StreamPause::Recording(at))) => {
                                    packet.start_capture_time().is_some_and(|start| start < at)
                                }
                                (AudioEvent::Packet(_), Some(StreamPause::Delivery)) => false,
                                _ => true,
                            };
                            if deliver {
                                match requested_stop() {
                                    Some(StreamStop::Drain(at)) if event.truncate_at(at) => {
                                        tail.push(event)
                                    }
                                    Some(_) => {}
                                    None => push_event_with_drop_notice(queue, stats, event),
                                }
                            }
                        })
                        .is_err()
                    {
                        break;
                    }
                }
            }
            Err(err) if err.is_retryable() => {
                consecutive_errors += 1;
                stats.errors_recovered.fetch_add(1, Ordering::Relaxed);
                if consecutive_errors >= config.max_consecutive_errors {
                    let _ = config.cancellation.commit(|| control.mark_error(&err));
                    emit_terminal_error(queue, stats, &err);
                    break;
                }
                std::thread::sleep(Duration::from_millis(16));
                continue;
            }
            Err(err) => {
                let _ = config.cancellation.commit(|| control.mark_error(&err));
                emit_terminal_error(queue, stats, &err);
                break;
            }
        }
        if drain_at.is_some() && !config.cancellation.is_canceled() {
            break;
        }
    }

    control.mark_stopped();
    if config.cancellation.is_canceled() {
        tail.clear();
        emit_terminal_error(queue, stats, &AudioError::Canceled);
    }
    tail.push(AudioEvent::StreamEnded);
    queue.close_with_tail(tail);
}

fn push_event_with_drop_notice(
    queue: &StreamQueue<AudioEvent>,
    stats: &AudioStreamStats,
    event: AudioEvent,
) {
    let outcome = queue.push(event);
    store_buffer_fill(stats, outcome.data_len);

    if let Some(dropped) = outcome.dropped {
        handle_drop_notice(queue, stats, dropped);
    }
}

fn emit_terminal_error(
    queue: &StreamQueue<AudioEvent>,
    stats: &AudioStreamStats,
    err: &AudioError,
) {
    push_event_with_drop_notice(queue, stats, AudioEvent::Error(err.clone()));
}

fn dropped_packet_info(event: &AudioEvent) -> Option<(crate::packet::AudioSourceKind, u64)> {
    match event {
        AudioEvent::Packet(AudioPacket { source, frames, .. }) => Some((*source, *frames as u64)),
        _ => None,
    }
}

fn store_buffer_fill(stats: &AudioStreamStats, len: usize) {
    stats.buffer_fill.store(len as u64, Ordering::Release);
}

fn handle_drop_notice(
    queue: &StreamQueue<AudioEvent>,
    stats: &AudioStreamStats,
    dropped: AudioEvent,
) {
    let Some((source, dropped_frames)) = dropped_packet_info(&dropped) else {
        return;
    };

    record_dropped_packet(stats, dropped_frames);
    let notice_outcome = queue.push(AudioEvent::PacketDropped {
        source,
        dropped_frames,
    });
    store_buffer_fill(stats, notice_outcome.data_len);

    if let Some(secondary_dropped) = notice_outcome
        .dropped
        .and_then(|event| dropped_packet_info(&event))
    {
        let (_, secondary_dropped_frames) = secondary_dropped;
        record_dropped_packet(stats, secondary_dropped_frames);
    }
}

fn record_dropped_packet(stats: &AudioStreamStats, dropped_frames: u64) {
    stats.packets_dropped.fetch_add(1, Ordering::Relaxed);
    stats
        .frames_dropped
        .fetch_add(dropped_frames, Ordering::Relaxed);
}

fn map_recv_error(_: snow_core::error::RecvError) -> RecvError {
    RecvError
}

fn map_try_recv_error(err: snow_core::error::TryRecvError) -> TryRecvError {
    match err {
        snow_core::error::TryRecvError::Empty => TryRecvError::Empty,
        snow_core::error::TryRecvError::Disconnected => TryRecvError::Closed,
    }
}

fn map_recv_timeout_error(err: snow_core::error::RecvTimeoutError) -> RecvTimeoutError {
    match err {
        snow_core::error::RecvTimeoutError::Timeout => RecvTimeoutError::Timeout,
        snow_core::error::RecvTimeoutError::Disconnected => RecvTimeoutError::Closed,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    use crate::backend::EngineEvent;
    use crate::error::{AudioError, AudioResult};
    use crate::format::AudioFormat;
    use crate::packet::{AudioPacket, AudioPacketMetadata, AudioSourceKind};

    fn packet(seq: u64) -> AudioPacket {
        AudioPacket {
            source: AudioSourceKind::System,
            format: AudioFormat::new(48_000, 2),
            frames: 480,
            data: vec![0; 480 * 2],
            metadata: AudioPacketMetadata {
                sequence: seq,
                ..Default::default()
            },
        }
    }

    #[test]
    fn canceled_stream_never_polls_or_publishes_audio_even_while_paused() {
        struct NeverPoll;
        impl AudioRecorderEngine for NeverPoll {
            fn poll(&mut self, _: Duration) -> AudioResult<EngineEvent> {
                panic!("canceled engine was polled")
            }
        }
        let mut engine: Box<dyn AudioRecorderEngine> = Box::new(NeverPoll);
        let config = AudioStreamConfig::default();
        config.cancellation.cancel();
        let queue = StreamQueue::new(1);
        stream_loop(
            &mut engine,
            &config,
            &queue,
            &OnceLock::new(),
            &Mutex::new(PauseSource::Manual(Some(StreamPause::Delivery))),
            &AudioStreamStats::default(),
        );
        assert!(matches!(
            queue.try_recv(),
            Ok((AudioEvent::Error(AudioError::Canceled), _))
        ));
        assert!(!AudioError::Canceled.is_retryable());
    }

    #[test]
    fn cancellation_during_poll_precedes_backlog_and_discards_late_packets() {
        struct CancelDuringPoll(snow_core::cancellation::CancellationToken);
        impl AudioRecorderEngine for CancelDuringPoll {
            fn poll(&mut self, _: Duration) -> AudioResult<EngineEvent> {
                self.0.cancel();
                Ok(EngineEvent::Events(vec![AudioEvent::Packet(packet(1))]))
            }
        }
        let config = AudioStreamConfig::default();
        let mut engine: Box<dyn AudioRecorderEngine> =
            Box::new(CancelDuringPoll(config.cancellation.clone()));
        let queue = StreamQueue::new(1);
        queue.push(AudioEvent::Packet(packet(0)));
        stream_loop(
            &mut engine,
            &config,
            &queue,
            &OnceLock::new(),
            &Mutex::new(PauseSource::Manual(None)),
            &AudioStreamStats::default(),
        );
        assert!(matches!(
            queue.try_recv(),
            Ok((AudioEvent::Error(AudioError::Canceled), _))
        ));
        assert!(matches!(
            queue.try_recv(),
            Ok((AudioEvent::Packet(packet), _)) if packet.metadata.sequence == 0
        ));
        assert!(matches!(queue.try_recv(), Ok((AudioEvent::StreamEnded, _))));
        assert!(queue.try_recv().is_err());
    }

    #[test]
    fn stop_and_drain_returns_tail_events() {
        struct BackloggedEngine {
            origin: Instant,
            calls: u64,
            entered: std::sync::mpsc::Sender<()>,
            release: std::sync::mpsc::Receiver<()>,
        }
        impl AudioRecorderEngine for BackloggedEngine {
            fn poll(&mut self, _: Duration) -> AudioResult<EngineEvent> {
                self.calls += 1;
                if self.calls == 2 {
                    self.entered.send(()).unwrap();
                    self.release.recv().unwrap();
                }
                if self.calls <= 5 {
                    let mut pcm = packet(self.calls);
                    pcm.metadata.set_timing(
                        Some(self.origin + Duration::from_millis(self.calls * 10)),
                        None,
                    );
                    Ok(EngineEvent::Events(vec![AudioEvent::Packet(pcm)]))
                } else {
                    Ok(EngineEvent::Idle)
                }
            }
        }
        let (entered, waiting) = std::sync::mpsc::channel();
        let (release, resume) = std::sync::mpsc::channel();
        let origin = Instant::now() - Duration::from_secs(1);
        let engine = BackloggedEngine {
            origin,
            calls: 0,
            entered,
            release: resume,
        };
        let recording_stop = Arc::new(OnceLock::new());
        let config = AudioStreamConfig {
            recording_stop: Some(recording_stop.clone()),
            event_buffer_depth: 1,
            ..Default::default()
        };
        let handle = AudioStreamHandle::start(Box::new(engine), config).unwrap();
        waiting.recv_timeout(Duration::from_secs(5)).unwrap();
        // Stop while the second poll is in flight. The first packet already fills the queue.
        recording_stop
            .set(origin + Duration::from_millis(35))
            .unwrap();
        release.send(()).unwrap();
        let events = handle.stop_and_drain();
        assert!(matches!(events.last(), Some(AudioEvent::StreamEnded)));
        let packets: Vec<_> = events
            .into_iter()
            .filter_map(|event| match event {
                AudioEvent::Packet(packet) => Some((packet.metadata.sequence, packet.frames)),
                _ => None,
            })
            .collect();
        assert_eq!(packets, [(1, 480), (2, 480), (3, 480), (4, 240)]);
    }

    #[test]
    fn control_events_do_not_change_data_lane_fill() {
        let queue = StreamQueue::new(4);
        let stats = AudioStreamStats::default();

        push_event_with_drop_notice(&queue, &stats, AudioEvent::Error(AudioError::DeviceLost));
        push_event_with_drop_notice(&queue, &stats, AudioEvent::Error(AudioError::WorkerDead));

        while queue.try_recv().is_ok() {}

        assert_eq!(stats.buffer_fill.load(Ordering::Relaxed), 0);
    }

    #[test]
    fn dropped_packets_emit_packet_dropped_notice() {
        let queue = StreamQueue::new(4);
        let stats = AudioStreamStats::default();

        push_event_with_drop_notice(&queue, &stats, AudioEvent::Packet(packet(1)));
        push_event_with_drop_notice(&queue, &stats, AudioEvent::Packet(packet(2)));
        push_event_with_drop_notice(&queue, &stats, AudioEvent::Packet(packet(3)));
        push_event_with_drop_notice(&queue, &stats, AudioEvent::Packet(packet(4)));
        push_event_with_drop_notice(&queue, &stats, AudioEvent::Packet(packet(5)));

        let drained = queue.drain();
        assert!(drained.iter().any(|event| matches!(
            event,
            AudioEvent::PacketDropped {
                source: AudioSourceKind::System,
                dropped_frames: 480,
            }
        )));
        assert!(stats.packets_dropped.load(Ordering::Relaxed) > 0);
    }

    #[test]
    fn recording_pause_delivers_in_flight_pcm_with_a_pre_pause_prefix() {
        struct PausingEngine {
            pause: Arc<Mutex<PauseSource>>,
            stop: Arc<OnceLock<StreamStop>>,
            at: Instant,
            step: usize,
        }

        impl AudioRecorderEngine for PausingEngine {
            fn poll(&mut self, _: Duration) -> AudioResult<EngineEvent> {
                self.step += 1;
                match self.step {
                    1 => {
                        *self.pause.lock().unwrap() =
                            PauseSource::Manual(Some(StreamPause::Recording(self.at)));
                        let events = [1, 2]
                            .into_iter()
                            .map(|sequence| {
                                let mut pcm = packet(sequence);
                                pcm.metadata.set_timing(
                                    Some(self.at + Duration::from_millis(5 + 5 * (sequence - 1))),
                                    None,
                                );
                                AudioEvent::Packet(pcm)
                            })
                            .collect();
                        Ok(EngineEvent::Events(events))
                    }
                    2 => {
                        let _ = self.stop.set(StreamStop::Discard);
                        Ok(EngineEvent::Idle)
                    }
                    _ => panic!("paused recording did not stop"),
                }
            }
        }

        let at = Instant::now();
        let pause = Arc::new(Mutex::new(PauseSource::Manual(None)));
        let stop = Arc::new(OnceLock::new());
        let queue = StreamQueue::new(4);
        let mut engine: Box<dyn AudioRecorderEngine> = Box::new(PausingEngine {
            pause: pause.clone(),
            stop: stop.clone(),
            at,
            step: 0,
        });
        stream_loop(
            &mut engine,
            &AudioStreamConfig::default(),
            &queue,
            &stop,
            &pause,
            &AudioStreamStats::default(),
        );
        assert!(matches!(queue.try_recv(), Ok((AudioEvent::Paused { at: got }, _)) if got == at));
        assert!(
            matches!(queue.try_recv(), Ok((AudioEvent::Packet(pcm), _)) if pcm.metadata.sequence == 1 && pcm.frames == 480)
        );
        assert!(matches!(queue.try_recv(), Ok((AudioEvent::StreamEnded, _))));
    }

    #[test]
    fn controller_resume_during_poll_preserves_the_active_suffix() {
        use snow_core::recording_clock::RecordingClock;
        struct ResumeDuringPoll {
            clock: RecordingClock,
            resumed_at: Instant,
            stop: Arc<OnceLock<StreamStop>>,
        }
        impl AudioRecorderEngine for ResumeDuringPoll {
            fn poll(&mut self, _: Duration) -> AudioResult<EngineEvent> {
                self.clock.controller().mark_resume(self.resumed_at);
                let mut pcm = packet(1);
                pcm.metadata
                    .set_timing(Some(self.resumed_at + Duration::from_millis(5)), None);
                self.stop
                    .set(StreamStop::Drain(
                        self.resumed_at + Duration::from_millis(10),
                    ))
                    .unwrap();
                Ok(EngineEvent::Events(vec![AudioEvent::Packet(pcm)]))
            }
            fn drain_pending(&mut self, _: Instant) -> Vec<AudioEvent> {
                Vec::new()
            }
        }
        let origin = Instant::now();
        let clock = RecordingClock::new(origin);
        clock
            .controller()
            .mark_pause(origin + Duration::from_millis(10));
        let stop = Arc::new(OnceLock::new());
        let mut engine: Box<dyn AudioRecorderEngine> = Box::new(ResumeDuringPoll {
            clock: clock.clone(),
            resumed_at: origin + Duration::from_millis(30),
            stop: stop.clone(),
        });
        let queue = StreamQueue::new(2);
        stream_loop(
            &mut engine,
            &AudioStreamConfig::default(),
            &queue,
            &stop,
            &Mutex::new(PauseSource::Clock(clock.clone())),
            &AudioStreamStats::default(),
        );
        let pcm = queue
            .drain()
            .into_iter()
            .find_map(|e| match e {
                AudioEvent::Packet(p) => Some(p),
                _ => None,
            })
            .expect("packet crossing Resume");
        let mut spans = Vec::new();
        crate::timeline::admit_active_pcm(
            &clock,
            pcm.start_capture_time().unwrap(),
            u64::from(pcm.frames),
            pcm.format.sample_rate,
            &mut spans,
        );
        assert_eq!(spans.len(), 1);
        assert_eq!((spans[0].source_start_frame, spans[0].frames), (240, 240));
    }

    #[test]
    fn paused_monitoring_processes_gain_but_never_delivers_paused_pcm() {
        struct MonitoringEngine {
            step: usize,
            pause: Arc<Mutex<PauseSource>>,
            stop: Arc<OnceLock<StreamStop>>,
            control: AudioControlHandle,
            queue: Arc<StreamQueue<AudioEvent>>,
        }
        impl AudioRecorderEngine for MonitoringEngine {
            fn poll(&mut self, _: Duration) -> AudioResult<EngineEvent> {
                let step = self.step;
                self.step += 1;
                match step {
                    0 | 2 => {
                        let mut input = packet(step as u64);
                        input.data.fill(if step == 0 { 4000 } else { 1000 });
                        Ok(EngineEvent::Events(vec![AudioEvent::Packet(input)]))
                    }
                    1 => {
                        let level = self.control.take_levels().system;
                        assert_eq!(level.peak, 2005.0 / 32768.0);
                        let events = self.queue.drain();
                        assert_eq!(events.len(), 1);
                        assert!(matches!(events[0], AudioEvent::Paused { .. }));
                        *self.pause.lock().unwrap() = PauseSource::Manual(None);
                        Ok(EngineEvent::Idle)
                    }
                    3 => {
                        let _ = self.stop.set(StreamStop::Discard);
                        Ok(EngineEvent::Idle)
                    }
                    _ => panic!("monitor worker did not stop"),
                }
            }
        }
        let pause = Arc::new(Mutex::new(PauseSource::Manual(Some(StreamPause::Delivery))));
        let stop = Arc::new(OnceLock::new());
        let queue = Arc::new(StreamQueue::new(4));
        let control = AudioControlHandle::new();
        control.set_gain_db(AudioSourceKind::System, -6).unwrap();
        control.set_metering(AudioSourceKind::System, true);
        let mut engine: Box<dyn AudioRecorderEngine> = Box::new(MonitoringEngine {
            step: 0,
            pause: pause.clone(),
            stop: stop.clone(),
            control: control.clone(),
            queue: queue.clone(),
        });
        stream_loop_with_controls(
            &mut engine,
            &AudioStreamConfig::default(),
            &queue,
            &stop,
            &pause,
            &AudioStreamStats::default(),
            &control,
        );
        let events = queue.drain();
        assert!(
            events
                .iter()
                .any(|event| matches!(event, AudioEvent::Resumed { .. }))
        );
        let packets: Vec<_> = events
            .into_iter()
            .filter_map(|event| match event {
                AudioEvent::Packet(packet) => Some(packet),
                _ => None,
            })
            .collect();
        assert_eq!(packets.len(), 1);
        assert_eq!(packets[0].data, vec![501; 960]);
    }

    #[test]
    fn silent_ready_backend_is_distinct_from_unavailable_source() {
        struct SilentEngine {
            stop: Arc<OnceLock<StreamStop>>,
            control: AudioControlHandle,
            calls: usize,
        }
        impl AudioRecorderEngine for SilentEngine {
            fn source_states(&self) -> Option<[crate::AudioSourceStatus; 2]> {
                Some([
                    crate::AudioSourceStatus::Ready,
                    crate::AudioSourceStatus::Unavailable,
                ])
            }
            fn poll(&mut self, _: Duration) -> AudioResult<EngineEvent> {
                if self.calls == 1 {
                    let levels = self.control.take_levels();
                    assert_eq!(levels.system.status, crate::AudioSourceStatus::Ready);
                    assert_eq!(levels.system.peak, 0.0);
                    assert_eq!(
                        levels.microphone.status,
                        crate::AudioSourceStatus::Unavailable
                    );
                    let _ = self.stop.set(StreamStop::Discard);
                }
                self.calls += 1;
                Ok(EngineEvent::Idle)
            }
        }
        let control = AudioControlHandle::new();
        let stop = Arc::new(OnceLock::new());
        let mut engine: Box<dyn AudioRecorderEngine> = Box::new(SilentEngine {
            stop: stop.clone(),
            control: control.clone(),
            calls: 0,
        });
        stream_loop_with_controls(
            &mut engine,
            &AudioStreamConfig::default(),
            &StreamQueue::new(1),
            &stop,
            &Mutex::new(PauseSource::Manual(None)),
            &AudioStreamStats::default(),
            &control,
        );
    }
}
