use std::sync::atomic::{AtomicBool, AtomicU32, Ordering};
use std::sync::{Arc, Mutex};
use std::thread::JoinHandle;
use std::time::{Duration, Instant};

use snow_core::error::{RecvError, RecvTimeoutError, TryRecvError};
use snow_core::event::{DeliveryLane, StreamEvent};
use snow_core::stream_queue::StreamQueue;
use snow_d3d11::SharedDevice;
use snow_media::follow_mouse::{FollowMouseOptions, FollowViewport};

use super::{GpuCaptureSession, GpuCapturedFrame};
use crate::backend::CaptureBackendKind;
use crate::error::{CaptureError, CaptureResult};
use crate::first_frame::{self, Acquisition, FirstFrameDeadline};
use crate::streaming::AlignedCaptureCadence;
use crate::{CaptureRegion, CaptureStreamConfig, CaptureStreamStats};

pub enum GpuCaptureEvent {
    Frame(GpuCapturedFrame),
    Error(CaptureError),
    Paused,
    Resumed,
    StreamEnded,
}

impl StreamEvent for GpuCaptureEvent {
    fn delivery_lane(&self) -> DeliveryLane {
        if matches!(self, Self::Frame(_)) {
            DeliveryLane::Data
        } else {
            DeliveryLane::Control
        }
    }
    fn is_paused(&self) -> bool {
        matches!(self, Self::Paused)
    }
    fn is_resumed(&self) -> bool {
        matches!(self, Self::Resumed)
    }
    fn is_stream_ended(&self) -> bool {
        matches!(self, Self::StreamEnded)
    }
    fn is_error(&self) -> bool {
        matches!(self, Self::Error(_))
    }
    fn timestamp(&self) -> Option<&snow_core::timestamp::StreamTimestamp> {
        if let Self::Frame(frame) = self {
            frame.metadata().stream_timestamp()
        } else {
            None
        }
    }
}

/// A single producer owns the first result. Unwinding disconnects this channel
/// even when the ordinary frame queue still has a consumer reference.
fn open_with_first_delivery<S, T>(
    open: impl FnOnce(crossbeam_channel::Sender<CaptureResult<T>>) -> CaptureResult<S>,
) -> CaptureResult<(S, T)> {
    let (sender, receiver) = crossbeam_channel::bounded(1);
    let stream = open(sender)?;
    let first = receiver.recv().map_err(|_| CaptureError::WorkerDead)??;
    Ok((stream, first))
}

type FirstDelivery = crossbeam_channel::Sender<CaptureResult<GpuCapturedFrame>>;

fn publish_frame(
    first_delivery: &mut Option<FirstDelivery>,
    queue: &StreamQueue<GpuCaptureEvent>,
    stats: &CaptureStreamStats,
    frame: GpuCapturedFrame,
) {
    if let Some(probe) = first_delivery.take() {
        let _ = probe.send(Ok(frame));
        return;
    }
    let outcome = queue.push(GpuCaptureEvent::Frame(frame));
    stats
        .buffer_fill
        .store(outcome.data_len as u64, Ordering::Relaxed);
    if outcome.dropped.is_some() {
        stats.frames_dropped.fetch_add(1, Ordering::Relaxed);
    }
}

fn wait_for_fixed_capture(
    cadence: &mut AlignedCaptureCadence,
    commands: &crossbeam_channel::Receiver<()>,
    now: Instant,
    limit: impl FnOnce(Duration) -> Duration,
) -> bool {
    !cadence.wait_interruptibly(now, |wait| {
        !matches!(
            commands.recv_timeout(limit(wait)),
            Err(crossbeam_channel::RecvTimeoutError::Timeout)
        )
    })
}

fn capture_fixed_frame(
    session: &mut GpuCaptureSession,
    config: &CaptureStreamConfig,
    acquisition: &Acquisition,
) -> CaptureResult<GpuCapturedFrame> {
    session
        .capture_impl(config.include_cursor, acquisition)
        .map_err(|error| acquisition.after_error(error))
}

pub struct GpuCaptureStream {
    queue: Arc<StreamQueue<GpuCaptureEvent>>,
    stopped: Arc<AtomicBool>,
    paused: Arc<AtomicBool>,
    origin: Arc<Mutex<Option<Instant>>>,
    wake: crossbeam_channel::Sender<()>,
    worker: Option<JoinHandle<()>>,
    device: SharedDevice,
    stats: Arc<CaptureStreamStats>,
}

impl GpuCaptureStream {
    /// Start a recording viewport on the cursor's monitor. Destination sources
    /// are prepared independently and commit only after their first valid image.
    pub fn spawn_follow_mouse(
        nominal_region: CaptureRegion,
        backend: CaptureBackendKind,
        config: CaptureStreamConfig,
    ) -> CaptureResult<Self> {
        Self::spawn_follow_mouse_with_motion(
            nominal_region,
            backend,
            config,
            FollowMouseOptions::default(),
        )
    }

    pub fn spawn_follow_mouse_with_motion(
        nominal_region: CaptureRegion,
        backend: CaptureBackendKind,
        config: CaptureStreamConfig,
        motion: FollowMouseOptions,
    ) -> CaptureResult<Self> {
        let deadline =
            FirstFrameDeadline::continuous(&crate::CaptureTarget::Region(nominal_region));
        Self::spawn_follow_mouse_with_deadline(nominal_region, backend, config, motion, deadline)
    }

    pub fn spawn_follow_mouse_with_deadline(
        nominal_region: CaptureRegion,
        backend: CaptureBackendKind,
        config: CaptureStreamConfig,
        motion: FollowMouseOptions,
        deadline: FirstFrameDeadline,
    ) -> CaptureResult<Self> {
        Self::spawn_follow(
            nominal_region,
            backend,
            config,
            FollowViewport::Region(motion),
            deadline,
            None,
        )
    }

    fn spawn_follow(
        nominal_region: CaptureRegion,
        backend: CaptureBackendKind,
        config: CaptureStreamConfig,
        viewport: FollowViewport,
        deadline: FirstFrameDeadline,
        mut first_delivery: Option<FirstDelivery>,
    ) -> CaptureResult<Self> {
        if config.target_fps == 0 || nominal_region.width == 0 || nominal_region.height == 0 {
            return Err(CaptureError::InvalidConfig(
                "following requires nonempty geometry and positive FPS".into(),
            ));
        }
        let queue = Arc::new(StreamQueue::new(config.buffer_depth.max(1)));
        let stopped = Arc::new(AtomicBool::new(false));
        let paused = Arc::new(AtomicBool::new(false));
        let origin = Arc::new(Mutex::new(None));
        let stats = Arc::new(CaptureStreamStats::default());
        stats
            .target_fps
            .store(u64::from(config.target_fps), Ordering::Relaxed);
        let (wake, commands) = crossbeam_channel::bounded(1);
        let (ready_tx, ready_rx) = crossbeam_channel::bounded(1);
        let worker_queue = queue.clone();
        let worker_stop = stopped.clone();
        let worker_pause = paused.clone();
        let worker_origin = origin.clone();
        let worker_stats = stats.clone();
        let worker = std::thread::Builder::new()
            .name("snow-follow-capture".into())
            .spawn(move || {
                snow_core::qos::apply_current_thread();
                let target = AtomicU32::new(config.target_fps);
                let result = crate::follow_mouse::run(
                    crate::follow_mouse::Settings {
                        nominal: nominal_region,
                        preferred: backend,
                        options: crate::CaptureOptions {
                            workload: crate::CaptureWorkload::Continuous,
                            ..Default::default()
                        },
                        config,
                        viewport,
                        gpu: true,
                        recycled: None,
                    },
                    &worker_stop,
                    &worker_pause,
                    &target,
                    &worker_origin,
                    &commands,
                    &worker_stats,
                    ready_tx.clone(),
                    deadline,
                    |frame| {
                        if let crate::follow_mouse::FollowFrame::Gpu(frame) = frame {
                            publish_frame(&mut first_delivery, &worker_queue, &worker_stats, frame);
                        }
                    },
                );
                if let Err(error) = result {
                    first_frame::report_timeout(&error);
                    let _ = ready_tx.try_send(Err(error.clone()));
                    if let Some(probe) = first_delivery.take() {
                        let _ = probe.send(Err(error.clone()));
                    }
                    worker_queue.push(GpuCaptureEvent::Error(error));
                }
                worker_queue.push(GpuCaptureEvent::StreamEnded);
                worker_queue.close();
            })
            .map_err(CaptureError::platform)?;
        match ready_rx.recv() {
            Ok(Ok(Some(device))) => Ok(Self {
                queue,
                stopped,
                paused,
                origin,
                wake,
                worker: Some(worker),
                device,
                stats,
            }),
            result => {
                stopped.store(true, Ordering::Release);
                let _ = wake.try_send(());
                let _ = worker.join();
                Err(match result {
                    Ok(Err(error)) => error,
                    _ => CaptureError::WorkerDead,
                })
            }
        }
    }

    pub fn spawn(
        region: CaptureRegion,
        backend: CaptureBackendKind,
        config: CaptureStreamConfig,
    ) -> CaptureResult<Self> {
        let deadline = FirstFrameDeadline::continuous(&crate::CaptureTarget::Region(region));
        Self::spawn_with_deadline(region, backend, config, deadline)
    }

    pub fn spawn_with_deadline(
        region: CaptureRegion,
        backend: CaptureBackendKind,
        config: CaptureStreamConfig,
        deadline: FirstFrameDeadline,
    ) -> CaptureResult<Self> {
        Self::spawn_fixed(region, backend, config, deadline, None)
    }

    /// Opens a recording stream and consumes its first frame as the encoder probe.
    pub fn start_with_first_frame(
        region: CaptureRegion,
        backend: CaptureBackendKind,
        config: CaptureStreamConfig,
        motion: Option<FollowMouseOptions>,
        deadline: FirstFrameDeadline,
    ) -> CaptureResult<(Self, GpuCapturedFrame)> {
        Self::start_with_viewport(
            region,
            backend,
            config,
            motion.map(FollowViewport::Region),
            deadline,
        )
    }

    pub fn start_with_viewport(
        region: CaptureRegion,
        backend: CaptureBackendKind,
        config: CaptureStreamConfig,
        viewport: Option<FollowViewport>,
        deadline: FirstFrameDeadline,
    ) -> CaptureResult<(Self, GpuCapturedFrame)> {
        open_with_first_delivery(|sender| match viewport {
            Some(viewport) => {
                Self::spawn_follow(region, backend, config, viewport, deadline, Some(sender))
            }
            None => Self::spawn_fixed(region, backend, config, deadline, Some(sender)),
        })
    }

    fn spawn_fixed(
        region: CaptureRegion,
        backend: CaptureBackendKind,
        config: CaptureStreamConfig,
        deadline: FirstFrameDeadline,
        mut first_delivery: Option<FirstDelivery>,
    ) -> CaptureResult<Self> {
        if config.target_fps == 0 {
            return Err(CaptureError::InvalidConfig(
                "GPU recording requires a positive capture FPS".into(),
            ));
        }
        let queue = Arc::new(StreamQueue::new(config.buffer_depth));
        let stopped = Arc::new(AtomicBool::new(false));
        let paused = Arc::new(AtomicBool::new(false));
        let origin = Arc::new(Mutex::new(None));
        let stats = Arc::new(CaptureStreamStats::default());
        stats
            .target_fps
            .store(u64::from(config.target_fps), Ordering::Relaxed);
        let (wake, commands) = crossbeam_channel::bounded(1);
        let (ready_tx, ready_rx) = crossbeam_channel::bounded(1);
        let worker_queue = Arc::clone(&queue);
        let worker_stopped = Arc::clone(&stopped);
        let worker_paused = Arc::clone(&paused);
        let worker_origin = Arc::clone(&origin);
        let worker_stats = Arc::clone(&stats);
        let worker = std::thread::Builder::new()
            .name("snow-gpu-capture".into())
            .spawn(move || {
                snow_core::qos::apply_current_thread();
                let mut acquisition = Acquisition::new(Some(deadline.clone()));
                let opened =
                    GpuCaptureSession::open_impl(region, backend, None, None, &acquisition)
                        .and_then(|session| deadline.check().map(|()| session))
                        .map_err(|error| acquisition.after_error(error));
                let mut session = match opened {
                    Ok(session) => session,
                    Err(error) => {
                        first_frame::report_timeout(&error);
                        let _ = ready_tx.send(Err(error));
                        worker_queue.close();
                        return;
                    }
                };
                if ready_tx.send(Ok(session.device().clone())).is_err() {
                    return;
                }
                let mut cadence = AlignedCaptureCadence {
                    origin: Instant::now(),
                    fps: config.target_fps,
                    next: 0,
                };
                let mut previous_origin = None;
                let mut was_paused = false;
                let mut failures = 0;
                let mut epoch = Instant::now();
                let mut frames = 0u64;
                let mut first_frame = Some(deadline.clone());
                let error = loop {
                    if worker_stopped.load(Ordering::Acquire) {
                        break None;
                    }
                    if let Some(deadline) = &first_frame
                        && let Err(error) = deadline.check()
                    {
                        break Some(error);
                    }
                    let limit = |wait: Duration| {
                        first_frame
                            .as_ref()
                            .map_or(wait, |deadline| wait.min(deadline.remaining()))
                    };
                    let paused = worker_paused.load(Ordering::Acquire);
                    if paused != was_paused {
                        worker_queue.push(if paused {
                            GpuCaptureEvent::Paused
                        } else {
                            GpuCaptureEvent::Resumed
                        });
                        was_paused = paused;
                    }
                    if paused {
                        let _ = commands.recv_timeout(limit(Duration::from_millis(10)));
                        continue;
                    }
                    let requested_origin = *worker_origin
                        .lock()
                        .unwrap_or_else(|error| error.into_inner());
                    if requested_origin != previous_origin {
                        cadence.origin = requested_origin.unwrap_or_else(Instant::now);
                        cadence.next = 0;
                        previous_origin = requested_origin;
                    }
                    if !wait_for_fixed_capture(&mut cadence, &commands, Instant::now(), limit) {
                        continue;
                    }
                    if worker_stopped.load(Ordering::Acquire)
                        || worker_paused.load(Ordering::Acquire)
                    {
                        continue;
                    }
                    let started = Instant::now();
                    let pressure = session.pool_pressure();
                    match capture_fixed_frame(&mut session, &config, &acquisition) {
                        Ok(frame) => {
                            if worker_paused.load(Ordering::Acquire) {
                                continue;
                            }
                            let publish = || {
                                publish_frame(
                                    &mut first_delivery,
                                    &worker_queue,
                                    &worker_stats,
                                    frame,
                                )
                            };
                            if let Some(deadline) = first_frame.take() {
                                if let Err(error) = deadline.publish(publish) {
                                    break Some(error);
                                }
                                acquisition = Acquisition::default();
                            } else {
                                publish();
                            }
                            failures = 0;
                            worker_stats.frames_captured.fetch_add(1, Ordering::Relaxed);
                            worker_stats.capture_latency_avg_ns.store(
                                (started.elapsed().as_nanos() as f64).to_bits(),
                                Ordering::Relaxed,
                            );
                            frames += 1;
                        }
                        Err(CaptureError::Timeout) => {
                            worker_stats.frames_dropped.fetch_add(
                                session.pool_pressure().saturating_sub(pressure),
                                Ordering::Relaxed,
                            );
                        }
                        Err(CaptureError::AccessLost)
                            if failures < config.max_consecutive_errors =>
                        {
                            failures += 1;
                            worker_stats
                                .errors_recovered
                                .fetch_add(1, Ordering::Relaxed);
                        }
                        Err(error) => break Some(error),
                    }
                    if epoch.elapsed() >= Duration::from_secs(1) {
                        worker_stats.current_fps.store(
                            (frames as f64 / epoch.elapsed().as_secs_f64()).to_bits(),
                            Ordering::Relaxed,
                        );
                        epoch = Instant::now();
                        frames = 0;
                    }
                };
                drop(session);
                if let Some(error) = error
                    && !worker_stopped.load(Ordering::Acquire)
                {
                    let error = deadline.settle_error(error);
                    first_frame::report_timeout(&error);
                    if let Some(probe) = first_delivery.take() {
                        let _ = probe.send(Err(error.clone()));
                    }
                    worker_queue.push(GpuCaptureEvent::Error(error));
                }
                worker_queue.push(GpuCaptureEvent::StreamEnded);
                worker_queue.close();
            })
            .map_err(CaptureError::platform)?;
        match ready_rx.recv() {
            Ok(Ok(device)) => Ok(Self {
                queue,
                stopped,
                paused,
                origin,
                wake,
                worker: Some(worker),
                device,
                stats,
            }),
            result => {
                stopped.store(true, Ordering::Release);
                let _ = wake.try_send(());
                let _ = worker.join();
                Err(match result {
                    Ok(Err(error)) => error,
                    Err(error) => CaptureError::platform(error),
                    Ok(Ok(_)) => unreachable!(),
                })
            }
        }
    }

    pub fn device(&self) -> &SharedDevice {
        &self.device
    }
    pub fn stats(&self) -> &Arc<CaptureStreamStats> {
        &self.stats
    }
    pub fn set_pacing_origin(&self, origin: Option<Instant>) {
        *self
            .origin
            .lock()
            .unwrap_or_else(|error| error.into_inner()) = origin;
        let _ = self.wake.try_send(());
    }
    pub fn pause(&self) {
        self.paused.store(true, Ordering::Release);
        let _ = self.wake.try_send(());
    }
    // The consumer rejects pre-resume observations by their acquisition time.
    // Do not drain here: errors and lifecycle notifications are reliable events.
    pub fn resume(&self) {
        self.paused.store(false, Ordering::Release);
        let _ = self.wake.try_send(());
    }
    pub fn stop(&self) {
        self.stopped.store(true, Ordering::Release);
        let _ = self.wake.try_send(());
    }
    pub fn try_recv(&self) -> Result<GpuCaptureEvent, TryRecvError> {
        self.queue.try_recv().map(|(event, len)| {
            self.stats.buffer_fill.store(len as u64, Ordering::Relaxed);
            event
        })
    }
    pub fn recv_timeout(&self, wait: Duration) -> Result<GpuCaptureEvent, RecvTimeoutError> {
        self.queue.recv_timeout(wait).map(|(event, len)| {
            self.stats.buffer_fill.store(len as u64, Ordering::Relaxed);
            event
        })
    }

    pub fn recv(&self) -> Result<GpuCaptureEvent, RecvError> {
        self.queue.recv().map(|(event, len)| {
            self.stats.buffer_fill.store(len as u64, Ordering::Relaxed);
            event
        })
    }
    pub fn stop_and_drain(mut self) -> Vec<GpuCaptureEvent> {
        self.stop();
        if let Some(worker) = self.worker.take() {
            let _ = worker.join();
        }
        self.queue.drain()
    }
}

impl Drop for GpuCaptureStream {
    fn drop(&mut self) {
        self.stop();
        if let Some(worker) = self.worker.take() {
            let _ = worker.join();
        }
    }
}

#[cfg(test)]
mod first_delivery_tests {
    use super::*;

    #[test]
    fn fixed_capture_with_cursor_disabled_skips_sampling() -> anyhow::Result<()> {
        use windows::Win32::Graphics::Dxgi::{CreateDXGIFactory1, IDXGIAdapter, IDXGIFactory4};

        // No monitor sources or live desktop access are needed to assemble frame metadata.
        let factory: IDXGIFactory4 = unsafe { CreateDXGIFactory1()? };
        let adapter: IDXGIAdapter = unsafe { factory.EnumWarpAdapter()? };
        let mut session = GpuCaptureSession {
            device: SharedDevice::create_compute(&adapter)?,
            sources: Vec::new(),
            region: CaptureRegion::new(0, 0, 32, 32)?,
            sequence: 0,
            generation: 0,
            cursor: Default::default(),
        };
        let config = CaptureStreamConfig {
            include_cursor: false,
            ..Default::default()
        };
        let frame = capture_fixed_frame(&mut session, &config, &Acquisition::default())?;
        assert!(frame.metadata().cursor.is_none());
        assert!(!session.cursor.fallback_initialized());
        Ok(())
    }

    #[test]
    fn first_frame_probe_wakes_on_producer_exit_and_preserves_its_result() {
        let abandoned = open_with_first_delivery::<_, ()>(|sender| {
            Ok(std::thread::spawn(move || {
                let _owner = sender;
                panic!("native worker exited");
            }))
        });
        assert!(matches!(abandoned, Err(CaptureError::WorkerDead)));
        let failed = open_with_first_delivery::<_, ()>(|sender| {
            sender.send(Err(CaptureError::PermissionDenied)).unwrap();
            Ok(())
        });
        assert!(matches!(failed, Err(CaptureError::PermissionDenied)));
        assert_eq!(
            open_with_first_delivery(|sender| {
                sender.send(Ok(17)).unwrap();
                Ok("stream")
            })
            .unwrap(),
            ("stream", 17)
        );
    }

    #[test]
    fn fixed_capture_waits_for_the_next_slot_after_a_120_hz_refresh() {
        let (signal, commands) = crossbeam_channel::bounded(1);
        let origin = Instant::now();
        let mut cadence = AlignedCaptureCadence {
            origin,
            fps: 60,
            next: 0,
        };
        let first_slot = origin + Duration::from_nanos(4_166_667);
        assert!(wait_for_fixed_capture(
            &mut cadence,
            &commands,
            origin,
            |delay| {
                assert_eq!(delay, first_slot - origin);
                Duration::ZERO
            }
        ));

        let refresh = first_slot + Duration::from_nanos(8_333_333);
        let wait = |cadence: &mut AlignedCaptureCadence| {
            wait_for_fixed_capture(cadence, &commands, refresh, |delay| {
                assert_eq!(delay, Duration::from_nanos(8_333_334));
                Duration::ZERO
            })
        };

        signal.send(()).unwrap();
        assert!(!wait(&mut cadence));
        assert_eq!(cadence.next, 1);
        assert!(wait(&mut cadence));
        assert_eq!(cadence.next, 2);
    }
}
