//! A single owner for encoding, muxing and audio; optional bounded video overlap.
use super::*;

struct VideoWork {
    pts: u64,
    pixels: VideoBuffer,
    #[cfg(feature = "bench-pipeline-timing")]
    admitted: Instant,
}

#[cfg(any(test, feature = "bench-synthetic-input"))]
#[derive(Default)]
struct Mailbox {
    video: Option<VideoWork>,
    replacements: u64,
    #[cfg(test)]
    before_video: Option<(Sender<()>, Receiver<()>)>,
}

#[cfg(test)]
fn wait_for_video_gate(mailbox: &Mutex<Mailbox>) {
    let gate = mailbox.lock().unwrap().before_video.take();
    if let Some((entered, release)) = gate {
        entered.send(()).unwrap();
        release.recv().unwrap();
    }
}

#[cfg(any(test, feature = "bench-synthetic-input"))]
impl Mailbox {
    fn replace(&mut self, video: VideoWork) -> Option<VideoBuffer> {
        self.video.replace(video).map(|previous| {
            self.replacements += 1;
            previous.pixels
        })
    }
}

#[cfg(any(test, feature = "bench-synthetic-input"))]
enum Command {
    Pause(Sender<()>),
    Resume(Sender<()>),
    Finish(u64, Option<u64>, Instant, CancellationToken),
    Fail(ScreenRecorderError, Instant),
    Cancel,
}

struct OwnedEncoder {
    encoder: StreamingEncoder,
    clock: RecordingClock,
    audio: Option<AudioStreamHandle>,
    mixer: Option<LiveAudioMixer>,
    paused: bool,
    pending_history: Option<damage::History>,
}

impl OwnedEncoder {
    fn preserve_failure(&mut self, cause: ScreenRecorderError) -> ScreenRecorderError {
        crate::capture_failure::preserve(&mut self.encoder, &self.clock, Instant::now(), cause)
    }

    fn new(
        config: StreamingEncoderBuilder,
        audio: Option<AudioStreamHandle>,
        selection: RecordingAudioConfig,
        clock: RecordingClock,
        bench: (u8, bool),
    ) -> Result<Self> {
        #[cfg(feature = "bench-synthetic-input")]
        let mut encoder =
            config
                .force_hardware_failure(bench.1)
                .create()
                .and_then(|mut encoder| {
                    encoder.set_conversion_threads(bench.0)?;
                    Ok(encoder)
                })?;
        #[cfg(not(feature = "bench-synthetic-input"))]
        let mut encoder = {
            let _ = bench;
            config.create()?
        };
        encoder.retain_failed_output();
        if let Some(audio) = &audio {
            audio.follow_recording_clock(&clock);
        }
        let mixer = encoder.has_audio().then(|| LiveAudioMixer::new(selection));
        Ok(Self {
            encoder,
            clock,
            audio,
            mixer,
            paused: false,
            pending_history: None,
        })
    }

    fn tick(&mut self) -> Result<()> {
        if let (Some(audio), Some(mixer)) = (&self.audio, &mut self.mixer) {
            while let Ok(event) = audio.try_recv() {
                mixer.push_event(event, &self.clock);
            }
        }
        if !self.paused
            && let Some(mixer) = self.mixer.as_mut()
        {
            mixer.emit_ready(
                self.clock.active_elapsed_duration(Instant::now()),
                false,
                &mut self.encoder,
            )?;
        }
        Ok(())
    }

    fn pause(&mut self) {
        self.paused = true;
    }

    fn resume(&mut self) {
        self.paused = false;
    }

    fn video(&mut self, frame: VideoWork) -> Result<VideoBuffer> {
        #[cfg(feature = "bench-pipeline-timing")]
        self.encoder
            .record_worker_queue_time(frame.admitted.elapsed());
        // Damage history belongs to the storage, not its position in the queue.
        // Padding and coalescing can return the submitted raster immediately.
        let submitted = frame.pixels.pixels.as_ptr();
        let pixels = self
            .encoder
            .push_raster_rgba_frame_at_pts(frame.pts, frame.pixels.pixels)?;
        let history = if pixels.as_ptr() == submitted {
            frame.pixels.history
        } else {
            std::mem::replace(&mut self.pending_history, frame.pixels.history)
        };
        Ok(VideoBuffer {
            history: (!pixels.is_empty()).then_some(history).flatten(),
            pixels,
        })
    }

    fn finish(
        mut self,
        endpoint: u64,
        duration_ms: Option<u64>,
        stopped_at: Instant,
        cancellation: CancellationToken,
    ) -> Result<StreamingEncoderReport> {
        // Device shutdown can take time after the accepted video boundary.
        // RecordingClock::finalize closes pauses; it does not freeze elapsed time.
        // Flush audio to the same integer PTS boundary as video, independently
        // of capture/audio teardown and recovery latency.
        let fps = u64::from(self.encoder.fps());
        let audio_endpoint = duration_ms.map(Duration::from_millis).unwrap_or_else(|| {
            Duration::new(
                endpoint / fps,
                ((endpoint % fps) * 1_000_000_000 / fps) as u32,
            )
        });
        let mut dropped_audio = 0;
        if let Some(audio) = self.audio.take() {
            let stats = Arc::clone(audio.stats());
            for event in audio.stop_and_drain_at(stopped_at) {
                if let Some(mixer) = &mut self.mixer {
                    mixer.push_event(event, &self.clock);
                }
            }
            dropped_audio = stats.snapshot().frames_dropped;
        }
        if cancellation.is_canceled() {
            return Err(ScreenRecorderError::ExportCanceled);
        }
        if let Some(mixer) = self.mixer.as_mut() {
            if let Err(error) = mixer.emit_ready(audio_endpoint, true, &mut self.encoder) {
                return Err(self
                    .encoder
                    .preserve_failure_at_duration(&error.to_string(), audio_endpoint)
                    .map(ScreenRecorderError::from)
                    .unwrap_or(error));
            }
            dropped_audio += mixer.dropped_frames;
        }
        let mut report = if let Some(duration) = duration_ms {
            self.encoder
                .finish_at_duration_ms_cancelable(duration, &cancellation)?
        } else {
            self.encoder
                .finish_at_pts_cancelable(endpoint, &cancellation)?
        };
        report.dropped_audio_frames = report.dropped_audio_frames.saturating_add(dropped_audio);
        Ok(report)
    }
}

#[cfg(any(test, feature = "bench-synthetic-input"))]
struct ThreadedEncoder {
    video_encoder: String,
    hardware: bool,
    needs_static_frame: Arc<AtomicBool>,
    mailbox: Arc<Mutex<Mailbox>>,
    commands: Sender<Command>,
    wake: Sender<()>,
    recycled: Receiver<VideoBuffer>,
    stopped: Receiver<()>,
    failure: Arc<Mutex<Option<String>>>,
    worker: JoinHandle<Result<StreamingEncoderReport>>,
}

#[cfg(any(test, feature = "bench-synthetic-input"))]
impl ThreadedEncoder {
    fn acknowledge(&self, acknowledgment: &Receiver<()>) -> Result<()> {
        // A disconnected command receiver may leave queued commands alive
        // while this owner still holds its sender. Their embedded ack senders
        // therefore cannot act as worker-lifetime signals.
        crossbeam_channel::select! {
            recv(acknowledgment) -> result => result.map_err(|_| self.error()),
            recv(self.stopped) -> _ => Err(self.error()),
        }
    }
    fn error(&self) -> ScreenRecorderError {
        ScreenRecorderError::Encode(
            self.failure
                .lock()
                .unwrap_or_else(|e| e.into_inner())
                .clone()
                .unwrap_or_else(|| "recording encoder worker stopped unexpectedly".into()),
        )
    }
    fn check(&self) -> Result<()> {
        if self.worker.is_finished() {
            Err(self.error())
        } else {
            Ok(())
        }
    }
    fn command(&self, command: Command) -> Result<()> {
        self.commands.send(command).map_err(|_| self.error())?;
        let _ = self.wake.try_send(());
        Ok(())
    }
}

enum Driver {
    Inline(Box<OwnedEncoder>),
    #[cfg(any(test, feature = "bench-synthetic-input"))]
    Threaded(ThreadedEncoder),
}

pub(super) struct RecordingEncoder {
    driver: Option<Driver>,
}

impl RecordingEncoder {
    pub(super) fn preserve_failure(&mut self, cause: ScreenRecorderError) -> ScreenRecorderError {
        if matches!(
            cause,
            ScreenRecorderError::ExportCanceled
                | ScreenRecorderError::Capture(snow_capture::error::CaptureError::Canceled)
        ) {
            return ScreenRecorderError::ExportCanceled;
        }
        #[cfg(any(test, feature = "bench-synthetic-input"))]
        if matches!(self.driver, Some(Driver::Threaded(_))) {
            let Some(Driver::Threaded(threaded)) = self.driver.take() else {
                unreachable!()
            };
            let original = ScreenRecorderError::Encode(cause.to_string());
            let _ = threaded.command(Command::Fail(cause, Instant::now()));
            return match threaded.worker.join() {
                Ok(Err(error)) => error,
                Ok(Ok(_)) => original,
                Err(_) => ScreenRecorderError::Encode("recording encoder worker panicked".into()),
            };
        }
        match self.driver.as_mut().expect("encoder driver") {
            Driver::Inline(owned) => owned.preserve_failure(cause),
            #[cfg(any(test, feature = "bench-synthetic-input"))]
            Driver::Threaded(_) => unreachable!(),
        }
    }
    #[cfg(all(windows, any(test, feature = "bench-synthetic-input")))]
    pub(super) fn inject_gpu_failure(
        &mut self,
        stage: snow_recording_export::streaming::GpuFailureStage,
    ) {
        if let Driver::Inline(owned) = self.driver.as_mut().expect("encoder driver") {
            owned.encoder.inject_gpu_failure(stage);
        }
    }
    #[cfg(windows)]
    pub(super) fn recover_to_software(&mut self, reason: &str) -> Result<()> {
        match self.driver.as_mut().expect("encoder driver") {
            Driver::Inline(owned) => owned
                .encoder
                .recover_to_software(reason)
                .map_err(|error| owned.preserve_failure(error.into())),
            #[cfg(any(test, feature = "bench-synthetic-input"))]
            Driver::Threaded(_) => Err(ScreenRecorderError::Encode(
                "GPU recovery requires the inline encoder owner".into(),
            )),
        }
    }
    #[cfg(windows)]
    pub(super) fn poll_gpu_packets(&mut self) -> Result<()> {
        match self.driver.as_mut().expect("encoder driver") {
            Driver::Inline(owned) => Ok(owned.encoder.poll_gpu_packets()?),
            #[cfg(any(test, feature = "bench-synthetic-input"))]
            Driver::Threaded(_) => Ok(()),
        }
    }
    pub(super) fn needs_video_frame(&self, changed: bool) -> bool {
        match self.driver.as_ref().expect("encoder driver") {
            Driver::Inline(owned) => owned.encoder.needs_video_frame(changed),
            #[cfg(any(test, feature = "bench-synthetic-input"))]
            Driver::Threaded(threaded) => {
                changed || threaded.needs_static_frame.load(Ordering::Acquire)
            }
        }
    }
    #[cfg(windows)]
    pub(super) fn allocate_gpu_frame(
        &mut self,
    ) -> Result<Option<snow_recording_export::gpu::GpuEncoderFrame>> {
        match self.driver.as_mut().expect("encoder driver") {
            Driver::Inline(owned) => Ok(owned.encoder.allocate_gpu_frame()?),
            #[cfg(any(test, feature = "bench-synthetic-input"))]
            Driver::Threaded(_) => Err(ScreenRecorderError::Encode(
                "GPU surfaces require the inline encoder owner".into(),
            )),
        }
    }

    #[cfg(windows)]
    pub(super) fn push_gpu_frame_at_pts(
        &mut self,
        pts: u64,
        frame: snow_recording_export::gpu::GpuEncoderFrame,
    ) -> Result<()> {
        match self.driver.as_mut().expect("encoder driver") {
            Driver::Inline(owned) => Ok(owned.encoder.push_gpu_frame_at_pts(pts, frame)?),
            #[cfg(any(test, feature = "bench-synthetic-input"))]
            Driver::Threaded(_) => Err(ScreenRecorderError::Encode(
                "GPU surfaces require the inline encoder owner".into(),
            )),
        }
    }
    pub(super) fn new(
        config: impl Into<StreamingEncoderBuilder>,
        audio: Option<AudioStreamHandle>,
        selection: RecordingAudioConfig,
        clock: RecordingClock,
        asynchronous: bool,
        bench: (u8, bool),
    ) -> Result<Self> {
        let config = config.into();
        #[cfg(any(test, feature = "bench-synthetic-input"))]
        if asynchronous {
            return Self::new_threaded(config, audio, selection, clock, bench);
        }
        #[cfg(not(any(test, feature = "bench-synthetic-input")))]
        let _ = asynchronous;
        Ok(Self {
            driver: Some(Driver::Inline(Box::new(OwnedEncoder::new(
                config, audio, selection, clock, bench,
            )?))),
        })
    }

    #[cfg(any(test, feature = "bench-synthetic-input"))]
    fn new_threaded(
        config: StreamingEncoderBuilder,
        audio: Option<AudioStreamHandle>,
        selection: RecordingAudioConfig,
        clock: RecordingClock,
        bench: (u8, bool),
    ) -> Result<Self> {
        let mailbox = Arc::new(Mutex::new(Mailbox::default()));
        let failure = Arc::new(Mutex::new(None));
        let needs_static_frame = Arc::new(AtomicBool::new(false));
        let (commands, control) = crossbeam_channel::bounded(1);
        let (wake, wake_rx) = crossbeam_channel::bounded(1);
        let (recycle, recycled) = crossbeam_channel::bounded(2);
        let (ready, started) = crossbeam_channel::bounded(1);
        let (lifetime, stopped) = crossbeam_channel::bounded::<()>(0);
        let worker_mailbox = Arc::clone(&mailbox);
        let worker_failure = Arc::clone(&failure);
        let worker_needs_static_frame = Arc::clone(&needs_static_frame);
        let worker = std::thread::Builder::new()
            .name("snow-direct-encoder".into())
            .spawn(move || {
                snow_core::qos::apply_current_thread();
                // Drop on success, failure or unwind to wake every control waiter.
                let _lifetime = lifetime;
                let result = (|| {
                    let owned = OwnedEncoder::new(config, audio, selection, clock, bench);
                    match owned {
                        Ok(mut owned) => {
                            worker_needs_static_frame
                                .store(owned.encoder.needs_video_frame(false), Ordering::Release);
                            let (name, hardware) = owned.encoder.opened_video_encoder();
                            let _ = ready.send(Ok((name.to_owned(), hardware)));
                            loop {
                                if let Ok(command) = control.try_recv() {
                                    if matches!(command, Command::Cancel) {
                                        return Err(ScreenRecorderError::ExportCanceled);
                                    }
                                    // Complete the accepted pre-boundary frame before acknowledging
                                    // pause or finalization. New video cannot be enqueued during an ack.
                                    let accepted = worker_mailbox
                                        .lock()
                                        .unwrap_or_else(|e| e.into_inner())
                                        .video
                                        .take();
                                    if let Some(frame) = accepted {
                                        #[cfg(test)]
                                        wait_for_video_gate(&worker_mailbox);
                                        let pixels = owned
                                            .video(frame)
                                            .map_err(|error| owned.preserve_failure(error))?;
                                        let _ = recycle.try_send(pixels);
                                    }
                                    worker_needs_static_frame.store(
                                        owned.encoder.needs_video_frame(false),
                                        Ordering::Release,
                                    );
                                    match command {
                                        Command::Pause(ack) => {
                                            owned.pause();
                                            let _ = ack.send(());
                                        }
                                        Command::Resume(ack) => {
                                            owned.resume();
                                            let _ = ack.send(());
                                        }
                                        Command::Finish(
                                            endpoint,
                                            duration_ms,
                                            stopped_at,
                                            cancellation,
                                        ) => {
                                            let mut report = owned.finish(
                                                endpoint,
                                                duration_ms,
                                                stopped_at,
                                                cancellation,
                                            )?;
                                            report.queued_video_replacements = worker_mailbox
                                                .lock()
                                                .unwrap_or_else(|e| e.into_inner())
                                                .replacements;
                                            return Ok(report);
                                        }
                                        Command::Fail(cause, at) => {
                                            return Err(crate::capture_failure::preserve(
                                                &mut owned.encoder,
                                                &owned.clock,
                                                at,
                                                cause,
                                            ));
                                        }
                                        Command::Cancel => unreachable!(),
                                    }
                                }
                                owned
                                    .tick()
                                    .map_err(|error| owned.preserve_failure(error))?;
                                let video = worker_mailbox
                                    .lock()
                                    .unwrap_or_else(|e| e.into_inner())
                                    .video
                                    .take();
                                let has_video = video.is_some();
                                if let Some(frame) = video {
                                    #[cfg(test)]
                                    wait_for_video_gate(&worker_mailbox);
                                    let pixels = owned
                                        .video(frame)
                                        .map_err(|error| owned.preserve_failure(error))?;
                                    let _ = recycle.try_send(pixels);
                                }
                                worker_needs_static_frame.store(
                                    owned.encoder.needs_video_frame(false),
                                    Ordering::Release,
                                );
                                if !has_video {
                                    match wake_rx.recv_timeout(Duration::from_millis(10)) {
                                        Ok(())
                                        | Err(crossbeam_channel::RecvTimeoutError::Timeout) => {}
                                        Err(crossbeam_channel::RecvTimeoutError::Disconnected) => {
                                            return Err(ScreenRecorderError::ExportCanceled);
                                        }
                                    }
                                }
                            }
                        }
                        Err(error) => {
                            let _ = ready.send(Err(error.to_string()));
                            Err(error)
                        }
                    }
                })();
                if let Err(error) = &result {
                    *worker_failure.lock().unwrap_or_else(|e| e.into_inner()) =
                        Some(error.to_string());
                }
                result
            })
            .map_err(ScreenRecorderError::Io)?;
        match started.recv() {
            Ok(Ok((video_encoder, hardware))) => Ok(Self {
                driver: Some(Driver::Threaded(ThreadedEncoder {
                    video_encoder,
                    hardware,
                    needs_static_frame,
                    mailbox,
                    commands,
                    wake,
                    recycled,
                    stopped,
                    failure,
                    worker,
                })),
            }),
            result => {
                let _ = worker.join();
                Err(ScreenRecorderError::Encode(match result {
                    Ok(Err(message)) => message,
                    _ => "encoder initialization worker stopped".into(),
                }))
            }
        }
    }

    pub(super) fn prefer_conversion_threads(&mut self, workers: u8) {
        if workers == 0 {
            return;
        }
        match self.driver.as_mut().expect("encoder driver") {
            Driver::Inline(owned) => {
                // An optional converter must never prevent recording startup.
                let _ = owned.encoder.set_conversion_threads(workers);
            }
            #[cfg(any(test, feature = "bench-synthetic-input"))]
            Driver::Threaded(_) => {}
        }
    }

    pub(super) fn opened_video_encoder(&self) -> (&str, bool) {
        match self.driver.as_ref().expect("encoder driver") {
            Driver::Inline(owned) => owned.encoder.opened_video_encoder(),
            #[cfg(any(test, feature = "bench-synthetic-input"))]
            Driver::Threaded(threaded) => (&threaded.video_encoder, threaded.hardware),
        }
    }

    pub(super) fn tick(&mut self) -> Result<()> {
        match self.driver.as_mut().expect("encoder driver") {
            Driver::Inline(owned) => owned.tick(),
            #[cfg(any(test, feature = "bench-synthetic-input"))]
            Driver::Threaded(threaded) => threaded.check(),
        }
    }

    pub(super) fn pause(&mut self) -> Result<()> {
        self.set_paused(true)
    }
    pub(super) fn resume(&mut self) -> Result<()> {
        self.set_paused(false)
    }
    fn set_paused(&mut self, paused: bool) -> Result<()> {
        match self.driver.as_mut().expect("encoder driver") {
            Driver::Inline(owned) => {
                if paused {
                    owned.pause();
                } else {
                    owned.resume();
                }
                Ok(())
            }
            #[cfg(any(test, feature = "bench-synthetic-input"))]
            Driver::Threaded(threaded) => {
                let (ack, receiver) = crossbeam_channel::bounded(1);
                threaded.command(if paused {
                    Command::Pause(ack)
                } else {
                    Command::Resume(ack)
                })?;
                threaded.acknowledge(&receiver)
            }
        }
    }

    pub(super) fn push_owned_rgba_frame_at_pts(
        &mut self,
        pts: u64,
        pixels: VideoBuffer,
    ) -> Result<VideoBuffer> {
        let frame = VideoWork {
            pts,
            pixels,
            #[cfg(feature = "bench-pipeline-timing")]
            admitted: Instant::now(),
        };
        match self.driver.as_mut().expect("encoder driver") {
            Driver::Inline(owned) => owned.video(frame),
            #[cfg(any(test, feature = "bench-synthetic-input"))]
            Driver::Threaded(threaded) => {
                threaded.check()?;
                let previous = threaded
                    .mailbox
                    .lock()
                    .unwrap_or_else(|e| e.into_inner())
                    .replace(frame);
                let _ = threaded.wake.try_send(());
                Ok(previous
                    .or_else(|| threaded.recycled.try_recv().ok())
                    .unwrap_or_default())
            }
        }
    }

    #[cfg(test)]
    pub(super) fn finish_at_pts(self, endpoint: u64) -> Result<StreamingEncoderReport> {
        self.finish(endpoint, None, Instant::now(), CancellationToken::default())
    }
    pub(super) fn finish_at_duration_ms(
        self,
        endpoint: u64,
        duration_ms: u64,
        stopped_at: Instant,
        cancellation: CancellationToken,
    ) -> Result<StreamingEncoderReport> {
        self.finish(endpoint, Some(duration_ms), stopped_at, cancellation)
    }
    fn finish(
        mut self,
        endpoint: u64,
        duration_ms: Option<u64>,
        stopped_at: Instant,
        cancellation: CancellationToken,
    ) -> Result<StreamingEncoderReport> {
        match self.driver.take().expect("encoder driver") {
            Driver::Inline(owned) => owned.finish(endpoint, duration_ms, stopped_at, cancellation),
            #[cfg(any(test, feature = "bench-synthetic-input"))]
            Driver::Threaded(threaded) => {
                // Join even if the channel closed after a worker failure.
                let _ = threaded.command(Command::Finish(
                    endpoint,
                    duration_ms,
                    stopped_at,
                    cancellation,
                ));
                threaded.worker.join().map_err(|_| {
                    ScreenRecorderError::Encode("recording encoder worker panicked".into())
                })?
            }
        }
    }
}

#[cfg(any(test, feature = "bench-synthetic-input"))]
impl Drop for RecordingEncoder {
    fn drop(&mut self) {
        if let Some(Driver::Threaded(threaded)) = self.driver.take() {
            let _ = threaded.command(Command::Cancel);
            let _ = threaded.worker.join();
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn config(path: PathBuf) -> StreamingEncoderConfig {
        StreamingEncoderConfig {
            loop_animated_images: true,
            output_path: path,
            format: ExportFormat::Mp4,
            width: 16,
            height: 16,
            fps: 10,
            codec: VideoCodec::H264,
            execution_mode: ExportExecutionMode::SoftwareOnly,
            video: VideoEncodeConfig {
                quality: 80,
                speed: VideoEncodingSpeed::VeryFast,
            },
            encode_threads: 1,
            audio: Vec::new(),
        }
    }

    #[test]
    fn audio_drain_uses_the_accepted_stop_in_both_encoder_drivers() {
        use snow_audio_recorder::{
            AudioDeviceInfo, AudioResult, DeviceFlow,
            backend::{AudioBackend, AudioRecorderEngine, EngineEvent},
        };

        struct ObserveStop(Sender<Instant>);

        impl AudioBackend for ObserveStop {
            fn enumerate_devices(&self, _: DeviceFlow) -> AudioResult<Vec<AudioDeviceInfo>> {
                Ok(Vec::new())
            }

            fn create_engine(
                &self,
                _: AudioStreamConfig,
                _: &snow_audio_recorder::AudioControlHandle,
            ) -> AudioResult<Box<dyn AudioRecorderEngine>> {
                Ok(Box::new(Self(self.0.clone())))
            }
        }

        impl AudioRecorderEngine for ObserveStop {
            fn poll(&mut self, _: Duration) -> AudioResult<EngineEvent> {
                std::thread::yield_now();
                Ok(EngineEvent::Idle)
            }

            fn drain_pending(&mut self, stopped_at: Instant) -> Vec<AudioEvent> {
                self.0.send(stopped_at).unwrap();
                Vec::new()
            }
        }

        let directory = tempfile::tempdir().unwrap();
        for asynchronous in [false, true] {
            let (observed, received) = crossbeam_channel::bounded(1);
            let recording_stop = Arc::new(OnceLock::new());
            let stream = AudioSession::builder()
                .with_backend(Arc::new(ObserveStop(observed)))
                .build()
                .unwrap()
                .start_streaming(AudioStreamConfig {
                    recording_stop: Some(recording_stop.clone()),
                    ..Default::default()
                })
                .unwrap();
            let origin = Instant::now() - Duration::from_secs(5);
            let stopped_at = origin + Duration::from_millis(100);
            let clock = RecordingClock::new(origin);
            clock.controller().mark_pause(stopped_at);
            let mut settings = config(directory.path().join(format!("stop-{asynchronous}.mp4")));
            let audio = RecordingAudioConfig {
                system: true,
                bitrate_kbps: 128,
                ..Default::default()
            };
            settings.audio = audio.tracks(ExportFormat::Mp4);
            let mut encoder = RecordingEncoder::new(
                settings,
                Some(stream),
                audio,
                clock,
                asynchronous,
                (0, false),
            )
            .unwrap();
            encoder
                .push_owned_rgba_frame_at_pts(0, vec![80; 16 * 16 * 4].into())
                .unwrap();
            recording_stop.set(stopped_at).unwrap();
            assert_eq!(
                received.recv_timeout(Duration::from_secs(5)).unwrap(),
                stopped_at
            );
            encoder
                .finish_at_duration_ms(1, 100, stopped_at, CancellationToken::default())
                .unwrap();
        }
    }

    #[test]
    fn audio_finalization_uses_video_endpoint_after_delayed_shutdown_and_recovery() {
        use ffmpeg_next::Rescale;

        let directory = tempfile::tempdir().unwrap();
        for mode in [RecordingAudioMode::Mixed, RecordingAudioMode::Separate] {
            for fps in [10, 30] {
                for recover in [false, true] {
                    let path = directory
                        .path()
                        .join(format!("endpoint-{fps}-{recover}-{mode:?}.mp4"));
                    let mut settings = config(path.clone());
                    settings.fps = fps;
                    let audio = RecordingAudioConfig {
                        system: true,
                        microphone: true,
                        mode,
                        bitrate_kbps: 128,
                        ..Default::default()
                    };
                    settings.audio = audio.tracks(ExportFormat::Mp4);
                    let track_count = settings.audio.len();
                    // A completed one-second active timeline followed by slow device
                    // teardown. No sleeps or hardware are needed to reproduce the
                    // old flush extending audio to the still-advancing wall clock.
                    let started = Instant::now() - Duration::from_secs(5);
                    let clock = RecordingClock::new(started);
                    clock
                        .controller()
                        .mark_pause(started + Duration::from_millis(400));
                    clock
                        .controller()
                        .mark_resume(started + Duration::from_millis(600));
                    clock
                        .controller()
                        .finalize(started + Duration::from_millis(1200));
                    let mut owned = OwnedEncoder::new(
                        StreamingEncoder::builder(settings).recoverable(),
                        None,
                        audio,
                        clock,
                        (0, false),
                    )
                    .unwrap();
                    // Exercise denoising across the final full slot and the 1 ms tail.
                    owned.mixer.as_mut().unwrap().insert_samples(
                        AudioSourceKind::Microphone,
                        47_520,
                        &[4000; 2 * SLOT_SAMPLES],
                        &(0..u64::MAX),
                    );
                    for pts in [0, 1] {
                        owned
                            .encoder
                            .push_raster_rgba_frame_at_pts(pts, vec![80; 16 * 16 * 4].into())
                            .unwrap();
                    }
                    if recover {
                        owned
                            .encoder
                            .recover_to_software("delayed shutdown fixture")
                            .unwrap();
                        owned
                            .encoder
                            .push_raster_rgba_frame_at_pts(
                                u64::from(fps / 2),
                                vec![90; 16 * 16 * 4].into(),
                            )
                            .unwrap();
                    }
                    let report = owned
                        .finish(
                            u64::from(fps) + 1,
                            Some(1001),
                            started + Duration::from_millis(1200),
                            CancellationToken::default(),
                        )
                        .unwrap();
                    assert_eq!(report.encoded_audio_frames, 48_048 * track_count as u64);
                    assert_eq!(report.recovery_count, u32::from(recover));
                    let mut media = ffmpeg_next::format::input(&path).unwrap();
                    let mut audio_pts: BTreeMap<usize, Vec<i64>> = BTreeMap::new();
                    let mut audio_ends = BTreeMap::new();
                    let mut video_end = 0;
                    for (stream, packet) in media.packets() {
                        let end = (packet.pts().unwrap() + packet.duration())
                            .rescale(stream.time_base(), (1, 1000));
                        if stream.parameters().medium() == ffmpeg_next::media::Type::Audio {
                            audio_pts
                                .entry(stream.index())
                                .or_default()
                                .push(packet.pts().unwrap());
                            audio_ends.insert(stream.index(), end);
                        } else {
                            video_end = end;
                        }
                    }
                    assert_eq!(video_end, 1001);
                    assert_eq!(audio_pts.len(), track_count);
                    for points in audio_pts.values() {
                        assert!(points.len() >= 47);
                        assert!(points.windows(2).all(|pair| pair[1] - pair[0] == 1024));
                    }
                    // Preserve codec padding internally but clip presentation to the exact Stop time.
                    for end in audio_ends.values() {
                        assert_eq!(*end, 1001, "audio end {end}");
                    }
                    assert!(
                        audio_ends
                            .values()
                            .all(|end| Some(end) == audio_ends.values().next())
                    );
                }
            }
        }
    }

    #[test]
    fn ordinary_audio_finalization_failure_retains_staging_video() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("unpublished.mp4");
        let mut owned = OwnedEncoder::new(
            StreamingEncoder::builder(config(path.clone())),
            None,
            RecordingAudioConfig::default(),
            RecordingClock::new(Instant::now() - Duration::from_millis(100)),
            (0, false),
        )
        .unwrap();
        owned
            .encoder
            .push_raster_rgba_frame_at_pts(0, vec![80; 16 * 16 * 4].into())
            .unwrap();
        owned.mixer = Some(LiveAudioMixer::new(RecordingAudioConfig {
            system: true,
            mode: RecordingAudioMode::Separate,
            ..Default::default()
        }));
        let error = owned
            .finish(100, None, Instant::now(), CancellationToken::default())
            .unwrap_err()
            .to_string();
        assert!(
            error.contains("unknown streaming audio track: system"),
            "{error}"
        );
        assert!(error.contains("recoverable media is retained"), "{error}");
        assert!(!path.exists());
        let retained = std::fs::read_dir(directory.path())
            .unwrap()
            .next()
            .unwrap()
            .unwrap()
            .path();
        assert!(retained.join("unpublished.mp4").is_file());
        assert!(retained.join("timeline.txt").is_file());
        assert_eq!(video_end_ms(&retained.join("unpublished.mp4")), 10_000);
    }

    fn video_end_ms(path: &std::path::Path) -> i64 {
        use ffmpeg_next::{self as ffmpeg, Rescale};
        let mut media = ffmpeg::format::input(path).unwrap();
        let stream = media.streams().best(ffmpeg::media::Type::Video).unwrap();
        let index = stream.index();
        let time_base = stream.time_base();
        media
            .packets()
            .filter(|(stream, _)| stream.index() == index)
            .map(|(_, packet)| {
                (packet.pts().unwrap() + packet.duration()).rescale(time_base, (1, 1000))
            })
            .max()
            .unwrap()
    }

    #[test]
    fn both_encoder_drivers_preserve_static_capture_at_the_frozen_boundary() {
        for asynchronous in [false, true] {
            let directory = tempfile::tempdir().unwrap();
            let path = directory.path().join("source.mp4");
            let start = Instant::now() - Duration::from_secs(20);
            let clock = RecordingClock::new(start);
            clock
                .controller()
                .mark_pause(start + Duration::from_millis(10_037));
            let mut encoder = RecordingEncoder::new(
                StreamingEncoder::builder(config(path.clone())).software_only(),
                None,
                RecordingAudioConfig::default(),
                clock,
                asynchronous,
                (0, false),
            )
            .unwrap();
            // The threaded path must also drain its accepted mailbox image before sealing.
            encoder
                .push_owned_rgba_frame_at_pts(0, vec![80; 16 * 16 * 4].into())
                .unwrap();
            let error = encoder
                .preserve_failure(ScreenRecorderError::Encode("capture source failed".into()));
            drop(encoder);
            let message = error.to_string();
            let retained = PathBuf::from(
                message
                    .split("recoverable media is retained in ")
                    .nth(1)
                    .unwrap(),
            );
            assert_eq!(video_end_ms(&retained.join("source.mp4")), 10_037);
            assert!(!path.exists());
        }
    }

    #[test]
    fn audio_finalization_failure_retains_recoverable_video() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("unpublished.mp4");
        let mut owned = OwnedEncoder::new(
            StreamingEncoder::builder(config(path.clone())).recoverable(),
            None,
            RecordingAudioConfig::default(),
            RecordingClock::new(Instant::now() - Duration::from_millis(100)),
            (0, false),
        )
        .unwrap();
        // Fill the selected software preset's lookahead before failing audio:
        // this test promises to retain emitted packets, not queued codec input.
        for pts in 0..96 {
            owned
                .encoder
                .push_raster_rgba_frame_at_pts(pts, vec![80; 16 * 16 * 4].into())
                .unwrap();
        }
        // Inject a failed audio sink: the mixer has data but the encoder has no
        // audio track. The stop boundary must retain already emitted video.
        owned.mixer = Some(LiveAudioMixer::new(RecordingAudioConfig {
            system: true,
            mode: RecordingAudioMode::Separate,
            ..Default::default()
        }));
        let error = owned
            .finish(100, None, Instant::now(), CancellationToken::default())
            .unwrap_err()
            .to_string();
        assert!(
            error.contains("unknown streaming audio track: system"),
            "{error}"
        );
        assert!(error.contains("recoverable media is retained"), "{error}");
        assert!(!path.exists());
        let retained = std::fs::read_dir(directory.path())
            .unwrap()
            .next()
            .unwrap()
            .unwrap()
            .path();
        let manifest = std::fs::read_to_string(retained.join("timeline.txt")).unwrap();
        let video = manifest
            .lines()
            .find(|line| line.starts_with("video\t0\t"))
            .unwrap();
        let packets = video.split('\t').nth(2).unwrap().parse::<u64>().unwrap();
        assert!(packets > 0, "{manifest}");
    }

    #[test]
    fn static_admission_waits_for_durable_packets_in_both_encoder_drivers() {
        use ffmpeg_next::Rescale;

        let directory = tempfile::tempdir().unwrap();
        for asynchronous in [false, true] {
            let path = directory.path().join(format!("static-{asynchronous}.mp4"));
            let mut encoder = RecordingEncoder::new(
                StreamingEncoder::builder(config(path.clone()))
                    .recoverable()
                    .software_only(),
                None,
                RecordingAudioConfig::default(),
                RecordingClock::new(Instant::now()),
                asynchronous,
                (0, false),
            )
            .unwrap();
            assert!(encoder.needs_video_frame(false));
            encoder
                .push_owned_rgba_frame_at_pts(0, [80, 80, 80, 255].repeat(16 * 16).into())
                .unwrap();
            // The acknowledgment covers accepted video and its published
            // admission state, independent of worker scheduling.
            encoder.pause().unwrap();
            assert!(encoder.needs_video_frame(false));
            encoder.resume().unwrap();
            let mut pts = 1;
            while pts < 32 && encoder.needs_video_frame(false) {
                encoder
                    .push_owned_rgba_frame_at_pts(pts, [80, 80, 80, 255].repeat(16 * 16).into())
                    .unwrap();
                encoder.pause().unwrap();
                encoder.resume().unwrap();
                pts += 1;
            }
            assert!(!encoder.needs_video_frame(false));
            assert!(encoder.needs_video_frame(true));
            let endpoint = pts + 100;
            let report = encoder.finish_at_pts(endpoint).unwrap();
            assert_eq!(report.encoded_frames, pts);

            let mut media = ffmpeg_next::format::input(&path).unwrap();
            let stream = media
                .streams()
                .best(ffmpeg_next::media::Type::Video)
                .unwrap();
            // MP4 packet durations follow decode order. With B-frames the presentation
            // endpoint is the track duration, not the largest PTS plus decode duration.
            let end = stream.duration().rescale(stream.time_base(), (1, 10));
            let mut decoder =
                ffmpeg_next::codec::context::Context::from_parameters(stream.parameters())
                    .unwrap()
                    .decoder()
                    .video()
                    .unwrap();
            let mut decoded = ffmpeg_next::frame::Video::empty();
            let mut decoded_count = 0;
            for (_, packet) in media.packets() {
                decoder.send_packet(&packet).unwrap();
                while decoder.receive_frame(&mut decoded).is_ok() {
                    decoded_count += 1;
                }
            }
            decoder.send_eof().unwrap();
            while decoder.receive_frame(&mut decoded).is_ok() {
                decoded_count += 1;
            }
            assert_eq!(decoded_count, report.encoded_frames);
            assert_eq!(end, endpoint as i64);
        }
    }

    #[test]
    fn worker_preserves_accepted_pts_and_durations_across_control_acknowledgments() {
        let directory = tempfile::tempdir().unwrap();
        let mut outputs = Vec::new();
        for asynchronous in [false, true] {
            let path = directory.path().join(format!("{asynchronous}.mp4"));
            let mut encoder = RecordingEncoder::new(
                config(path.clone()),
                None,
                RecordingAudioConfig::default(),
                RecordingClock::new(Instant::now()),
                asynchronous,
                (0, false),
            )
            .unwrap();
            for pts in [0, 2, 6, 9] {
                encoder
                    .push_owned_rgba_frame_at_pts(pts, vec![pts as u8 * 20; 16 * 16 * 4].into())
                    .unwrap();
                // Acknowledgment drains previously accepted video; deterministic
                // ordering without sleeps or assumptions about thread scheduling.
                encoder.pause().unwrap();
                encoder.resume().unwrap();
            }
            assert_eq!(encoder.finish_at_pts(10).unwrap().encoded_frames, 4);
            let mut media = ffmpeg_next::format::input(&path).unwrap();
            let packets: Vec<_> = media
                .packets()
                .map(|(_, packet)| (packet.pts(), packet.duration()))
                .collect();
            assert_eq!(packets.len(), 4);
            outputs.push(packets);
        }
        assert_eq!(outputs[0], outputs[1]);
    }

    #[test]
    fn worker_preserves_encoded_pixels_for_common_edge_and_text_sequence() {
        let directory = tempfile::tempdir().unwrap();
        let mut outputs = Vec::new();
        for asynchronous in [false, true] {
            let path = directory.path().join(format!("quality-{asynchronous}.mp4"));
            let mut settings = config(path.clone());
            settings.width = 128;
            settings.height = 96;
            let mut encoder = RecordingEncoder::new(
                settings,
                None,
                RecordingAudioConfig::default(),
                RecordingClock::new(Instant::now()),
                asynchronous,
                (0, false),
            )
            .unwrap();
            for pts in 0..12 {
                assert_eq!(encoder.opened_video_encoder(), ("libx264", false));
                let mut pixels = vec![0; 128 * 96 * 4];
                for y in 0..96 {
                    for x in 0..128 {
                        // One-pixel edges, moving color boundaries and repeated
                        // bitmap E glyphs expose changes hidden by flat fixtures.
                        let glyph_x = x % 8;
                        let glyph_y = y % 12;
                        let glyph = glyph_x == 1 || (glyph_x < 6 && [1, 5, 9].contains(&glyph_y));
                        let color = if y < 48 {
                            if glyph {
                                [255, 255, 255, 255]
                            } else {
                                [0, 0, 0, 255]
                            }
                        } else {
                            [
                                (x + pts as usize * 7) as u8,
                                (y * 2) as u8,
                                if (x + y) % 2 == 0 { 255 } else { 0 },
                                255,
                            ]
                        };
                        pixels[(y * 128 + x) * 4..(y * 128 + x + 1) * 4].copy_from_slice(&color);
                    }
                }
                encoder
                    .push_owned_rgba_frame_at_pts(pts, pixels.into())
                    .unwrap();
                // Compare an identical admitted sequence, independently of the
                // mailbox's separately tested replacement policy.
                encoder.pause().unwrap();
                encoder.resume().unwrap();
            }
            assert_eq!(encoder.finish_at_pts(12).unwrap().encoded_frames, 12);
            let mut media = ffmpeg_next::format::input(&path).unwrap();
            let packets: Vec<_> = media
                .packets()
                .map(|(_, packet)| {
                    (
                        packet.pts(),
                        packet.duration(),
                        packet.data().unwrap().to_vec(),
                    )
                })
                .collect();
            assert_eq!(packets.len(), 12);
            outputs.push(packets);
        }
        // Identical H.264 packets imply identical decoded pixels, a stronger
        // condition than a PSNR/SSIM tolerance for this execution-only change.
        assert_eq!(outputs[0], outputs[1]);
    }

    #[test]
    fn worker_initialization_failure_and_invalid_frame_do_not_publish_output() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("failed.mp4");
        let mut invalid = config(path.clone());
        invalid.fps = 0;
        assert!(
            RecordingEncoder::new(
                invalid,
                None,
                RecordingAudioConfig::default(),
                RecordingClock::new(Instant::now()),
                true,
                (0, false)
            )
            .is_err()
        );
        let mut encoder = RecordingEncoder::new(
            config(path.clone()),
            None,
            RecordingAudioConfig::default(),
            RecordingClock::new(Instant::now()),
            true,
            (0, false),
        )
        .unwrap();
        let _ = encoder.push_owned_rgba_frame_at_pts(0, vec![0; 4].into());
        assert!(encoder.pause().is_err());
        assert!(encoder.finish_at_pts(1).is_err());
        assert!(!path.exists());
        assert_eq!(std::fs::read_dir(directory.path()).unwrap().count(), 0);
    }

    #[test]
    fn cancellation_reaches_final_publication_in_both_encoder_drivers() {
        for threaded in [false, true] {
            let directory = tempfile::tempdir().unwrap();
            let path = directory.path().join("previous.mp4");
            std::fs::write(&path, b"prior output").unwrap();
            let mut encoder = RecordingEncoder::new(
                config(path.clone()),
                None,
                RecordingAudioConfig::default(),
                RecordingClock::new(Instant::now()),
                threaded,
                (0, false),
            )
            .unwrap();
            encoder
                .push_owned_rgba_frame_at_pts(0, vec![0; 16 * 16 * 4].into())
                .unwrap();
            let token = CancellationToken::default();
            token.cancel();
            assert!(matches!(
                encoder.finish_at_duration_ms(1, 100, Instant::now(), token),
                Err(ScreenRecorderError::ExportCanceled)
            ));
            assert_eq!(std::fs::read(path).unwrap(), b"prior output");
            assert_eq!(directory.path().read_dir().unwrap().count(), 1);
        }
    }

    #[test]
    fn dropping_worker_cancels_and_removes_staging_output() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("cancel.mp4");
        let mut encoder = RecordingEncoder::new(
            config(path.clone()),
            None,
            RecordingAudioConfig::default(),
            RecordingClock::new(Instant::now()),
            true,
            (0, false),
        )
        .unwrap();
        encoder
            .push_owned_rgba_frame_at_pts(0, vec![0; 16 * 16 * 4].into())
            .unwrap();
        drop(encoder);
        assert!(!path.exists());
        assert_eq!(std::fs::read_dir(directory.path()).unwrap().count(), 0);
    }

    #[test]
    fn padded_frames_return_their_own_damage_history() {
        let directory = tempfile::tempdir().unwrap();
        let mut input = config(directory.path().join("padded.mp4"));
        input.width = 15;
        input.height = 13;
        let mut encoder = RecordingEncoder::new(
            StreamingEncoder::builder(input).pad_animation_canvas(),
            None,
            RecordingAudioConfig::default(),
            RecordingClock::new(Instant::now()),
            false,
            (0, false),
        )
        .unwrap();
        for pts in 0..3 {
            let input = VideoBuffer {
                pixels: vec![pts as u8; 15 * 13 * 4].into(),
                history: Some(History {
                    generation: pts,
                    overlays: Rows::new((15, 13)),
                }),
            };
            let returned = encoder.push_owned_rgba_frame_at_pts(pts, input).unwrap();
            assert_eq!(returned.pixels, vec![pts as u8; 15 * 13 * 4]);
            assert_eq!(returned.history.unwrap().generation, pts);
        }
        encoder.finish_at_pts(3).unwrap();
    }

    #[test]
    fn slow_worker_replaces_only_waiting_frames_and_preserves_storage_history() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("slow.mp4");
        let mut encoder = RecordingEncoder::new(
            config(path),
            None,
            RecordingAudioConfig::default(),
            RecordingClock::new(Instant::now()),
            true,
            (0, false),
        )
        .unwrap();
        let (entered, observed) = crossbeam_channel::bounded(1);
        let (release, proceed) = crossbeam_channel::bounded(1);
        let Driver::Threaded(worker) = encoder.driver.as_ref().unwrap() else {
            panic!("worker");
        };
        worker.mailbox.lock().unwrap().before_video = Some((entered, proceed));
        let buffer = |value| VideoBuffer {
            pixels: vec![value as u8; 16 * 16 * 4].into(),
            history: Some(History {
                generation: value,
                overlays: Rows::new((16, 16)),
            }),
        };
        encoder.push_owned_rgba_frame_at_pts(0, buffer(10)).unwrap();
        observed.recv_timeout(Duration::from_secs(5)).unwrap();
        assert!(
            encoder
                .push_owned_rgba_frame_at_pts(1, buffer(20))
                .unwrap()
                .pixels
                .is_empty()
        );
        for (pts, expected, replacement) in [(2, 20, 30), (5, 30, 40)] {
            let recycled = encoder
                .push_owned_rgba_frame_at_pts(pts, buffer(replacement))
                .unwrap();
            assert_eq!(recycled.pixels, vec![expected as u8; 16 * 16 * 4]);
            assert_eq!(recycled.history.unwrap().generation, expected);
        }
        let Driver::Threaded(worker) = encoder.driver.as_ref().unwrap() else {
            panic!("worker");
        };
        assert_eq!(
            worker.mailbox.lock().unwrap().video.as_ref().unwrap().pts,
            5
        );
        release.send(()).unwrap();
        encoder.pause().unwrap();
        let report = encoder.finish_at_pts(10).unwrap();
        assert_eq!(report.encoded_frames, 2);
        assert_eq!(report.queued_video_replacements, 2);
    }

    #[test]
    fn cancellation_does_not_drain_waiting_video_after_current_work_finishes() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("cancel-slow.mp4");
        let mut encoder = RecordingEncoder::new(
            config(path.clone()),
            None,
            RecordingAudioConfig::default(),
            RecordingClock::new(Instant::now()),
            true,
            (0, false),
        )
        .unwrap();
        let (entered, observed) = crossbeam_channel::bounded(1);
        let (release, proceed) = crossbeam_channel::bounded(1);
        let Driver::Threaded(worker) = encoder.driver.as_ref().unwrap() else {
            panic!("worker");
        };
        worker.mailbox.lock().unwrap().before_video = Some((entered, proceed));
        encoder
            .push_owned_rgba_frame_at_pts(0, vec![0; 16 * 16 * 4].into())
            .unwrap();
        observed.recv_timeout(Duration::from_secs(5)).unwrap();
        // Invalid waiting storage must never reach FFmpeg after cancellation.
        encoder
            .push_owned_rgba_frame_at_pts(1, vec![0; 4].into())
            .unwrap();
        let Driver::Threaded(worker) = encoder.driver.as_ref().unwrap() else {
            panic!("worker");
        };
        worker.command(Command::Cancel).unwrap();
        release.send(()).unwrap();
        assert!(matches!(
            encoder.finish_at_pts(2),
            Err(ScreenRecorderError::ExportCanceled)
        ));
        assert!(!path.exists());
        assert_eq!(std::fs::read_dir(directory.path()).unwrap().count(), 0);
    }

    #[test]
    fn worker_failure_wakes_acknowledgment_even_when_queued_command_retains_its_sender() {
        let directory = tempfile::tempdir().unwrap();
        let mut encoder = RecordingEncoder::new(
            config(directory.path().join("ack-failure.mp4")),
            None,
            RecordingAudioConfig::default(),
            RecordingClock::new(Instant::now()),
            true,
            (0, false),
        )
        .unwrap();
        let (entered, observed) = crossbeam_channel::bounded(1);
        let (release, proceed) = crossbeam_channel::bounded(1);
        let Driver::Threaded(worker) = encoder.driver.as_ref().unwrap() else {
            panic!("worker");
        };
        worker.mailbox.lock().unwrap().before_video = Some((entered, proceed));
        encoder
            .push_owned_rgba_frame_at_pts(0, vec![0; 4].into())
            .unwrap();
        observed.recv_timeout(Duration::from_secs(5)).unwrap();
        let Driver::Threaded(worker) = encoder.driver.as_ref().unwrap() else {
            panic!("worker");
        };
        let (ack, acknowledgment) = crossbeam_channel::bounded(1);
        worker.command(Command::Pause(ack)).unwrap();
        release.send(()).unwrap();
        assert!(matches!(
            worker.stopped.recv_timeout(Duration::from_secs(5)),
            Err(crossbeam_channel::RecvTimeoutError::Disconnected)
        ));
        assert!(worker.acknowledge(&acknowledgment).is_err());
        assert!(encoder.finish_at_pts(1).is_err());
        assert_eq!(std::fs::read_dir(directory.path()).unwrap().count(), 0);
    }

    #[test]
    fn latest_video_replaces_only_waiting_storage() {
        let mut mailbox = Mailbox::default();
        let frame = |pts| VideoWork {
            pts,
            pixels: vec![pts as u8; 64].into(),
            #[cfg(feature = "bench-pipeline-timing")]
            admitted: Instant::now(),
        };
        assert!(mailbox.replace(frame(0)).is_none());
        let processing = mailbox.video.take().unwrap();
        assert!(mailbox.replace(frame(1)).is_none());
        assert_eq!(mailbox.replace(frame(2)).unwrap().pixels, vec![1; 64]);
        assert_eq!(processing.pts, 0);
        assert_eq!(mailbox.video.as_ref().unwrap().pts, 2);
        assert_eq!(mailbox.replacements, 1);
    }
}
