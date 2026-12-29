//! Native macOS recording orchestration. Drive `step` on one worker thread;
//! the host must keep its main run loop active. Native NV12 input avoids CPU
//! readback. FFmpeg owns muxing, audio encoding and finalization.
use crate::direct::{LiveAudioMixer, process_audio_event};
use crate::macos_effects::Effects;
pub use crate::macos_effects::NativeEffectsConfig;
use crate::{ScreenRecorderError, error::Result};
use snow_audio_recorder::{
    AudioControlHandle, AudioEvent, AudioSession, AudioStreamConfig, AudioStreamHandle,
};
use snow_core::recording_clock::RecordingClock;
use snow_macos::{
    MacError,
    compositor::{Layer, RecordingCompositor, RecordingRevisions, RgbaOverlay},
    desktop::{
        DesktopConfig, DesktopEvent, DesktopFrame, DesktopSession, InitialFrame, PreparedDesktop,
    },
};
use snow_media::{
    ColorDescription, DynamicRange, PixelFormat,
    geometry::{DesktopTransform, PixelRect, PixelSize, aspect_fit},
};
use snow_recording_effects::surface::{TILE_SIZE, Tile};
use snow_recording_export::{
    ExportExecutionMode, ExportFormat, StreamingEncoder, StreamingEncoderConfig,
    StreamingEncoderReport, VideoCodec,
};
use std::{
    path::PathBuf,
    sync::OnceLock,
    time::{Duration, Instant},
};

mod schedule;
mod video;
use schedule::{ScheduledFrame, VideoSchedule};
use video::VideoOutput;

#[derive(Clone)]
pub struct NativeRecordingConfig {
    pub playback_source: bool,
    pub animation_source: bool,
    pub output: PixelSize,
    pub output_path: PathBuf,
    pub fps: u32,
    pub format: ExportFormat,
    pub loop_animated_images: bool,
    pub video: snow_recording_model::VideoEncodeConfig,
    pub codec: VideoCodec,
    pub execution: ExportExecutionMode,
    pub audio: Option<AudioStreamConfig>,
    pub audio_mode: crate::RecordingAudioMode,
    pub audio_bitrate_kbps: u16,
    pub effects: NativeEffectsConfig,
    pub webcam: Option<snow_webcam::Config>,
}
#[derive(Clone, Debug)]
pub struct NativeRecordingReport {
    pub encoder: StreamingEncoderReport,
    pub geometry_changes: u64,
    pub interruptions: u64,
    pub cpu_readbacks: u64,
}
pub struct NativeRecordingSession {
    output: PixelSize,
    webcam_config: Option<snow_webcam::Config>,
    effects: Option<Effects>,
    webcam: snow_recording_effects::webcam::WebcamOverlay,
    _webcam_capture: crate::webcam::CaptureLease,
    capture: DesktopSession,
    compositor: Option<RecordingCompositor>,
    encoder: StreamingEncoder,
    audio: Option<AudioStreamHandle>,
    mixer: Option<LiveAudioMixer>,
    clock: RecordingClock,
    paused: bool,
    video_output: VideoOutput,
    interrupted: bool,
    video_schedule: VideoSchedule<DesktopFrame>,
    last_composition: Option<CompositionRevision>,
    accepted_transform: Option<DesktopTransform>,
    accepted_follow_sample: Option<snow_media::follow_mouse::FollowSample>,
    geometry_changes: u64,
    interruptions: u64,
    cpu_readbacks: u64,
    stop_boundary: Option<std::sync::Arc<OnceLock<Instant>>>,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct CompositionRevision {
    source: u64,
    effects: u64,
    webcam: Option<u64>,
}

pub(crate) fn native_error(error: MacError) -> ScreenRecorderError {
    match error {
        MacError::PermissionDenied => {
            ScreenRecorderError::PermissionDenied(crate::MediaPermission::Screen)
        }
        MacError::MicrophonePermissionDenied => {
            ScreenRecorderError::PermissionDenied(crate::MediaPermission::Microphone)
        }
        MacError::InputPermissionDenied => {
            ScreenRecorderError::PermissionDenied(crate::MediaPermission::InputMonitoring)
        }
        MacError::TargetUnavailable => {
            ScreenRecorderError::Capture(snow_capture::error::CaptureError::MonitorLost)
        }
        MacError::Canceled => {
            ScreenRecorderError::Capture(snow_capture::error::CaptureError::Canceled)
        }
        MacError::StartupTimeout => {
            ScreenRecorderError::Capture(snow_capture::error::CaptureError::FirstFrameTimeout)
        }
        MacError::Timeout => {
            ScreenRecorderError::Capture(snow_capture::error::CaptureError::Timeout)
        }
        MacError::UnsupportedOs => {
            ScreenRecorderError::UnsupportedFeature("macOS 15 or later is required".into())
        }
        MacError::InvalidConfig(message) => ScreenRecorderError::InvalidConfig(message),
        MacError::Unsupported(message) => ScreenRecorderError::UnsupportedFeature(message),
        other => ScreenRecorderError::Capture(snow_capture::error::CaptureError::platform(other)),
    }
}
impl NativeRecordingConfig {
    fn validate(&self, capture: &DesktopConfig) -> Result<()> {
        if let Some(webcam) = &self.webcam {
            webcam
                .style
                .validate()
                .map_err(ScreenRecorderError::InvalidConfig)?;
        }
        if capture.cancellation.is_canceled() {
            return Err(native_error(MacError::Canceled));
        }
        if self.fps == 0
            || self.fps > 240
            || (self.format.requires_even_dimensions()
                && !self.animation_source
                && (!self.output.width.is_multiple_of(2) || !self.output.height.is_multiple_of(2)))
        {
            return Err(ScreenRecorderError::InvalidConfig(
                "recording requires 1..240 fps and even output dimensions".into(),
            ));
        }
        if capture.dynamic_range == DynamicRange::Hdr {
            return Err(ScreenRecorderError::UnsupportedFeature(
                "HDR recording is unsupported".into(),
            ));
        }
        if self
            .audio
            .as_ref()
            .is_some_and(|audio| audio.microphone.enabled && audio.microphone.required)
            && !snow_macos::microphone::microphone_authorized()
        {
            return Err(ScreenRecorderError::PermissionDenied(
                crate::MediaPermission::Microphone,
            ));
        }
        Ok(())
    }
}

impl NativeRecordingSession {
    pub fn start(mut capture: DesktopConfig, config: NativeRecordingConfig) -> Result<Self> {
        config.validate(&capture)?;
        capture.opaque = true;
        let capture = PreparedDesktop::new(capture)
            .and_then(|prepared| prepared.open(config.output))
            .map_err(native_error)?;
        Self::start_prepared(config, capture, AudioControlHandle::new(), |_| {})
    }

    fn start_prepared(
        config: NativeRecordingConfig,
        mut capture: DesktopSession,
        audio_control: AudioControlHandle,
        publish: impl FnOnce(&mut Self),
    ) -> Result<Self> {
        // Draw the pointer above both the camera and the highlight tint.
        let cursor = overlay_cursor_mode(
            capture.config().cursor,
            config.effects.highlight_rgba[3] != 0 || config.webcam.is_some(),
        );
        if config.effects.show_keyboard {
            snow_macos::text::prepare_keyboard_layout();
        }
        capture.set_cursor(cursor).map_err(native_error)?;
        let encode_config = StreamingEncoderConfig {
            loop_animated_images: config.loop_animated_images,
            output_path: config.output_path,
            format: config.format,
            width: config.output.width,
            height: config.output.height,
            fps: config.fps,
            codec: config.codec,
            execution_mode: config.execution,
            video: config.video,
            encode_threads: 0,
            audio: config
                .audio
                .as_ref()
                .map(|audio| {
                    let mode = if config.format == ExportFormat::Mp4 {
                        config.audio_mode
                    } else {
                        crate::RecordingAudioMode::Mixed
                    };
                    mode.tracks(
                        audio.system.enabled,
                        audio.microphone.enabled,
                        config.audio_bitrate_kbps,
                    )
                })
                .unwrap_or_default(),
        };
        let (mut encoder, video_output) = VideoOutput::open(
            encode_config,
            config.playback_source,
            config.animation_source,
        )?;
        let mixer = config
            .audio
            .as_ref()
            .map(|a| LiveAudioMixer::new(a.system.enabled, a.microphone.enabled));
        let audio = config
            .audio
            .map(|mut audio| {
                audio.cancellation = capture.config().cancellation.clone();
                audio.system.output_format = snow_audio_recorder::AudioFormat::new(48_000, 2);
                audio.microphone.output_format = snow_audio_recorder::AudioFormat::new(48_000, 2);
                AudioSession::new()?.start_streaming_with_controls(audio, audio_control.clone())
            })
            .transpose()?;
        let mouse_effects_fps = crate::mouse_position::effective_fps(
            config.effects.mouse_effects_fps,
            capture.config().fps,
            config.fps,
        );
        let effects = Effects::new(config.effects, config.output, cursor, mouse_effects_fps)?;
        // Audio devices may already be producing packets. The mixer clips them to
        // the same active interval used by video, webcam and input effects.
        let InitialFrame {
            frame,
            configurations: geometry_changes,
            startup,
        } = capture.first_frame().map_err(native_error)?;
        let trace = startup.trace();
        encoder
            .on_first_video_packet(move |pts| trace.record(c"first_mux_pts_ms", pts.unwrap_or(-1)));
        let (video_schedule, first) = VideoSchedule::start(config.fps, frame);
        let clock = RecordingClock::new(Instant::now());
        if let Some(audio) = &audio {
            audio.follow_recording_clock(&clock);
        }
        if let Some(effects) = &effects {
            effects.reset_mouse_sampling(Some(clock.started_at()));
        }
        let webcam_capture =
            crate::webcam::CaptureLease::with_options(config.webcam.as_ref(), config.fps);
        let mut session = Self {
            webcam: Default::default(),
            _webcam_capture: webcam_capture,
            effects,
            video_schedule,
            last_composition: None,
            output: config.output,
            webcam_config: config.webcam,
            capture,
            compositor: None,
            encoder,
            audio,
            mixer,
            clock,
            paused: false,
            video_output,
            interrupted: false,
            accepted_transform: None,
            accepted_follow_sample: None,
            geometry_changes,
            interruptions: 0,
            cpu_readbacks: 0,
            stop_boundary: None,
        };
        // No other slot or viewport can be published until the encoder accepts zero.
        loop {
            startup.remaining().map_err(native_error)?;
            if session.submit(&first)? {
                break;
            }
            session.encoder.poll_native_packets()?;
            startup
                .wait_to_retry(Duration::from_millis(2))
                .map_err(native_error)?;
        }
        startup
            .commit(|| {
                session.encoder.retain_failed_output();
                publish(&mut session);
            })
            .map_err(native_error)?;
        trace.record(c"first_accepted_pts_ms", first.slot.at.as_millis() as i64);
        Ok(session)
    }
    pub(crate) fn preserve_failure(&mut self, error: ScreenRecorderError) -> ScreenRecorderError {
        self.effects.take();
        if self.capture.config().cancellation.is_canceled() {
            return ScreenRecorderError::ExportCanceled;
        }
        crate::capture_failure::preserve(&mut self.encoder, &self.clock, Instant::now(), error)
    }
    fn clear_video(&mut self) {
        self.video_schedule.clear();
        self.last_composition = None;
        if let Some(compositor) = &mut self.compositor {
            compositor.clear();
        }
    }

    pub fn pause(&mut self) {
        self.pause_at(Instant::now());
    }
    pub(super) fn pause_at(&mut self, at: Instant) {
        self.clock.controller().mark_pause(at);
        self.pause_capture_at(at);
    }
    pub(super) fn pause_capture_at(&mut self, at: Instant) {
        if !self.paused {
            self.paused = true;
            if let Some(webcam) = &self.webcam_config {
                webcam.source.set_recording_active(false);
            }
            if let Some(mixer) = &mut self.mixer {
                mixer.reset_alignment(None);
            }
            if let Some(effects) = &mut self.effects {
                effects.reset_mouse_sampling(None);
                effects.reset(self.clock.active_elapsed_ms(at));
            }
            self.capture.release_capture_access();
            self.clear_video();
        }
    }
    pub fn resume(&mut self) {
        self.resume_at(Instant::now());
    }
    pub(super) fn resume_at(&mut self, at: Instant) {
        self.clock.controller().mark_resume(at);
        self.resume_capture(at);
    }
    pub(super) fn resume_capture(&mut self, at: Instant) {
        if self.paused {
            self.paused = false;
            if let Some(webcam) = &self.webcam_config {
                webcam.source.set_recording_active(true);
            }
            if let Some(effects) = &self.effects {
                effects.reset_mouse_sampling(Some(at));
            }
        }
    }
    fn accept_audio_event(&mut self, event: AudioEvent) -> Result<()> {
        if let AudioEvent::Error(error) = event {
            return Err(ScreenRecorderError::Audio(error));
        }
        process_audio_event(event, &self.clock, self.mixer.as_mut());
        Ok(())
    }

    fn drain_audio(&mut self, flush: bool) -> Result<()> {
        while let Some(event) = self.audio.as_ref().and_then(|audio| audio.try_recv().ok()) {
            self.accept_audio_event(event)?;
        }
        if let Some(mixer) = &mut self.mixer {
            mixer.emit_ready(
                self.clock.active_elapsed_duration(Instant::now()),
                flush,
                &mut self.encoder,
            )?;
        }
        Ok(())
    }
    /// Returns true when an accepted frame supplies a new viewport for the host.
    pub fn step(&mut self, timeout: Duration) -> Result<bool> {
        if self.capture.config().cancellation.is_canceled() {
            return Err(native_error(MacError::Canceled));
        }
        self.drain_audio(false)?;
        self.encoder.poll_native_packets()?;
        if self.paused {
            self.capture.poll_exclusions().map_err(native_error)?;
            return Ok(false);
        }
        let wait = self
            .video_schedule
            .capture_wait(&self.clock, Instant::now(), timeout);
        let observation = match self.capture.next_event(wait.frame_timeout) {
            Ok(DesktopEvent::Configuration { .. }) => {
                self.clear_video();
                if let Some(effects) = &mut self.effects {
                    let at = Instant::now();
                    effects.reset_mouse_sampling(Some(at));
                    effects.reset(self.clock.active_elapsed_ms(at));
                }
                self.geometry_changes += 1;
                return Ok(false);
            }
            Ok(DesktopEvent::Frame(frame)) => self.video_schedule.observation(
                &self.clock,
                frame.acquired_at,
                frame.duplicate,
                frame,
            ),
            Err(MacError::Timeout) => None,
            Err(MacError::Inactive) => {
                self.clear_video();
                if !std::mem::replace(&mut self.interrupted, true) {
                    self.interruptions += 1;
                }
                if !wait.wait_to_retry(&self.capture.config().cancellation) {
                    return Err(native_error(MacError::Canceled));
                }
                return Ok(false);
            }
            Err(error) => return Err(native_error(error)),
        };
        let now = Instant::now();
        if !self.clock.is_active_at(now)
            || self
                .stop_boundary
                .as_ref()
                .is_some_and(|boundary| boundary.get().copied().is_some_and(|stop| now >= stop))
        {
            return Ok(false);
        }
        match self
            .video_schedule
            .poll(self.clock.active_elapsed_duration(now), observation)
        {
            Some(frame) => self.submit(&frame),
            None => Ok(false),
        }
    }
    fn submit(&mut self, scheduled: &ScheduledFrame<DesktopFrame>) -> Result<bool> {
        let frame = &scheduled.frame;
        let revision = scheduled.revision;
        let slot = scheduled.slot;
        self.interrupted = false;
        let pts = slot.pts;
        let size = frame.image.size();
        let destination = aspect_fit(size, self.output)
            .map_err(|e| ScreenRecorderError::InvalidConfig(e.to_string()))?;
        if let Some(effects) = &mut self.effects
            && effects.draw(&self.clock, frame.transform, destination, slot.at)?
        {
            self.interruptions += 1;
        }
        if let Some(webcam) = &self.webcam_config {
            let sample = webcam.source.recording_snapshot(&self.clock, slot.at);
            self.webcam.prepare(
                sample.frame.as_deref(),
                webcam.style,
                (self.output.width, self.output.height),
            );
        }
        let webcam =
            self.webcam
                .image()
                .map(|image| snow_macos::compositor::RevisionedRgbaOverlay {
                    revision: image.generation,
                    overlay: RgbaOverlay {
                        x: image.rect.0,
                        y: image.rect.1,
                        width: image.rect.2,
                        height: image.rect.2,
                        stride: image.rect.2 as usize * 4,
                        bytes: image.pixels,
                    },
                });
        let composition = CompositionRevision {
            source: revision,
            effects: self.effects.as_ref().map_or(0, Effects::revision),
            webcam: webcam.as_ref().map(|camera| camera.revision),
        };
        if self.last_composition == Some(composition) {
            self.encoder.observe_unchanged_video_frame_at_pts(pts)?;
            return Ok(false);
        }
        let (overlays, highlight) =
            self.effects
                .as_ref()
                .map_or_else(Default::default, |effects| {
                    (
                        effect_overlays(effects.tiles()),
                        effect_overlays(effects.highlight_tiles()),
                    )
                });
        let output_format = PixelFormat::Bgra8;
        let image = if can_skip_composition(
            (size, frame.image.format(), frame.image.color()),
            self.output,
            output_format,
            destination,
            overlays.is_empty() && highlight.is_empty() && webcam.is_none(),
        ) {
            if let Some(compositor) = &mut self.compositor {
                compositor.clear();
            }
            frame.image.clone()
        } else {
            if self.compositor.is_none() {
                self.compositor = Some(
                    RecordingCompositor::new(self.output, output_format, 4)
                        .map_err(native_error)?,
                );
            }
            let layers = [Layer {
                image: &frame.image,
                source: PixelRect::from_size((size.width, size.height)),
                destination,
            }];
            match self.compositor.as_mut().unwrap().compose(
                &layers,
                webcam.as_ref(),
                &overlays,
                &highlight,
                RecordingRevisions {
                    desktop: revision,
                    effects: composition.effects,
                },
            ) {
                Ok(image) => image,
                Err(MacError::Timeout) => return Ok(false),
                Err(error) => return Err(native_error(error)),
            }
        };
        if self.capture.config().cancellation.is_canceled() {
            return Err(native_error(MacError::Canceled));
        }
        if !self
            .video_output
            .try_submit(&mut self.encoder, pts, image)?
        {
            // Leave the revision pending. The next slot can retry or supersede it.
            return Ok(false);
        }
        if self.video_output.is_cpu() {
            self.cpu_readbacks += 1;
        }
        self.last_composition = Some(composition);
        self.accepted_transform = Some(frame.transform);
        self.accepted_follow_sample = frame.follow_sample;
        Ok(true)
    }
    fn prepare_finish(&mut self, stop: Instant) -> Result<u64> {
        self.effects.take();
        if self.capture.config().cancellation.is_canceled() {
            return Err(native_error(MacError::Canceled));
        }
        self.clock.controller().mark_pause(stop);
        self.capture.release_capture_access();
        self.clear_video();
        let mut audio_error = None;
        if let Some(audio) = self.audio.take() {
            for event in audio.stop_and_drain_at(stop) {
                if let AudioEvent::Error(error) = event {
                    audio_error.get_or_insert(error);
                } else {
                    self.accept_audio_event(event)?;
                }
            }
        }
        if self.capture.config().cancellation.is_canceled() {
            return Err(native_error(MacError::Canceled));
        }
        self.drain_audio(true)?;
        if let Some(error) = audio_error {
            return Err(ScreenRecorderError::Audio(error));
        }
        let duration_ms = u64::try_from(
            self.clock
                .active_elapsed_duration(stop)
                .as_nanos()
                .div_ceil(1_000_000)
                .max(1),
        )
        .map_err(|_| ScreenRecorderError::InvalidConfig("recording endpoint overflow".into()))?;
        Ok(duration_ms)
    }
    pub fn finish(self) -> Result<NativeRecordingReport> {
        self.finish_at(Instant::now())
    }
    pub(super) fn finish_at(mut self, stop: Instant) -> Result<NativeRecordingReport> {
        self._webcam_capture.stop();
        let end = self
            .prepare_finish(stop)
            .map_err(|error| self.preserve_failure(error))?;
        let encoder = self
            .encoder
            .finish_at_duration_ms_cancelable(end, &self.capture.config().cancellation)?;
        Ok(NativeRecordingReport {
            encoder,
            geometry_changes: self.geometry_changes,
            interruptions: self.interruptions,
            cpu_readbacks: self.cpu_readbacks,
        })
    }
    pub(super) fn source_clock(&self) -> RecordingClock {
        self.clock.clone()
    }
    pub(super) fn set_stop_boundary(&mut self, boundary: std::sync::Arc<OnceLock<Instant>>) {
        self.stop_boundary = Some(boundary);
    }
    pub(super) fn freeze_source(&mut self, at: Instant) {
        self.clock.controller().mark_pause(at);
        self.capture.release_capture_access();
        self.clear_video();
    }
}

fn effect_overlays(tiles: &[Tile]) -> smallvec::SmallVec<[RgbaOverlay<'_>; 8]> {
    tiles
        .iter()
        .map(|tile| RgbaOverlay {
            x: tile.x,
            y: tile.y,
            width: TILE_SIZE,
            height: TILE_SIZE,
            stride: TILE_SIZE as usize * 4,
            bytes: tile.pixels.as_slice(),
        })
        .collect()
}

fn can_skip_composition(
    (size, format, color): (PixelSize, PixelFormat, ColorDescription),
    output: PixelSize,
    output_format: PixelFormat,
    destination: PixelRect,
    no_overlays: bool,
) -> bool {
    // Let Core Image convert an unexpected source color space before either
    // the Metal writer or the software encoder sees the image.
    no_overlays
        && size == output
        && output_format == PixelFormat::Bgra8
        && format == PixelFormat::Bgra8
        && color == ColorDescription::SRGB
        && destination == PixelRect::from_size((output.width, output.height))
}

mod direct;
pub use direct::{DirectSession, recording_dimensions};

fn overlay_cursor_mode(cursor: snow_media::CursorMode, overlay: bool) -> snow_media::CursorMode {
    if overlay && cursor == snow_media::CursorMode::Embedded {
        snow_media::CursorMode::Separate
    } else {
        cursor
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use snow_core::cancellation::CancellationToken;
    #[test]
    fn camera_and_highlight_preserve_hidden_cursors_and_draw_visible_cursors_above_them() {
        use snow_media::CursorMode::{Embedded, Hidden, Separate};
        assert_eq!(overlay_cursor_mode(Embedded, true), Separate);
        assert_eq!(overlay_cursor_mode(Embedded, false), Embedded);
        for cursor in [Hidden, Separate] {
            assert_eq!(overlay_cursor_mode(cursor, true), cursor);
            assert_eq!(overlay_cursor_mode(cursor, false), cursor);
        }
    }

    #[test]
    fn delayed_first_picture_and_audio_start_together_in_the_unedited_export() {
        use ffmpeg_next::{Rescale, format, media::Type};
        use snow_audio_recorder::{AudioFormat, AudioPacket, AudioSourceKind};
        use snow_core::timestamp::{StreamTimestamp, TickFormat};
        use snow_recording_export::clip::{ClipExportOptions, ClipSource};

        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("capture.mp4");
        let mut config = StreamingEncoderConfig::mp4(path.clone(), 16, 16, 30);
        config.audio = crate::RecordingAudioMode::Mixed.tracks(true, false, 160);
        let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
        let (tx, rx) = std::sync::mpsc::channel();
        encoder.on_first_video_packet(move |pts| tx.send(pts).unwrap());

        // The device is active during the simulated 4.7 second capture startup.
        // Only PCM after the first usable picture belongs to the resulting movie.
        let requested = Instant::now() - Duration::from_secs(6);
        let first_picture = requested + Duration::from_millis(4700);
        let clock = RecordingClock::new(first_picture);
        let (_, first) = VideoSchedule::start(config.fps, [128; 16 * 16 * 4]);
        encoder
            .push_rgba_frame_at_pts(first.slot.pts, &first.frame)
            .unwrap();
        let mut mixer = LiveAudioMixer::new(true, false);
        for end in [
            requested + Duration::from_millis(100),
            first_picture + Duration::from_millis(100),
        ] {
            let packet = AudioPacket {
                source: AudioSourceKind::System,
                format: AudioFormat::new(48_000, 2),
                frames: 4800,
                data: vec![1500; 9600],
                metadata: snow_audio_recorder::AudioPacketMetadata {
                    stream_timestamp: Some(StreamTimestamp {
                        instant: end,
                        raw_os_ticks: None,
                        tick_format: TickFormat::Hns100,
                    }),
                    ..Default::default()
                },
            };
            process_audio_event(AudioEvent::Packet(packet), &clock, Some(&mut mixer));
        }
        mixer
            .emit_ready(Duration::from_millis(100), true, &mut encoder)
            .unwrap();
        let report = encoder.finish_at_duration_ms(100).unwrap();
        assert_eq!(report.encoded_audio_frames, 4800);
        assert_eq!(rx.try_recv().unwrap(), Some(0));

        let clip = ClipSource::open(&path, config).unwrap();
        let full = clip.range(0, clip.frame_count()).unwrap();
        assert!(ClipExportOptions::default().can_reuse_source(&clip, full));
        let exported = directory.path().join("export.mp4");
        clip.export(full, &exported, &CancellationToken::default(), |_| {})
            .unwrap();
        let input = format::input(&exported).unwrap();
        for kind in [Type::Video, Type::Audio] {
            let track = input.streams().best(kind).unwrap();
            assert_eq!(track.start_time(), 0);
            assert_eq!(track.duration().rescale(track.time_base(), (1, 1000)), 100);
        }
    }

    #[test]
    fn direct_outputs_do_not_create_or_touch_sidecars() {
        for format in [
            ExportFormat::Gif,
            ExportFormat::Apng,
            ExportFormat::Webp,
            ExportFormat::Mp4,
        ] {
            for sidecar_kind in ["absent", "file", "directory", "symlink"] {
                let directory = tempfile::tempdir().unwrap();
                let output_path = directory
                    .path()
                    .join(format!("SnowShot.{}", format.file_extension()));
                let sidecar =
                    output_path.with_extension(format!("{}.snowmedia", format.file_extension()));
                let sentinel = b"caller-owned metadata";
                let symlink_target = directory.path().join("caller-metadata");
                match sidecar_kind {
                    "file" => std::fs::write(&sidecar, sentinel).unwrap(),
                    "directory" => std::fs::create_dir(&sidecar).unwrap(),
                    "symlink" => {
                        std::fs::write(&symlink_target, sentinel).unwrap();
                        std::os::unix::fs::symlink(&symlink_target, &sidecar).unwrap();
                    }
                    _ => {}
                }
                let mut encoder = StreamingEncoder::builder(StreamingEncoderConfig {
                    output_path: output_path.clone(),
                    format,
                    width: 16,
                    height: 16,
                    fps: 10,
                    codec: VideoCodec::H264,
                    execution_mode: ExportExecutionMode::SoftwareOnly,
                    video: Default::default(),
                    encode_threads: 1,
                    audio: Vec::new(),
                    loop_animated_images: false,
                })
                .software_only()
                .create()
                .unwrap();
                encoder
                    .push_rgba_frame_at_pts(0, &[255; 16 * 16 * 4])
                    .unwrap();
                encoder
                    .push_rgba_frame_at_pts(1, &[128; 16 * 16 * 4])
                    .unwrap();
                let report = encoder
                    .finish_at_duration_ms_cancelable(200, &CancellationToken::default())
                    .unwrap();
                assert!(report.encoded_frames > 0);
                assert!(std::fs::metadata(&output_path).unwrap().len() > 0);
                match sidecar_kind {
                    "file" | "symlink" => {
                        assert_eq!(std::fs::read(&sidecar).unwrap(), sentinel);
                        if sidecar_kind == "symlink" {
                            assert_eq!(std::fs::read_link(&sidecar).unwrap(), symlink_target);
                        }
                    }
                    "directory" => {
                        assert!(sidecar.is_dir());
                        assert_eq!(std::fs::read_dir(&sidecar).unwrap().count(), 0);
                    }
                    _ => assert!(!sidecar.exists(), "{format:?}"),
                }
                let expected_count = match sidecar_kind {
                    "absent" => 1,
                    "symlink" => 3,
                    _ => 2,
                };
                assert_eq!(
                    std::fs::read_dir(directory.path()).unwrap().count(),
                    expected_count,
                    "{format:?}: {sidecar_kind}"
                );
            }
        }
    }

    #[test]
    fn fullscreen_sdr_without_overlays_skips_a_second_composite() {
        let size = PixelSize::new(1920, 1080).unwrap();
        let full = PixelRect::from_size((size.width, size.height));
        let sdr = (size, PixelFormat::Bgra8, ColorDescription::SRGB);
        assert!(can_skip_composition(
            sdr,
            size,
            PixelFormat::Bgra8,
            full,
            true
        ));
        let p3 = ColorDescription {
            primaries: snow_media::ColorPrimaries::DisplayP3,
            ..ColorDescription::SRGB
        };
        assert!(!can_skip_composition(
            (size, PixelFormat::Bgra8, p3),
            size,
            PixelFormat::Bgra8,
            full,
            true
        ));
        assert!(!can_skip_composition(
            (size, PixelFormat::Rgba16Float, ColorDescription::SRGB),
            size,
            PixelFormat::P010,
            full,
            true
        ));
        assert!(!can_skip_composition(
            sdr,
            size,
            PixelFormat::Bgra8,
            full,
            false
        ));
        assert!(!can_skip_composition(
            sdr,
            PixelSize::new(1280, 720).unwrap(),
            PixelFormat::Bgra8,
            PixelRect::from_size((1280, 720)),
            true
        ));
    }
}
