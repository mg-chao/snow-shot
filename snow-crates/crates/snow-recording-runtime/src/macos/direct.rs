//! The application session facade. All native objects live and die on one worker.
use super::*;
use crate::{DirectRecordingConfig, RecordingState};
use snow_macos::desktop::DesktopTarget;
use snow_media::geometry::{DesktopRect, DesktopSpace};
use std::sync::{
    Arc,
    atomic::{AtomicU8, Ordering},
    mpsc,
};
use std::thread::JoinHandle;

fn capture_config(config: &DirectRecordingConfig) -> Result<DesktopConfig> {
    if !matches!(
        config.capture_backend,
        crate::CaptureBackendKind::Auto | crate::CaptureBackendKind::ScreenCaptureKit
    ) {
        return Err(ScreenRecorderError::UnsupportedFeature(
            "macOS recording requires ScreenCaptureKit".into(),
        ));
    }
    let mut capture = DesktopConfig::new(DesktopTarget::Region(DesktopRect {
        space: DesktopSpace::Points,
        x: f64::from(config.region.x),
        y: f64::from(config.region.y),
        width: f64::from(config.region.width),
        height: f64::from(config.region.height),
    }));
    capture.fps = config.capture_fps;
    capture.follow_mouse = config.follow_mouse;
    capture.follow_mouse_options = config.follow_mouse_options;
    capture.follow_mouse_optimize_full_screen = config.follow_mouse_optimize_full_screen;
    capture.cursor = if config.show_cursor {
        snow_media::CursorMode::Embedded
    } else {
        snow_media::CursorMode::Hidden
    };
    capture.excluded_windows = config.excluded_windows.to_vec();
    capture.excluded_processes = config.excluded_processes.to_vec();
    capture.opaque = true;
    Ok(capture)
}

/// Must run off the main thread. Capture geometry remains in desktop points.
pub fn recording_dimensions(
    region: crate::RecordingRegion,
    maximum_width: Option<u32>,
    maximum_height: Option<u32>,
    format: ExportFormat,
) -> Result<PixelSize> {
    let capture = DesktopConfig::new(DesktopTarget::Region(DesktopRect {
        space: DesktopSpace::Points,
        x: f64::from(region.x),
        y: f64::from(region.y),
        width: f64::from(region.width),
        height: f64::from(region.height),
    }));
    resolve_dimensions(&capture, maximum_width, maximum_height, format)
}
fn resolve_dimensions(
    capture: &DesktopConfig,
    maximum_width: Option<u32>,
    maximum_height: Option<u32>,
    format: ExportFormat,
) -> Result<PixelSize> {
    let native = capture
        .capabilities()
        .map_err(native_error)?
        .transform
        .output;
    output_dimensions(native, maximum_width, maximum_height, format)
}
fn output_dimensions(
    native: PixelSize,
    maximum_width: Option<u32>,
    maximum_height: Option<u32>,
    format: ExportFormat,
) -> Result<PixelSize> {
    let (width, height) = snow_recording_export::scaled_output_dimensions(
        native.width,
        native.height,
        maximum_width,
        maximum_height,
        format,
    );
    PixelSize::new(width, height).map_err(|e| ScreenRecorderError::InvalidConfig(e.to_string()))
}
fn native_config(
    config: DirectRecordingConfig,
    cancellation: crate::CancellationToken,
) -> Result<(NativeRecordingConfig, DesktopSession)> {
    let mut capture = capture_config(&config)?;
    capture.cancellation = cancellation;
    let prepared = PreparedDesktop::new(capture).map_err(native_error)?;
    let native = prepared.native_size();
    let (width, height) = config.output_dimensions_for(native.width, native.height);
    let output = PixelSize::new(width, height)
        .map_err(|error| ScreenRecorderError::InvalidConfig(error.to_string()))?;
    let session = prepared.open(output).map_err(native_error)?;
    let effects = config.effects_config();
    let audio = (config.format == ExportFormat::Mp4
        && (config.enable_microphone || config.enable_system_audio))
        .then(|| {
            let mut audio = config.audio_stream_config(&session.config().cancellation);
            audio.system.required = config.enable_system_audio;
            audio.microphone.required = config.enable_microphone;
            audio
        });
    Ok((
        NativeRecordingConfig {
            audio_mode: config.audio_mode,
            audio_bitrate_kbps: config.audio_bitrate_kbps,
            output,
            fps: config.output_fps,
            format: config.format,
            loop_animated_images: config.loop_animated_images,
            video: config.video_encoding(),
            codec: config.codec,
            playback_source: config.playback_source,
            animation_source: config.animation_source,
            execution: config.format.encoder_mode(config.prefer_hardware_encoder),
            output_path: config.output_path,
            webcam: config.webcam,
            audio,
            effects: NativeEffectsConfig {
                mouse_effects_fps: config.mouse_effects_fps,
                keyboard_filter: config.keyboard_filter,
                clicks: effects.mouse_click_rgba[3] != 0,
                trail: effects.mouse_trail_rgba[3] != 0,
                click_rgba: effects.mouse_click_rgba,
                trail_rgba: effects.mouse_trail_rgba,
                trail_duration_ms: effects.mouse_trail_duration_ms,
                keyboard: effects.keyboard,
                reserve_playback_time: config.reserve_playback_time,
                show_keyboard: effects.show_keyboard,
                record_mouse_clicks: effects.record_mouse_clicks,
                record_mouse_scrolling: effects.record_mouse_scrolling,
                highlight_radius: effects.mouse_highlight_radius,
                highlight_rgba: if effects.show_cursor {
                    effects.mouse_highlight_rgba
                } else {
                    [0; 4]
                },
            },
        },
        session,
    ))
}
use crate::direct::ControlCommand as Command;
pub struct DirectSession {
    capture_viewport: crate::capture_viewport::CaptureViewportState,
    config: Option<DirectRecordingConfig>,
    commands: Option<crossbeam_channel::Sender<Command>>,
    worker: Option<JoinHandle<Result<NativeRecordingReport>>>,
    state: Arc<AtomicU8>,
    cancellation: crate::CancellationToken,
    audio_control: AudioControlHandle,
    exclusion_control: snow_macos::desktop::ExclusionControl,
    stop_requested: std::sync::atomic::AtomicBool,
    stop_boundary: Arc<OnceLock<Instant>>,
    control_clock: Arc<std::sync::Mutex<Option<RecordingClock>>>,
}
impl DirectSession {
    pub fn create(config: DirectRecordingConfig) -> Result<Self> {
        config
            .validate()
            .map_err(ScreenRecorderError::InvalidConfig)?;
        if config.format != ExportFormat::M4a {
            capture_config(&config)?;
            if config.capture_fps > 240 || config.output_fps > 240 {
                return Err(ScreenRecorderError::InvalidConfig(
                    "macOS recording requires 1..240 fps".into(),
                ));
            }
        }
        let audio_control = AudioControlHandle::new();
        audio_control.set_gain_db(
            snow_audio_recorder::AudioSourceKind::System,
            config.system_audio_gain_db,
        )?;
        audio_control.set_gain_db(
            snow_audio_recorder::AudioSourceKind::Microphone,
            config.microphone_gain_db,
        )?;
        Ok(Self {
            capture_viewport: Default::default(),
            config: Some(config),
            commands: None,
            worker: None,
            state: Arc::new(AtomicU8::new(0)),
            cancellation: Default::default(),
            audio_control,
            exclusion_control: Default::default(),
            stop_requested: std::sync::atomic::AtomicBool::new(false),
            stop_boundary: Default::default(),
            control_clock: Arc::new(std::sync::Mutex::new(None)),
        })
    }
    /// Clone before handing the session to the blocking start worker.
    pub fn cancellation(&self) -> crate::CancellationToken {
        self.cancellation.clone()
    }

    pub fn start(&mut self) -> Result<()> {
        if self.cancellation.is_canceled() {
            return Err(ScreenRecorderError::ExportCanceled);
        }
        let config = self.config.take().ok_or_else(|| {
            ScreenRecorderError::InvalidConfig("recording already started".into())
        })?;
        if config.format == ExportFormat::M4a {
            let (commands, worker) = crate::direct::audio_only::AudioWorker {
                controls: self.audio_control.clone(),
                state: self.state.clone(),
                control_clock: self.control_clock.clone(),
                stop_boundary: self.stop_boundary.clone(),
                cancellation: self.cancellation.clone(),
            }
            .start(config, |encoder| NativeRecordingReport {
                encoder,
                geometry_changes: 0,
                interruptions: 0,
                cpu_readbacks: 0,
            })?;
            self.commands = Some(commands);
            self.worker = Some(worker);
            return Ok(());
        }
        let (tx, rx) = crossbeam_channel::bounded(64);
        let (ready_tx, ready_rx) = mpsc::sync_channel(1);
        let state = self.state.clone();
        let cancellation = self.cancellation.clone();
        let audio_control = self.audio_control.clone();
        let exclusion_control = self.exclusion_control.clone();
        let stop_boundary = Arc::clone(&self.stop_boundary);
        let control_clock = Arc::clone(&self.control_clock);
        let capture_viewport = self.capture_viewport.clone();
        let worker = std::thread::Builder::new()
            .name("snow-macos-recording".into())
            .spawn(move || {
                snow_core::qos::apply_current_thread();
                let result = (|| {
                    let (mut config, mut capture) = native_config(config, cancellation)?;
                    config.validate(capture.config())?;
                    capture.set_exclusion_control(exclusion_control);
                    if let Some(audio) = &mut config.audio {
                        audio.recording_stop = Some(stop_boundary.clone());
                    }
                    let mut recording = NativeRecordingSession::start_prepared(
                        config,
                        capture,
                        audio_control.clone(),
                        |recording| {
                            recording.set_stop_boundary(Arc::clone(&stop_boundary));
                            *control_clock.lock().unwrap_or_else(|e| e.into_inner()) =
                                Some(recording.source_clock());
                            capture_viewport.publish(
                                recording.accepted_transform,
                                recording.accepted_follow_sample,
                            );
                            state.store(1, Ordering::Release);
                            let _ = ready_tx.send(());
                        },
                    )?;
                    loop {
                        if let Some(at) = stop_boundary.get().copied() {
                            recording.freeze_source(at);
                            return recording.finish_at(at);
                        }
                        let command = if recording.paused {
                            match rx.recv_timeout(Duration::from_millis(20)) {
                                Ok(command) => Some(command),
                                Err(crossbeam_channel::RecvTimeoutError::Timeout) => None,
                                Err(_) => return Err(ScreenRecorderError::ExportCanceled),
                            }
                        } else {
                            match rx.try_recv() {
                                Ok(command) => Some(command),
                                Err(crossbeam_channel::TryRecvError::Empty) => None,
                                Err(_) => return Err(ScreenRecorderError::ExportCanceled),
                            }
                        };
                        match command {
                            Some(Command::Pause(at)) => {
                                recording.pause_capture_at(at);
                            }
                            Some(Command::Resume(at)) => {
                                recording.resume_capture(at);
                            }
                            Some(Command::Stop(at)) => {
                                recording.freeze_source(at);
                                return recording.finish_at(at);
                            }
                            Some(_) => return Err(ScreenRecorderError::ExportCanceled),
                            None => {}
                        }
                        match recording.step(Duration::from_millis(20)) {
                            Ok(true) => {
                                capture_viewport.publish(
                                    recording.accepted_transform,
                                    recording.accepted_follow_sample,
                                );
                            }
                            Ok(false) => {}
                            Err(error) => return Err(recording.preserve_failure(error)),
                        }
                    }
                })();
                state.store(3, Ordering::Release);
                audio_control.mark_stopped();
                result
            })
            .map_err(ScreenRecorderError::Io)?;
        match crate::worker_startup::started_worker(
            worker,
            ready_rx.recv().is_ok(),
            "macOS recording",
        ) {
            Ok(worker) => {
                self.worker = Some(worker);
                self.commands = Some(tx);
                Ok(())
            }
            Err(error) => {
                self.state.store(3, Ordering::Release);
                self.audio_control.mark_stopped();
                self.control_clock
                    .lock()
                    .unwrap_or_else(|e| e.into_inner())
                    .take();
                Err(error)
            }
        }
    }
    fn send(&self, command: Command) -> Result<()> {
        self.commands
            .as_ref()
            .ok_or_else(|| ScreenRecorderError::InvalidConfig("recording has not started".into()))?
            .try_send(command)
            .map_err(|_| ScreenRecorderError::Encode("recording worker stopped".into()))
    }
    pub fn capture_viewport(&self) -> Option<crate::CaptureViewport> {
        self.capture_viewport.snapshot()
    }

    pub fn follow_snapshot(&self) -> Option<crate::FollowSnapshot> {
        self.capture_viewport.follow_snapshot()
    }

    pub fn audio_control(&self) -> AudioControlHandle {
        self.audio_control.clone()
    }
    pub fn request_exclusions(
        &self,
        windows: Vec<u32>,
        processes: Vec<i32>,
        required: Vec<u32>,
    ) -> Result<u64> {
        self.exclusion_control
            .request(windows, processes, required)
            .map_err(native_error)
    }
    pub fn exclusion_status(&self) -> (u64, u64, u32) {
        self.exclusion_control.status()
    }
    pub fn pause(&self) -> Result<()> {
        self.transition(1, 2)
    }
    pub fn resume(&self) -> Result<()> {
        self.transition(2, 1)
    }
    fn transition(&self, from: u8, to: u8) -> Result<()> {
        let control = self.control_clock.lock().unwrap_or_else(|e| e.into_inner());
        let sender = self.commands.as_ref().ok_or_else(|| {
            ScreenRecorderError::InvalidConfig("recording has not started".into())
        })?;
        if self.stop_requested.load(Ordering::Acquire) || self.state.load(Ordering::Acquire) != from
        {
            return Err(ScreenRecorderError::InvalidConfig(
                "invalid recording state transition".into(),
            ));
        }
        if sender.is_full() {
            return Err(ScreenRecorderError::InvalidConfig(
                "recording control queue is full".into(),
            ));
        }
        let at = Instant::now();
        let command = if to == 2 {
            Command::Pause(at)
        } else {
            Command::Resume(at)
        };
        if let Some(clock) = control.as_ref() {
            match command {
                Command::Pause(at) => clock.controller().mark_pause(at),
                Command::Resume(at) => clock.controller().mark_resume(at),
                _ => {}
            }
        }
        self.send(command)?;
        crate::direct::commit_transition(&self.state, from, to)
    }
    pub fn state(&self) -> RecordingState {
        match self.state.load(Ordering::Acquire) {
            0 => RecordingState::Created,
            1 => RecordingState::Running,
            2 => RecordingState::Paused,
            _ => RecordingState::Stopped,
        }
    }
    pub fn stop(mut self) -> Result<NativeRecordingReport> {
        self.request_stop()?;
        self.join()
    }
    pub fn request_stop(&self) -> Result<()> {
        let control = self.control_clock.lock().unwrap_or_else(|e| e.into_inner());
        if self.commands.is_none() {
            return Err(ScreenRecorderError::InvalidConfig(
                "recording has not started".into(),
            ));
        }
        if !self.stop_requested.swap(true, Ordering::AcqRel) {
            let at = Instant::now();
            if let Some(clock) = control.as_ref() {
                clock.controller().mark_pause(at);
            }
            let _ = self.stop_boundary.set(at);
            let _ = self.send(Command::Stop(at));
        }
        Ok(())
    }
    fn join(&mut self) -> Result<NativeRecordingReport> {
        self.worker
            .take()
            .ok_or_else(|| {
                ScreenRecorderError::InvalidConfig("recording worker is unavailable".into())
            })?
            .join()
            .map_err(|_| ScreenRecorderError::Encode("recording worker panicked".into()))?
    }
}
impl Drop for DirectSession {
    fn drop(&mut self) {
        self.cancellation.cancel();
        self.commands.take();
        if let Some(worker) = self.worker.take() {
            let _ = worker.join();
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use snow_media::follow_mouse::FollowMouseOptions;

    fn output_dimensions(config: &DirectRecordingConfig, native: PixelSize) -> Result<PixelSize> {
        super::output_dimensions(
            native,
            config.maximum_width,
            config.maximum_height,
            config.format,
        )
    }
    fn config() -> DirectRecordingConfig {
        DirectRecordingConfig {
            keyboard_filter: Default::default(),
            playback_source: false,
            reserve_playback_time: false,
            animation_source: false,
            webcam: None,
            audio_mode: Default::default(),
            audio_bitrate_kbps: 160,
            system_audio_gain_db: 0,
            microphone_gain_db: 0,
            loop_animated_images: true,
            follow_mouse: false,
            follow_mouse_optimize_full_screen: false,
            follow_mouse_options: FollowMouseOptions::default(),
            region: crate::RecordingRegion::new(-321, -99, 641, 359),
            capture_backend: crate::CaptureBackendKind::Auto,
            output_path: "test.mp4".into(),
            temporary_directory: None,
            format: ExportFormat::Mp4,
            capture_fps: 60,
            output_fps: 30,
            mouse_effects_fps: 60,
            maximum_width: None,
            maximum_height: None,
            codec: VideoCodec::H264,
            preset: snow_recording_model::VideoEncodingSpeed::VeryFast,
            quality: 80,
            prefer_hardware_encoder: true,
            enable_microphone: false,
            microphone_device_id: None,
            enable_system_audio: false,
            show_cursor: true,
            keyboard: None,
            mouse_trail_rgba: [0; 4],
            mouse_trail_duration_ms: 500,
            mouse_click_rgba: [0; 4],
            mouse_highlight_radius: snow_recording_model::render::DEFAULT_MOUSE_HIGHLIGHT_RADIUS,
            mouse_highlight_rgba: [0; 4],
            record_mouse_clicks: false,
            record_mouse_scrolling: false,
            show_keyboard: false,
            excluded_windows: vec![123].into(),
            excluded_processes: vec![456].into(),
        }
    }
    #[test]
    fn application_capture_uses_sdr_for_both_mp4_codecs() {
        for codec in [VideoCodec::H264, VideoCodec::H265] {
            let capture = capture_config(&DirectRecordingConfig { codec, ..config() }).unwrap();
            assert_eq!(capture.dynamic_range, DynamicRange::Sdr);
        }
    }
    #[test]
    fn logical_region_is_never_aligned_or_scaled() {
        let config = config();
        let capture = capture_config(&config).unwrap();
        let DesktopTarget::Region(region) = capture.target else {
            panic!("region")
        };
        assert_eq!(
            (region.x, region.y, region.width, region.height),
            (-321., -99., 641., 359.)
        );
        assert_eq!(region.space, DesktopSpace::Points);
        assert_eq!(capture.excluded_windows, [123]);
        assert_eq!(capture.excluded_processes, [456]);
        assert_eq!(capture.fps, 60);
    }
    #[test]
    fn follow_mouse_preserves_options_nominal_point_region_and_native_exclusions() {
        let mut config = config();
        config.follow_mouse = true;
        config.follow_mouse_options = FollowMouseOptions {
            smooth_movement: true,
            reduce_jitter: false,
        };
        let capture = capture_config(&config).unwrap();
        assert!(capture.follow_mouse);
        assert_eq!(capture.follow_mouse_options, config.follow_mouse_options);
        assert_eq!(capture.excluded_windows, [123]);
        assert_eq!(capture.excluded_processes, [456]);
        assert_eq!(
            capture.target,
            DesktopTarget::Region(DesktopRect {
                space: DesktopSpace::Points,
                x: -321.0,
                y: -99.0,
                width: 641.0,
                height: 359.0,
            })
        );
    }
    #[test]
    fn output_uses_native_resolution_then_quality_and_codec_alignment() {
        let mut config = config();
        assert_eq!(
            output_dimensions(&config, PixelSize::new(1282, 718).unwrap()).unwrap(),
            PixelSize::new(1282, 718).unwrap()
        );
        config.maximum_width = Some(640);
        config.maximum_height = Some(480);
        let size = output_dimensions(&config, PixelSize::new(1282, 718).unwrap()).unwrap();
        assert_eq!(size.width, 640);
        assert_eq!(size.height % 2, 0);
        assert_eq!((config.region.width, config.region.height), (641, 359));
        for format in [ExportFormat::Gif, ExportFormat::Apng, ExportFormat::Webp] {
            config.format = format;
            config.maximum_width = None;
            config.maximum_height = None;
            assert_eq!(
                output_dimensions(&config, PixelSize::new(641, 359).unwrap()).unwrap(),
                PixelSize::new(641, 359).unwrap()
            );
        }
    }
    #[test]
    fn create_and_drop_does_not_start_native_capture() {
        let session = DirectSession::create(config()).unwrap();
        assert!(matches!(session.state(), RecordingState::Created));
        assert!(session.pause().is_err());
        drop(session);
        let mut config = config();
        config.capture_fps = 241;
        assert!(DirectSession::create(config).is_err());
    }
}
