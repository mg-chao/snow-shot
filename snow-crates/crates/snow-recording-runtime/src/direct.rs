use snow_core::cancellation::CancellationToken;
use snow_memory::RasterBuffer;
use std::collections::{BTreeMap, VecDeque};
use std::ops::Range;
use std::path::PathBuf;
use std::sync::atomic::AtomicU64;
use std::sync::atomic::{AtomicBool, AtomicU8, Ordering};
use std::sync::{Arc, Mutex, OnceLock};
use std::thread::JoinHandle;
use std::time::{Duration, Instant};

use crate::recording_canvas::{ContentSurface, fitted_rect, place_rgba};
use crossbeam_channel::{Receiver, Sender};
use snow_audio_recorder::timeline::{
    ActivePcmSpan, PcmTimeline, admit_active_pcm, duration_to_frames_round,
};
use snow_audio_recorder::{
    AudioControlHandle, AudioEvent, AudioFormat, AudioPacket, AudioSession, AudioSourceKind,
    AudioSourceStatus, AudioStreamConfig, AudioStreamHandle,
};
use snow_capture::{
    CaptureEvent, CaptureOptions, CaptureStream, CaptureStreamConfig, CaptureWorkload,
    CapturedFrame,
};
use snow_core::recording_clock::RecordingClock;
use snow_cursor::{AttachedCursorSample, CursorCompositionMode, CursorShape, CursorShapeState};
use snow_media::follow_mouse::FollowViewport;
use snow_media::geometry::PixelRect;
use snow_recording_effects::surface::{RgbaSurface, Surface};
#[cfg(test)]
use snow_recording_export::ExportExecutionMode;
use snow_recording_export::resize::RecordingResizePlan;
use snow_recording_export::{
    ExportFormat, StreamingAudioConfig, StreamingEncoder, StreamingEncoderBuilder,
    StreamingEncoderConfig, StreamingEncoderReport, VideoCodec,
};
use snow_recording_model::input::{DesktopPointerSample, PointerViewport};
use snow_recording_model::{VideoEncodeConfig, VideoEncodingSpeed};

use crate::RecordingState;
#[cfg(any(feature = "bench-stage-timing", feature = "bench-compositor-timing"))]
use crate::bench_timing::StageHistogram;
#[cfg(feature = "bench-pipeline-timing")]
use crate::bench_timing::{CapturePipelineStats, PipelineTimings};
use crate::config::{CaptureBackendKind, RecordingRegion};
use crate::error::{Result, ScreenRecorderError};
#[cfg(feature = "bench-synthetic-input")]
use crate::keyboard_hook::KeyObservation;
use crate::keyboard_hook::KeyboardInput;
#[cfg(test)]
use crate::keyboard_overlay::KeyEvent;
use crate::keyboard_overlay::{KeyboardOverlay, KeyboardOverlayConfig};
use crate::mouse_hook::MouseClickObservation;
use crate::mouse_hook::MouseHookObserver;
#[cfg(feature = "bench-synthetic-input")]
use crate::mouse_hook::ObservedMouseButton;
use crate::mouse_position::MousePositionStream;
use snow_recording_effects::InputEffectsState;
use snow_recording_effects::keyboard_filter::{KeyboardFilter, KeyboardFilterConfig};

use snow_recording_effects::mouse_effects::{
    CLICK_ANIMATION_MS, CLICK_QUEUE_DEPTH, RenderClick, scale_point, scaled_cursor_axis,
};
#[path = "direct_encoder.rs"]
mod encoding;
use encoding::RecordingEncoder;
#[path = "direct_damage.rs"]
mod damage;
#[cfg(any(test, feature = "bench-synthetic-input"))]
use damage::Damage;
use damage::{History, Rows, TrackedSurface};
#[path = "direct_buffer.rs"]
mod buffer;
use buffer::VideoBuffer;
#[path = "direct_capture.rs"]
pub(crate) mod capture;
#[cfg(windows)]
#[path = "direct_gpu.rs"]
pub(crate) mod gpu;
#[cfg(any(windows, test))]
#[path = "direct_timer.rs"]
mod timer;
use capture::{DirectCapture, DirectCaptureEvent, DirectFrame};

#[path = "direct_audio_only.rs"]
pub(crate) mod audio_only;

const AUDIO_SAMPLE_RATE: u32 = 48_000;
const AUDIO_CHANNELS: u16 = 2;
const AUDIO_SLOT_MS: u64 = 10;
const AUDIO_SLOT_FRAMES: u64 = AUDIO_SAMPLE_RATE as u64 * AUDIO_SLOT_MS / 1_000;
static SILENT_AUDIO_SLOT: [i16; AUDIO_SLOT_FRAMES as usize * AUDIO_CHANNELS as usize] =
    [0; AUDIO_SLOT_FRAMES as usize * AUDIO_CHANNELS as usize];
const AUDIO_FUTURE_TOLERANCE_MS: u64 = 100;
// Absorb ordinary UI transitions during encoder stalls without an unbounded
// backlog. Stop and teardown are admitted independently of this queue.
const CONTROL_QUEUE_DEPTH: usize = 64;
/// Synthetic cursor queue depth; the worker drains once per output slot, so
/// this only needs to absorb brief worker stalls (`bench-synthetic-input`).
#[cfg(feature = "bench-synthetic-input")]
const BENCH_CURSOR_QUEUE_DEPTH: usize = 64;

/// How enabled capture sources are stored in a direct recording.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum RecordingAudioMode {
    #[default]
    Mixed,
    Separate,
}

impl RecordingAudioMode {
    pub(crate) fn tracks(
        self,
        system: bool,
        microphone: bool,
        bitrate_kbps: u16,
    ) -> Vec<StreamingAudioConfig> {
        if !system && !microphone {
            return Vec::new();
        }
        let audio = StreamingAudioConfig {
            sample_rate_hz: AUDIO_SAMPLE_RATE,
            channels: AUDIO_CHANNELS,
            bitrate_kbps,
            ..Default::default()
        };
        if self == Self::Mixed {
            return vec![audio];
        }
        let mut tracks = Vec::new();
        if system {
            tracks.push(StreamingAudioConfig {
                track_id: "system".into(),
                title: "Speaker audio".into(),
                ..audio.clone()
            });
        }
        if microphone {
            tracks.push(StreamingAudioConfig {
                track_id: "microphone".into(),
                title: "Microphone".into(),
                default: !system,
                ..audio
            });
        }
        tracks
    }
}

#[derive(Clone, Debug)]
pub struct DirectRecordingConfig {
    pub webcam: Option<snow_webcam::Config>,
    /// Whether animated image outputs repeat indefinitely.
    pub loop_animated_images: bool,
    pub region: RecordingRegion,
    /// Follow the desktop pointer within its monitor, preserving the encoded size.
    pub follow_mouse: bool,
    /// Follow whole monitors when the original region exactly matches one display.
    pub follow_mouse_optimize_full_screen: bool,
    pub follow_mouse_options: snow_media::follow_mouse::FollowMouseOptions,
    /// Preferred recording backend on Windows; other backends remain available as fallbacks.
    pub capture_backend: CaptureBackendKind,
    pub output_path: PathBuf,
    pub temporary_directory: Option<PathBuf>,
    pub format: ExportFormat,
    pub capture_fps: u32,
    pub output_fps: u32,
    /// Requested mouse sampling rate, capped at 120 before applying the video rate floor.
    /// Zero uses the default rate.
    pub mouse_effects_fps: u32,
    pub maximum_width: Option<u32>,
    pub maximum_height: Option<u32>,
    pub codec: VideoCodec,
    pub preset: VideoEncodingSpeed,
    pub quality: u8,
    pub prefer_hardware_encoder: bool,
    pub enable_microphone: bool,
    /// Machine-local input preference, resolved only when opening the microphone.
    pub microphone_device_id: Option<String>,
    pub enable_system_audio: bool,
    pub audio_mode: RecordingAudioMode,
    pub audio_bitrate_kbps: u16,
    pub system_audio_gain_db: i32,
    pub microphone_gain_db: i32,
    pub show_cursor: bool,
    pub keyboard: Option<KeyboardOverlayConfig>,
    /// Publish a new MP4 whose identity is required for playback export.
    pub playback_source: bool,
    pub reserve_playback_time: bool,
    /// The intermediate MP4 may be exported as an animation, including odd canvases.
    pub animation_source: bool,
    pub keyboard_filter: KeyboardFilterConfig,
    pub mouse_trail_rgba: [u8; 4],
    pub mouse_trail_duration_ms: u64,
    pub mouse_click_rgba: [u8; 4],
    pub mouse_highlight_radius: u32,
    pub mouse_highlight_rgba: [u8; 4],
    pub record_mouse_clicks: bool,
    pub record_mouse_scrolling: bool,
    pub show_keyboard: bool,
    pub excluded_windows: Arc<[u32]>,
    pub excluded_processes: Arc<[i32]>,
}

impl DirectRecordingConfig {
    pub const DEFAULT_MOUSE_EFFECTS_FPS: u32 = 60;

    pub fn audio_only(output_path: PathBuf) -> Self {
        Self {
            follow_mouse: false,
            follow_mouse_optimize_full_screen: false,
            follow_mouse_options: Default::default(),
            keyboard_filter: Default::default(),
            webcam: None,
            audio_mode: Default::default(),
            audio_bitrate_kbps: 160,
            system_audio_gain_db: 0,
            microphone_gain_db: 0,
            excluded_windows: Default::default(),
            excluded_processes: Default::default(),
            loop_animated_images: false,
            region: RecordingRegion::new(0, 0, 0, 0),
            capture_backend: CaptureBackendKind::Auto,
            output_path,
            temporary_directory: None,
            format: ExportFormat::M4a,
            capture_fps: 0,
            output_fps: 0,
            mouse_effects_fps: Self::DEFAULT_MOUSE_EFFECTS_FPS,
            maximum_width: None,
            maximum_height: None,
            codec: VideoCodec::H264,
            preset: VideoEncodingSpeed::VeryFast,
            quality: 80,
            prefer_hardware_encoder: false,
            enable_microphone: false,
            microphone_device_id: None,
            enable_system_audio: false,
            show_cursor: false,
            keyboard: None,
            playback_source: false,
            reserve_playback_time: false,
            animation_source: false,
            mouse_trail_rgba: [0, 0, 0, 0],
            mouse_trail_duration_ms: snow_recording_model::render::DEFAULT_MOUSE_TRAIL_DURATION_MS,
            mouse_click_rgba: [0, 0, 0, 0],
            mouse_highlight_radius: snow_recording_model::render::DEFAULT_MOUSE_HIGHLIGHT_RADIUS,
            mouse_highlight_rgba: [0; 4],
            record_mouse_clicks: false,
            record_mouse_scrolling: false,
            show_keyboard: false,
        }
    }

    pub(crate) fn audio_stream_config(
        &self,
        cancellation: &CancellationToken,
    ) -> AudioStreamConfig {
        AudioStreamConfig::for_sources(
            self.enable_system_audio,
            self.enable_microphone,
            self.microphone_device_id.as_deref(),
            cancellation.clone(),
        )
    }

    pub(crate) fn effects_config(&self) -> snow_recording_model::EffectsConfig {
        snow_recording_model::EffectsConfig {
            show_cursor: self.show_cursor,
            keyboard: self.keyboard.clone(),
            show_keyboard: self.show_keyboard,
            record_mouse_clicks: self.record_mouse_clicks,
            record_mouse_scrolling: self.record_mouse_scrolling,
            mouse_trail_rgba: self.mouse_trail_rgba,
            mouse_trail_duration_ms: self.mouse_trail_duration_ms,
            mouse_click_rgba: self.mouse_click_rgba,
            mouse_highlight_radius: self.mouse_highlight_radius,
            mouse_highlight_rgba: self.mouse_highlight_rgba,
        }
    }
    #[cfg(any(test, feature = "bench-synthetic-input"))]
    fn needs_cursor_observations(&self) -> bool {
        self.show_cursor || self.mouse_trail_rgba[3] != 0
    }

    pub(crate) fn needs_mouse_positions(&self) -> bool {
        self.mouse_trail_rgba[3] != 0 || (self.show_cursor && self.mouse_highlight_rgba[3] != 0)
    }

    pub(crate) fn effective_mouse_effects_fps(&self) -> u32 {
        crate::mouse_position::effective_fps(
            self.mouse_effects_fps,
            self.capture_fps,
            self.output_fps,
        )
    }

    pub fn validate(&self) -> std::result::Result<(), String> {
        if !(-24..=24).contains(&self.system_audio_gain_db)
            || !(-24..=24).contains(&self.microphone_gain_db)
        {
            return Err("audio gain must be between -24 and 24 dB".into());
        }
        if !matches!(self.audio_bitrate_kbps, 128 | 160 | 192) {
            return Err("unsupported recording audio bitrate".into());
        }
        if self.format == ExportFormat::M4a && !self.enable_system_audio && !self.enable_microphone
        {
            return Err("M4A requires an enabled audio source".into());
        }
        if self.output_path.as_os_str().is_empty() {
            return Err("direct recording output path must not be empty".to_string());
        }
        let extension = self
            .output_path
            .extension()
            .and_then(|value| value.to_str())
            .unwrap_or_default();
        if !extension.eq_ignore_ascii_case(self.format.file_extension()) {
            return Err(format!(
                "direct recording output extension must be .{}",
                self.format.file_extension()
            ));
        }
        if (self.playback_source || self.animation_source) && self.format != ExportFormat::Mp4 {
            return Err("a recording intermediate must be an MP4".into());
        }
        if self.format == ExportFormat::M4a {
            return Ok(());
        }
        if let Some(webcam) = &self.webcam {
            webcam.style.validate()?;
        }
        if !snow_recording_model::render::MOUSE_HIGHLIGHT_RADIUS_RANGE
            .contains(&self.mouse_highlight_radius)
        {
            return Err("mouse highlight radius must be between 8 and 128 pixels".into());
        }
        if self.quality > 100 {
            return Err("direct recording quality must be in 0..=100".into());
        }
        if self.excluded_windows.len() > snow_capture::exclusions::MAX_EXCLUSIONS
            || self.excluded_processes.len() > snow_capture::exclusions::MAX_EXCLUSIONS
        {
            return Err("capture exclusions exceed 4096 entries".into());
        }
        if !snow_recording_model::render::MOUSE_TRAIL_DURATION_MS
            .contains(&self.mouse_trail_duration_ms)
        {
            return Err("trail duration must be between 100 and 2000 ms".into());
        }
        if self.region.width == 0 || self.region.height == 0 {
            return Err("direct recording region must have non-zero dimensions".to_string());
        }
        if self.capture_fps == 0 || self.output_fps == 0 {
            return Err("direct recording frame rates must be greater than zero".to_string());
        }
        if self.maximum_width.is_some() != self.maximum_height.is_some() {
            return Err(
                "direct recording maximum dimensions must both be set or both be unset".to_string(),
            );
        }
        if self.maximum_width == Some(0) || self.maximum_height == Some(0) {
            return Err("direct recording maximum dimensions must be non-zero".to_string());
        }
        Ok(())
    }

    pub(crate) fn output_dimensions(&self) -> (u32, u32) {
        self.output_dimensions_for(self.region.width, self.region.height)
    }

    pub(crate) fn output_dimensions_for(&self, width: u32, height: u32) -> (u32, u32) {
        if self.format == ExportFormat::M4a {
            return (0, 0);
        }
        snow_recording_export::streaming::output_dimensions(
            width,
            height,
            self.maximum_width,
            self.maximum_height,
            self.format.requires_even_dimensions() && !self.animation_source,
        )
    }

    pub(crate) fn video_encoding(&self) -> VideoEncodeConfig {
        VideoEncodeConfig {
            quality: self.quality,
            speed: self.preset,
        }
    }

    pub(crate) fn streaming_config(&self) -> StreamingEncoderConfig {
        if self.format == ExportFormat::M4a {
            return StreamingEncoderConfig::audio_only(
                self.output_path.clone(),
                self.audio_mode.tracks(
                    self.enable_system_audio,
                    self.enable_microphone,
                    self.audio_bitrate_kbps,
                ),
            );
        }
        let supports_audio = self.format == ExportFormat::Mp4;
        let (width, height) = self.output_dimensions();
        StreamingEncoderConfig {
            audio: self.audio_mode.tracks(
                supports_audio && self.enable_system_audio,
                supports_audio && self.enable_microphone,
                self.audio_bitrate_kbps,
            ),
            loop_animated_images: self.loop_animated_images,
            output_path: self.output_path.clone(),
            format: self.format,
            width,
            height,
            fps: self.output_fps,
            codec: self.codec,
            execution_mode: self.format.encoder_mode(self.prefer_hardware_encoder),
            video: self.video_encoding(),
            encode_threads: self.automatic_encode_threads(),
        }
    }

    fn software_policy_domain(&self) -> bool {
        let (width, height) = self.output_dimensions();
        self.format == ExportFormat::Mp4
            && self.codec == VideoCodec::H264
            && !self.prefer_hardware_encoder
            && self.preset == VideoEncodingSpeed::VeryFast
            && self.output_fps <= 30
            && u64::from(width) * u64::from(height) <= 1920 * 1080
    }

    fn available_physical_workers() -> usize {
        let logical = std::thread::available_parallelism().map_or(1, |value| value.get());
        let physical = num_cpus::get_physical();
        if physical == 0 {
            logical
        } else {
            physical.min(logical)
        }
    }

    fn downscaled_software_policy_domain(&self) -> bool {
        let output = self.output_dimensions();
        self.software_policy_domain()
            && Self::available_physical_workers() >= 2
            && std::thread::available_parallelism().is_ok_and(|value| value.get() >= 4)
            && output != (self.region.width, self.region.height)
            && u64::from(output.0) * u64::from(output.1) >= 1_000_000
    }

    fn automatic_encode_threads(&self) -> u8 {
        // Preserve the preceding default until a fresh-throughput comparison
        // supports changing it. Hardware preference (including fallback) keeps
        // the encoder's automatic count; explicit Rust overrides are separate.
        if self.software_policy_domain() {
            Self::available_physical_workers().clamp(1, 2) as u8
        } else {
            0
        }
    }

    fn automatic_software_fallback_threads(&self) -> u8 {
        // Fallback screens did not support the software-only 30-fps cap in
        // this domain. Keep the exporter's physical-core policy, independently
        // of the setting selected for the initial hardware encoder.
        0
    }

    fn automatic_resize_threads(&self) -> u8 {
        // Select from the validated configuration domain, independently of the
        // encoder's worker count. Retuning one mechanism must not retune another.
        if self.downscaled_software_policy_domain() {
            2
        } else {
            0
        }
    }

    fn resize_policy(
        &self,
        explicit: bool,
        opened_encoder: (&str, bool),
        physical_workers: usize,
    ) -> Option<ResizePolicy> {
        if explicit || physical_workers < 4 || !self.h264_60fps() {
            return None;
        }
        let software = opened_encoder == ("libx264", false);
        if self.uhd_to_1080p() && (software || opened_encoder == ("h264_mf", true)) {
            return Some(if software && self.wgc_software_60fps_downscale_domain() {
                ResizePolicy::FollowBackend(CaptureBackendKind::WindowsGraphicsCapture)
            } else {
                ResizePolicy::DxgiOnly
            });
        }

        // A large general area reduction can exceed the entire 60 fps frame
        // budget. Limit the extra CPU cost to a two-worker pool, leaving the
        // encoder and the cheaper fixed-ratio filters on their current budgets.
        let source = (self.region.width, self.region.height);
        let output = self.output_dimensions();
        if cfg!(all(windows, target_arch = "x86_64"))
            && physical_workers >= 12
            && software
            && !self.prefer_hardware_encoder
            && !self.follow_mouse
            && !self.animation_source
            && self.webcam.is_none()
            && u64::from(source.0) * u64::from(source.1) >= 2 * 2560 * 1440
            && u64::from(output.0) * u64::from(output.1) > 1920 * 1080
            && output.1 >= 256
            && RecordingResizePlan::uses_general_area(source, output)
        {
            Some(ResizePolicy::Windows)
        } else {
            None
        }
    }

    fn webcam_conversion_threads(&self, opened_encoder: (&str, bool), cores: usize) -> u8 {
        let (w, h) = self.output_dimensions();
        // Full-frame conversion dominates the software path when only the
        // webcam changes. Leave cores for capture, camera filtering and x264.
        if self.webcam.is_none()
            || !self.software_policy_domain()
            || opened_encoder != ("libx264", false)
            || (w | h) & 1 != 0
            || u64::from(w) * u64::from(h) < 1280 * 720
        {
            return 0;
        }
        match cores {
            12.. => 4,
            6.. => 2,
            _ => 0,
        }
    }

    // Above this input rate the CPU path spends more time moving pixels than
    // waiting for the next capture. Use the source area even when scaling down.
    fn high_readback_rate(&self) -> bool {
        const PIXELS_PER_SECOND: u64 = 2560 * 1440 * 60;
        let pixels = u64::from(self.region.width) * u64::from(self.region.height);
        pixels.saturating_mul(u64::from(self.capture_fps)) > PIXELS_PER_SECOND
    }

    fn restoration_domain(&self) -> Option<ResizeFrameDomain> {
        if !cfg!(windows) || self.format != ExportFormat::Mp4 || self.animation_source {
            return None;
        }
        let source = (self.region.width, self.region.height);
        let output = self.output_dimensions();
        // The CPU compositor owns the same RGBA storage before any codec or
        // pixel-format conversion. Avoid tracking small copies unless a camera
        // or a high-rate native capture already warrants it.
        let worthwhile = u64::from(output.0) * u64::from(output.1) >= 1280 * 720
            || self.webcam.is_some()
            || (source == output && self.high_readback_rate());
        worthwhile.then_some(ResizeFrameDomain { source, output })
    }

    fn aligned_capture(&self) -> bool {
        if self.capture_fps != self.output_fps || !self.downscaled_software_policy_domain() {
            return false;
        }
        match (self.output_fps, self.capture_backend) {
            (30, CaptureBackendKind::Auto | CaptureBackendKind::DxgiDuplication) => true,
            // Free-running WGC can drift across a 24 fps slot boundary and
            // alternate a held image with two captures due at the next slot.
            // The aligned quarter-period phase leaves 31.25 ms for readback.
            (24, CaptureBackendKind::WindowsGraphicsCapture) => {
                cfg!(windows)
                    && !self.high_readback_rate()
                    && !self.follow_mouse
                    && !self.animation_source
                    && self.webcam.is_none()
            }
            _ => false,
        }
    }

    #[cfg(any(windows, test))]
    fn needs_precise_timer(&self, gpu_capture: bool) -> bool {
        if self.format != ExportFormat::Mp4 || self.capture_fps < 24 {
            return false;
        }
        if gpu_capture || !self.high_readback_rate() {
            return true;
        }
        // Large inputs can still leave time to wait between output frames.
        // Short deadlines matter when the encoder gets a smaller raster.
        let (width, height) = self.output_dimensions();
        self.capture_fps >= 60 && u64::from(width) * u64::from(height) <= 1920 * 1080
    }

    fn wgc_software_60fps_downscale_domain(&self) -> bool {
        cfg!(windows)
            && self.capture_backend == CaptureBackendKind::WindowsGraphicsCapture
            && !self.prefer_hardware_encoder
            && !self.follow_mouse
            && self.h264_60fps()
            && self.uhd_to_1080p()
    }

    fn h264_60fps(&self) -> bool {
        self.format == ExportFormat::Mp4
            && self.codec == VideoCodec::H264
            && self.preset == VideoEncodingSpeed::VeryFast
            && self.capture_fps == 60
            && self.output_fps == 60
    }

    fn uhd_to_1080p(&self) -> bool {
        // The half-size filter works in either orientation. The high-rate
        // worker settings cost more CPU per frame on a portrait scroll.
        (self.region.width, self.region.height) == (3840, 2160)
            && self.output_dimensions() == (1920, 1080)
    }
}

#[derive(Clone, Debug, Default)]
pub struct DirectRecordingReport {
    pub playback_source: Option<snow_recording_export::streaming::PublishedCapture>,
    pub follow_mouse: bool,
    pub follow_prepare_requests: u64,
    pub follow_monitor_switches: u64,
    pub follow_preparation_failures: u64,
    pub follow_peak_sources: u64,
    pub follow_prepare_latency_max: Duration,
    #[cfg(feature = "bench-pipeline-timing")]
    pub pixel_counters: snow_capture::pixel_counters::PixelCounters,
    pub gpu_memory_bytes: u64,
    pub recovery_count: u32,
    pub adapter: Option<String>,
    pub selected_pipeline: String,
    pub fallback_reason: Option<String>,
    pub fallback_stage: Option<String>,
    pub encoder_attempts: Vec<String>,
    pub abandoned_video_frames: u64,
    pub overlay_upload_bytes: u64,
    pub requested_video_encoder: String,
    pub direct_output: bool,
    pub partial_composition: bool,
    pub restoration_only: bool,
    pub cursor_attachment_requested: bool,
    pub asynchronous: bool,
    pub queued_video_replacements: u64,
    pub conversion_threads: u8,
    pub conversion_backend: String,
    pub effective_conversion_threads: Option<usize>,
    pub pixel_format: String,
    pub effective_encode_threads: usize,
    pub hardware_fallback: bool,
    pub capture_backend: String,
    /// Largest resize worker count selected for a composed frame. Automatic
    /// pools are used only within their immutable backend/geometry domain.
    pub resize_threads: usize,
    pub aligned_capture: bool,
    #[cfg(feature = "bench-pipeline-timing")]
    pub encoder_timings: snow_recording_export::bench_timing::EncoderTimings,
    pub encoded_frames: u64,
    pub superseded_capture_frames: u64,
    pub missed_output_slots: u64,
    pub coalesced_frames: u64,
    pub dropped_capture_frames: u64,
    pub video_encoder: String,
    pub used_hardware_video_encoder: bool,
    pub encoded_audio_frames: u64,
    pub inserted_silence_frames: u64,
    pub dropped_audio_frames: u64,
    /// Per-backend capture stage breakdown (`bench-stage-timing` builds only).
    #[cfg(feature = "bench-stage-timing")]
    pub capture_stage_timings: Option<StageHistogram>,
    /// Overlay compositing stage breakdown (`bench-compositor-timing` builds only).
    #[cfg(feature = "bench-compositor-timing")]
    pub compositor_timings: Option<StageHistogram>,
    /// Capture-to-encode latency summary (`bench-pipeline-timing` builds only).
    #[cfg(feature = "bench-pipeline-timing")]
    pub pipeline: Option<CapturePipelineStats>,
}

#[derive(Clone, Copy, Debug)]
pub(crate) enum ControlCommand {
    DiagnosticDisconnectGpuCapture,
    #[cfg(all(windows, any(test, feature = "bench-synthetic-input")))]
    InjectGpuFailure(snow_recording_export::streaming::GpuFailureStage),
    Pause(Instant),
    Resume(Instant),
    Stop(Instant),
    Cancel,
}

struct RuntimeHandles {
    control_tx: Sender<ControlCommand>,
    worker: JoinHandle<Result<DirectRecordingReport>>,
    /// Synthetic overlay input senders (`bench-synthetic-input` builds only).
    #[cfg(feature = "bench-synthetic-input")]
    synthetic: Option<BenchSyntheticInput>,
}

pub struct DirectRecordingSession {
    config: DirectRecordingConfig,
    encode_threads: u8,
    encode_threads_explicit: bool,
    resize_threads: u8,
    resize_threads_explicit: bool,
    align_capture: bool,
    stop_requested: AtomicBool,
    cancellation: CancellationToken,
    stop_boundary: Arc<OnceLock<Instant>>,
    control_clock: Arc<Mutex<Option<RecordingClock>>>,
    #[cfg(feature = "bench-synthetic-input")]
    bench_synthetic_input: bool,
    #[cfg(feature = "bench-synthetic-input")]
    bench_encoding: (u8, bool),
    #[cfg(feature = "bench-synthetic-input")]
    bench_async: bool,
    #[cfg(feature = "bench-synthetic-input")]
    bench_automatic_policies: bool,
    #[cfg(feature = "bench-synthetic-input")]
    bench_partial: bool,
    #[cfg(feature = "bench-synthetic-input")]
    bench_restoration_only: bool,
    #[cfg(feature = "bench-synthetic-input")]
    bench_skip_cursor: bool,
    #[cfg(feature = "bench-synthetic-input")]
    bench_direct_output: bool,
    state: Arc<AtomicU8>,
    runtime: Mutex<Option<RuntimeHandles>>,
    audio_control: AudioControlHandle,
    exclusion_generation: AtomicU64,
    capture_viewport: crate::capture_viewport::CaptureViewportState,
}

impl DirectRecordingSession {
    /// Disconnect the GPU source to qualify recovery in the packaged runtime.
    /// This diagnostic is never used by normal recording controls.
    #[doc(hidden)]
    pub fn disconnect_gpu_capture_for_diagnostics(&self) -> Result<()> {
        self.runtime
            .lock()
            .map_err(|_| ScreenRecorderError::Encode("recording runtime lock poisoned".into()))?
            .as_ref()
            .ok_or_else(|| ScreenRecorderError::Encode("recording has not started".into()))?
            .control_tx
            .try_send(ControlCommand::DiagnosticDisconnectGpuCapture)
            .map_err(|error| ScreenRecorderError::Encode(error.to_string()))
    }

    #[cfg(all(windows, any(test, feature = "bench-synthetic-input")))]
    pub fn inject_gpu_failure(&self) -> Result<()> {
        self.inject_gpu_failure_at(snow_recording_export::streaming::GpuFailureStage::Capture)
    }
    #[cfg(all(windows, any(test, feature = "bench-synthetic-input")))]
    pub fn inject_gpu_failure_at(
        &self,
        stage: snow_recording_export::streaming::GpuFailureStage,
    ) -> Result<()> {
        self.runtime
            .lock()
            .map_err(|_| ScreenRecorderError::Encode("recording runtime lock poisoned".into()))?
            .as_ref()
            .ok_or_else(|| ScreenRecorderError::Encode("recording has not started".into()))?
            .control_tx
            .try_send(ControlCommand::InjectGpuFailure(stage))
            .map_err(|error| ScreenRecorderError::Encode(error.to_string()))
    }
    pub fn create(config: DirectRecordingConfig) -> Result<Self> {
        config
            .validate()
            .map_err(ScreenRecorderError::InvalidConfig)?;
        let resize_threads = config.automatic_resize_threads();
        let align_capture = config.aligned_capture();
        let audio_control = AudioControlHandle::new();
        audio_control
            .set_gain_db(AudioSourceKind::System, config.system_audio_gain_db)
            .map_err(|error| ScreenRecorderError::InvalidConfig(error.to_string()))?;
        audio_control
            .set_gain_db(AudioSourceKind::Microphone, config.microphone_gain_db)
            .map_err(|error| ScreenRecorderError::InvalidConfig(error.to_string()))?;
        Ok(Self {
            config,
            encode_threads: 0,
            encode_threads_explicit: false,
            resize_threads,
            resize_threads_explicit: false,
            align_capture,
            stop_requested: AtomicBool::new(false),
            cancellation: CancellationToken::default(),
            stop_boundary: Default::default(),
            control_clock: Arc::new(Mutex::new(None)),
            #[cfg(feature = "bench-synthetic-input")]
            bench_synthetic_input: false,
            #[cfg(feature = "bench-synthetic-input")]
            bench_encoding: (0, false),
            #[cfg(feature = "bench-synthetic-input")]
            bench_async: false,
            #[cfg(feature = "bench-synthetic-input")]
            bench_automatic_policies: false,
            #[cfg(feature = "bench-synthetic-input")]
            bench_partial: false,
            #[cfg(feature = "bench-synthetic-input")]
            bench_restoration_only: false,
            #[cfg(feature = "bench-synthetic-input")]
            bench_skip_cursor: false,
            #[cfg(feature = "bench-synthetic-input")]
            bench_direct_output: false,
            state: Arc::new(AtomicU8::new(state_to_u8(RecordingState::Created))),
            runtime: Mutex::new(None),
            audio_control,
            exclusion_generation: AtomicU64::new(0),
            capture_viewport: Default::default(),
        })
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

    /// Windows excludes application-owned windows through native display affinity.
    /// Acknowledge the caller's generation without restarting video acquisition.
    pub fn request_exclusions(
        &self,
        windows: Vec<u32>,
        processes: Vec<i32>,
        required: Vec<u32>,
    ) -> Result<u64> {
        if windows.len() > 4096
            || processes.len() > 4096
            || required.len() > 4096
            || required.iter().any(|id| !windows.contains(id))
        {
            return Err(ScreenRecorderError::InvalidConfig(
                "invalid capture exclusions".into(),
            ));
        }
        Ok(self.exclusion_generation.fetch_add(1, Ordering::AcqRel) + 1)
    }

    pub fn exclusion_status(&self) -> (u64, u64, u32) {
        let generation = self.exclusion_generation.load(Ordering::Acquire);
        (generation, generation, 0)
    }

    /// Override encoder workers before startup; zero requests the exporter's
    /// physical-core policy, including in domains with an application limit.
    /// This Rust-only control leaves the recording settings and C ABI unchanged.
    pub fn set_encode_threads(&mut self, threads: u8) -> Result<()> {
        if self.state() != RecordingState::Created {
            return Err(ScreenRecorderError::InvalidConfig(
                "encoder threads must be configured before recording starts".into(),
            ));
        }
        self.encode_threads = threads;
        self.encode_threads_explicit = true;
        Ok(())
    }

    fn encoder_config(&self) -> StreamingEncoderConfig {
        let mut config = self.config.streaming_config();
        if self.encode_threads_explicit {
            config.encode_threads = self.encode_threads;
        } else if self.config.wgc_software_60fps_downscale_domain()
            && DirectRecordingConfig::available_physical_workers() >= 12
        {
            config.encode_threads = 8;
        }
        config
    }

    fn software_fallback_threads(&self) -> Option<u8> {
        (self.config.prefer_hardware_encoder && !self.encode_threads_explicit)
            .then(|| self.config.automatic_software_fallback_threads())
    }

    /// Override whether capture acquisition is aligned to this session's output clock.
    pub fn set_aligned_capture(&mut self, enabled: bool) -> Result<()> {
        if self.state() != RecordingState::Created {
            return Err(ScreenRecorderError::InvalidConfig(
                "capture pacing must be configured before recording starts".into(),
            ));
        }
        self.align_capture = enabled;
        Ok(())
    }

    /// Configure an optional bounded resize pool before recording starts.
    /// Zero or one retains serial pixel selection; at most four row workers are allowed.
    pub fn set_resize_threads(&mut self, threads: u8) -> Result<()> {
        if self.state() != RecordingState::Created || threads > 4 {
            return Err(ScreenRecorderError::InvalidConfig(
                "resize workers must be configured before recording and cannot exceed four".into(),
            ));
        }
        self.resize_threads = threads;
        self.resize_threads_explicit = true;
        Ok(())
    }

    #[cfg(feature = "bench-synthetic-input")]
    pub fn set_bench_automatic_policies(&mut self, enabled: bool) -> Result<()> {
        if self.state() != RecordingState::Created {
            return Err(ScreenRecorderError::InvalidConfig(
                "automatic policies must be selected before startup".into(),
            ));
        }
        self.bench_automatic_policies = enabled;
        Ok(())
    }

    /// The direct-output experiment bypasses overlay restoration.
    #[cfg(feature = "bench-synthetic-input")]
    pub fn set_bench_direct_output(&mut self, direct_output: bool) -> Result<()> {
        if self.state() != RecordingState::Created {
            return Err(ScreenRecorderError::InvalidConfig(
                "direct output must be selected before startup".into(),
            ));
        }
        self.bench_direct_output = direct_output;
        Ok(())
    }

    #[cfg(feature = "bench-synthetic-input")]
    pub fn set_bench_skip_unneeded_cursor(&mut self, enabled: bool) -> Result<()> {
        if self.state() != RecordingState::Created {
            return Err(ScreenRecorderError::InvalidConfig(
                "cursor attachment must be selected before startup".into(),
            ));
        }
        self.bench_skip_cursor = enabled;
        Ok(())
    }

    #[cfg(feature = "bench-synthetic-input")]
    pub fn set_bench_restoration_only(&mut self, enabled: bool) -> Result<()> {
        if self.state() != RecordingState::Created {
            return Err(ScreenRecorderError::InvalidConfig(
                "overlay restoration must be selected before startup".into(),
            ));
        }
        self.bench_restoration_only = enabled;
        Ok(())
    }

    #[cfg(feature = "bench-synthetic-input")]
    pub fn set_bench_partial_composition(&mut self, enabled: bool) -> Result<()> {
        if self.state() != RecordingState::Created {
            return Err(ScreenRecorderError::InvalidConfig(
                "partial composition must be selected before startup".into(),
            ));
        }
        self.bench_partial = enabled;
        Ok(())
    }

    #[cfg(feature = "bench-synthetic-input")]
    pub fn set_bench_async_encoding(&mut self, enabled: bool) -> Result<()> {
        if self.state() != RecordingState::Created {
            return Err(ScreenRecorderError::InvalidConfig(
                "encoder execution must be selected before startup".into(),
            ));
        }
        self.bench_async = enabled;
        Ok(())
    }

    #[cfg(feature = "bench-synthetic-input")]
    pub fn set_bench_encoding(
        &mut self,
        conversion_threads: u8,
        force_hardware_failure: bool,
    ) -> Result<()> {
        if self.state() != RecordingState::Created || conversion_threads > 4 {
            return Err(ScreenRecorderError::InvalidConfig("benchmark encoding controls require an unstarted session and at most four conversion workers".into()));
        }
        self.bench_encoding = (conversion_threads, force_hardware_failure);
        Ok(())
    }

    #[cfg(feature = "bench-synthetic-input")]
    pub fn set_bench_synthetic_input(&mut self, enabled: bool) -> Result<()> {
        if self.state() != RecordingState::Created {
            return Err(ScreenRecorderError::InvalidConfig(
                "synthetic bench input must be configured before recording starts".into(),
            ));
        }
        self.bench_synthetic_input = enabled;
        Ok(())
    }

    /// Feed a synthetic cursor position (region-relative) to the trail and
    /// cursor overlays without moving the physical pointer.
    #[cfg(feature = "bench-synthetic-input")]
    pub fn bench_observe_cursor(&self, x: i32, y: i32) -> Result<()> {
        self.with_bench_synthetic(|synthetic| {
            synthetic
                .cursor
                .try_send((Instant::now(), x, y))
                .map_err(|error| ScreenRecorderError::Encode(format!("synthetic cursor: {error}")))
        })
    }

    /// Drive follow capture in desktop pixels without moving the physical pointer.
    /// The benchmark override is process-local; benchmark recordings run serially.
    #[cfg(all(windows, feature = "bench-synthetic-input"))]
    pub fn bench_observe_desktop_cursor(&self, x: i32, y: i32) -> Result<()> {
        if !self.config.follow_mouse || !self.bench_synthetic_input {
            return Err(ScreenRecorderError::InvalidConfig(
                "desktop bench observations require follow mode and synthetic input".into(),
            ));
        }
        snow_capture::set_bench_follow_mouse_position(Some((x, y)));
        Ok(())
    }

    /// Feed a synthetic left-button click (region-relative) to the click
    /// overlay without pressing the physical mouse.
    #[cfg(feature = "bench-synthetic-input")]
    pub fn bench_observe_click(&self, x: i32, y: i32) -> Result<()> {
        self.with_bench_synthetic(|synthetic| {
            synthetic
                .clicks
                .try_send(MouseClickObservation {
                    down: true,
                    modifiers: [false; 8],
                    at: Instant::now(),
                    x,
                    y,
                    button: ObservedMouseButton::Left,
                })
                .map_err(|error| ScreenRecorderError::Encode(format!("synthetic click: {error}")))
        })
    }

    /// Feed a synthetic key edge to the keyboard overlay without emitting a
    /// physical keystroke. Modifier state is tracked across calls.
    #[cfg(feature = "bench-synthetic-input")]
    pub fn bench_observe_key(&self, key: u16, down: bool) -> Result<()> {
        self.with_bench_synthetic(|synthetic| synthetic.observe_key(key, down))
    }

    #[cfg(feature = "bench-synthetic-input")]
    fn with_bench_synthetic(
        &self,
        observe: impl FnOnce(&mut BenchSyntheticInput) -> Result<()>,
    ) -> Result<()> {
        let mut runtime = self.runtime.lock().map_err(|_| {
            ScreenRecorderError::InvalidConfig("direct recording runtime lock poisoned".to_string())
        })?;
        let Some(synthetic) = runtime
            .as_mut()
            .and_then(|handles| handles.synthetic.as_mut())
        else {
            return Err(ScreenRecorderError::InvalidConfig(
                "synthetic bench input requires a started session that opted in".into(),
            ));
        };
        observe(synthetic)
    }

    /// Obtain before start so callers can cancel without borrowing a busy session.
    pub fn cancellation(&self) -> CancellationToken {
        self.cancellation.clone()
    }

    pub fn start(&mut self) -> Result<()> {
        if self.state() != RecordingState::Created {
            return Err(ScreenRecorderError::InvalidConfig(
                "direct recording can only start from Created state".to_string(),
            ));
        }

        if self.cancellation.is_canceled() {
            return Err(ScreenRecorderError::ExportCanceled);
        }
        if self.config.format == ExportFormat::M4a {
            let (control_tx, worker) = audio_only::AudioWorker {
                controls: self.audio_control.clone(),
                state: self.state.clone(),
                control_clock: self.control_clock.clone(),
                stop_boundary: self.stop_boundary.clone(),
                cancellation: self.cancellation.clone(),
            }
            .start(self.config.clone(), |report| DirectRecordingReport {
                selected_pipeline: "audio-only".into(),
                encoded_audio_frames: report.encoded_audio_frames,
                inserted_silence_frames: report.inserted_silence_frames,
                dropped_audio_frames: report.dropped_audio_frames,
                ..Default::default()
            })?;
            *self.runtime.lock().unwrap_or_else(|e| e.into_inner()) = Some(RuntimeHandles {
                control_tx,
                worker,
                #[cfg(feature = "bench-synthetic-input")]
                synthetic: None,
            });
            return Ok(());
        }
        let resize_pool = initial_resize_pool(
            self.resize_threads,
            self.resize_threads_explicit,
            open_resize_pool,
        )?;
        #[cfg(feature = "bench-synthetic-input")]
        let include_cursor = if self.config.follow_mouse {
            self.config.show_cursor
        } else {
            !self.bench_skip_cursor || self.config.needs_cursor_observations()
        };
        #[cfg(not(feature = "bench-synthetic-input"))]
        let include_cursor = self.config.show_cursor;
        let (click_tx, click_rx) = crossbeam_channel::bounded(CLICK_QUEUE_DEPTH);
        #[cfg(feature = "bench-synthetic-input")]
        let bench_click_tx = self.bench_synthetic_input.then(|| click_tx.clone());
        let mouse_hook = if self.config.follow_mouse {
            MouseHookObserver::start_desktop(click_tx)
        } else {
            MouseHookObserver::start(
                (
                    self.config.region.x,
                    self.config.region.y,
                    self.config.region.width,
                    self.config.region.height,
                ),
                click_tx,
            )
        }
        .map_err(ScreenRecorderError::Encode)?;
        #[cfg(feature = "bench-synthetic-input")]
        let (keyboard_input, bench_keyboard_tx, bench_keyboard_generation) = match (
            self.config.keyboard.is_some() && self.config.show_keyboard,
            self.bench_synthetic_input,
        ) {
            (true, true) => {
                let (input, sender) =
                    KeyboardInput::start_with_synthetic_sender().map_err(|error| {
                        ScreenRecorderError::Encode(format!("keyboard recording: {error}"))
                    })?;
                let generation = Arc::clone(&input.generation);
                (Some(input), Some(sender), Some(generation))
            }
            (true, false) => (
                Some(KeyboardInput::start().map_err(|error| {
                    ScreenRecorderError::Encode(format!("keyboard recording: {error}"))
                })?),
                None,
                None,
            ),
            (false, _) => (None, None, None),
        };
        #[cfg(not(feature = "bench-synthetic-input"))]
        let keyboard_input = self
            .config
            .keyboard
            .as_ref()
            .filter(|_| self.config.show_keyboard)
            .map(|_| KeyboardInput::start())
            .transpose()
            .map_err(|error| ScreenRecorderError::Encode(format!("keyboard recording: {error}")))?;
        #[cfg(feature = "bench-synthetic-input")]
        let (bench_cursor_tx, bench_cursor_rx) = if self.bench_synthetic_input {
            let (sender, receiver) = crossbeam_channel::bounded(BENCH_CURSOR_QUEUE_DEPTH);
            (Some(sender), Some(receiver))
        } else {
            (None, None)
        };
        let (control_tx, control_rx) = crossbeam_channel::bounded(CONTROL_QUEUE_DEPTH);
        let config = self.config.clone();
        let mut streaming_config = StreamingEncoder::builder(self.encoder_config());
        if config.playback_source {
            streaming_config = streaming_config.playback_source();
        }
        if config.animation_source {
            streaming_config = streaming_config.pad_animation_canvas();
        }
        if let Some(threads) = self.software_fallback_threads() {
            streaming_config = streaming_config.software_fallback_threads(threads);
        }
        #[cfg(feature = "bench-synthetic-input")]
        let bench_encoding = self.bench_encoding;
        #[cfg(not(feature = "bench-synthetic-input"))]
        let bench_encoding = (0, false);
        #[cfg(feature = "bench-synthetic-input")]
        let asynchronous = self.bench_async;
        #[cfg(not(feature = "bench-synthetic-input"))]
        let asynchronous = false;
        let align_capture = self.align_capture;
        let encode_threads_explicit = self.encode_threads_explicit;
        let resize_threads_explicit = self.resize_threads_explicit;
        #[cfg(feature = "bench-synthetic-input")]
        let automatic_policies = self.bench_automatic_policies;
        #[cfg(not(feature = "bench-synthetic-input"))]
        let automatic_policies = true;
        let (ready_tx, ready_rx) = std::sync::mpsc::sync_channel(1);
        let worker_state = Arc::clone(&self.state);
        let audio_control = self.audio_control.clone();
        let stop_boundary = Arc::clone(&self.stop_boundary);
        let cancellation = self.cancellation.clone();
        let control_clock = Arc::clone(&self.control_clock);
        let capture_viewport = self.capture_viewport.clone();
        #[cfg(feature = "bench-synthetic-input")]
        let bench_partial = self.bench_partial;
        #[cfg(feature = "bench-synthetic-input")]
        let restoration_only = self.bench_restoration_only;
        #[cfg(feature = "bench-synthetic-input")]
        let bench_direct_output = self.bench_direct_output;
        let worker = std::thread::Builder::new()
            .name("snow-direct-recording".to_string())
            .spawn(move || {
                snow_core::qos::apply_current_thread();
                let result = (|| {
                    let mut compositor = VisualCompositor::new(config.output_dimensions());
                    compositor.configure_follow_mouse(&config)?;
                    let effects = config.effects_config();
                    compositor.effects = Some(effects.clone());
                    compositor.mouse_input_style = (effects.record_mouse_clicks
                        || effects.record_mouse_scrolling)
                        .then(|| effects.keyboard.clone())
                        .flatten();
                    compositor.include_mouse_modifiers = config
                        .keyboard_filter
                        .include_mouse_modifiers(effects.show_keyboard);
                    compositor.resize_pool = resize_pool;
                    #[cfg(feature = "bench-synthetic-input")]
                    {
                        compositor.restoration_only = restoration_only;
                        compositor.partial = bench_partial;
                        compositor.direct_output = bench_direct_output;
                    }
                    if let Some(style) = effects.keyboard.as_ref().filter(|_| {
                        effects.show_keyboard
                            || effects.record_mouse_clicks
                            || effects.record_mouse_scrolling
                    }) {
                        match crate::keyboard_rasterizer::create(style) {
                            Ok(rasterizer) => {
                                compositor.input_effects.keyboard = Some(
                                    KeyboardOverlay::new(config.output_dimensions(), rasterizer)
                                        .with_keycap_size(style.keycap_size)
                                        .with_icon_color(style.text_rgba)
                                        .reserve_playback_time(config.reserve_playback_time, style)
                                        .map_err(ScreenRecorderError::Encode)?,
                                )
                            }
                            Err(error) => {
                                let message = format!("keyboard recording: {error}");
                                return Err(ScreenRecorderError::Encode(message));
                            }
                        }
                    }
                    #[cfg(windows)]
                    let mut negotiation = gpu::Negotiation::default();
                    #[cfg(windows)]
                    let gpu_setup = if gpu::eligible(&config, &streaming_config) {
                        if bench_encoding.1 {
                            Err(ScreenRecorderError::Encode(
                                "injected GPU initialization failure".into(),
                            ))
                        } else {
                            gpu::prepare(
                                &config,
                                &streaming_config,
                                include_cursor,
                                &mut compositor,
                                &mut negotiation,
                            )
                        }
                    } else {
                        Ok(None)
                    };
                    #[cfg(windows)]
                    let (
                        mut capture_stream,
                        mut gpu_compositor,
                        streaming_config,
                        mut fallback_reason,
                    ) = match negotiation.fallback(gpu_setup)? {
                        Some((stream, processor, device)) => (
                            DirectCapture::Gpu(stream),
                            Some(processor),
                            streaming_config
                                .gpu_input(snow_recording_export::gpu::GpuInputConfig { device })
                                .recoverable(),
                            None,
                        ),
                        None => {
                            let reason = negotiation.fallback_reason();
                            (
                                DirectCapture::cpu_with_deadline(
                                    &config,
                                    include_cursor,
                                    compositor.follow,
                                    negotiation.take_capture_deadline(),
                                )?,
                                None,
                                streaming_config,
                                reason,
                            )
                        }
                    };
                    #[cfg(not(windows))]
                    let capture_stream =
                        DirectCapture::cpu(&config, include_cursor, compositor.follow)?;
                    let clock = RecordingClock::new(Instant::now());
                    *control_clock.lock().unwrap_or_else(|e| e.into_inner()) = Some(clock.clone());
                    #[cfg(windows)]
                    // Losing native surface interop does not rule out a CPU-input
                    // hardware encoder for either H.264 or HEVC.
                    let fallback_config = streaming_config.clone().cpu_input();
                    #[cfg(windows)]
                    let asynchronous = asynchronous && gpu_compositor.is_none();
                    if cancellation.is_canceled() {
                        return Err(ScreenRecorderError::ExportCanceled);
                    }
                    let created = RecordingEncoder::new(
                        streaming_config,
                        start_optional_audio_stream(
                            &config,
                            audio_control.clone(),
                            &stop_boundary,
                            &cancellation,
                        ),
                        (config.enable_system_audio, config.enable_microphone),
                        clock.clone(),
                        asynchronous,
                        bench_encoding,
                    );
                    let mut encoder = match created {
                        Ok(encoder) => encoder,
                        #[cfg(windows)]
                        Err(error) if gpu_compositor.is_some() => {
                            if cancellation.is_canceled() {
                                return Err(ScreenRecorderError::ExportCanceled);
                            }
                            negotiation.stage = Some("encoder_startup".into());
                            negotiation.fallback::<()>(Err(error))?;
                            fallback_reason = negotiation.fallback_reason();
                            capture_stream.stop();
                            gpu_compositor.take();
                            capture_stream =
                                DirectCapture::cpu(&config, include_cursor, compositor.follow)?;
                            RecordingEncoder::new(
                                fallback_config,
                                start_optional_audio_stream(
                                    &config,
                                    audio_control.clone(),
                                    &stop_boundary,
                                    &cancellation,
                                ),
                                (config.enable_system_audio, config.enable_microphone),
                                clock.clone(),
                                false,
                                bench_encoding,
                            )?
                        }
                        Err(error) => return Err(error),
                    };
                    if automatic_policies {
                        compositor.restoration_domain = config.restoration_domain();
                        compositor.restoration_only |= compositor.restoration_domain.is_some();
                        let cores = DirectRecordingConfig::available_physical_workers();
                        if bench_encoding.0 == 0 && !encode_threads_explicit {
                            let workers = config
                                .webcam_conversion_threads(encoder.opened_video_encoder(), cores);
                            encoder.prefer_conversion_threads(workers);
                        }
                        if let Some(policy) = config.resize_policy(
                            resize_threads_explicit,
                            encoder.opened_video_encoder(),
                            cores,
                        ) && let Ok(pool) = open_resize_pool(policy.workers())
                        {
                            // Allocate the pool before acknowledging startup and
                            // check actual backend and geometry at composition.
                            let domain = ResizeFrameDomain {
                                source: (config.region.width, config.region.height),
                                output: config.output_dimensions(),
                            };
                            compositor.resize_domain = Some((domain, policy));
                            compositor.resize_pool = Some(pool);
                        }
                    }
                    let sample_positions = config.needs_mouse_positions();
                    #[cfg(feature = "bench-synthetic-input")]
                    let sample_positions = sample_positions && bench_cursor_rx.is_none();
                    let mouse_positions = sample_positions
                        .then(|| MousePositionStream::start(config.effective_mouse_effects_fps()))
                        .transpose()?;
                    if let Some(mouse) = &mouse_positions {
                        mouse.reset(Some(clock.started_at()));
                        compositor.sampled_highlight = Some(None);
                        compositor
                            .input_effects
                            .trail
                            .set_lifetime_ms(config.mouse_trail_duration_ms);
                    }
                    // As in audio-only startup, readiness and cancellation are ordered.
                    // The single-use channel has one slot, so publication never blocks.
                    cancellation
                        .commit(|| {
                            worker_state
                                .store(state_to_u8(RecordingState::Running), Ordering::Release);
                            let _ = ready_tx.send(());
                        })
                        .map_err(|_| ScreenRecorderError::ExportCanceled)?;
                    run_direct_worker(DirectWorkerInputs {
                        capture_viewport,
                        stop_boundary,
                        cancellation,
                        include_cursor,
                        config,
                        encoder,
                        align_capture,
                        capture_stream,
                        mouse_hook,
                        mouse_positions,
                        click_rx,
                        keyboard_input,
                        compositor,
                        #[cfg(windows)]
                        gpu_compositor,
                        #[cfg(windows)]
                        fallback_reason,
                        #[cfg(windows)]
                        negotiation,
                        control_rx,
                        clock,
                        asynchronous,
                        #[cfg(feature = "bench-synthetic-input")]
                        bench_cursor_rx,
                    })
                })();
                worker_state.store(state_to_u8(RecordingState::Stopped), Ordering::Release);
                audio_control.mark_stopped();
                result
            })
            .map_err(|error| ScreenRecorderError::Io(std::io::Error::other(error)))?;
        let worker = match crate::worker_startup::started_worker(
            worker,
            ready_rx.recv().is_ok(),
            "direct recording",
        ) {
            Ok(worker) => worker,
            Err(error) => {
                self.state
                    .store(state_to_u8(RecordingState::Stopped), Ordering::Release);
                self.audio_control.mark_stopped();
                self.control_clock
                    .lock()
                    .unwrap_or_else(|e| e.into_inner())
                    .take();
                return Err(error);
            }
        };
        #[cfg(feature = "bench-synthetic-input")]
        let synthetic = self.bench_synthetic_input.then(|| BenchSyntheticInput {
            clicks: bench_click_tx.expect("synthetic clicks sender"),
            // Absent when the session records without a keyboard overlay.
            keys: bench_keyboard_tx,
            generation: bench_keyboard_generation,
            cursor: bench_cursor_tx.expect("synthetic cursor sender"),
            pressed: [0; 256],
            layout: bench_keyboard_layout(),
        });
        *self.runtime.lock().map_err(|_| {
            ScreenRecorderError::InvalidConfig("direct recording runtime lock poisoned".to_string())
        })? = Some(RuntimeHandles {
            control_tx,
            worker,
            #[cfg(feature = "bench-synthetic-input")]
            synthetic,
        });
        Ok(())
    }

    pub fn pause(&self) -> Result<()> {
        self.transition(RecordingState::Running, RecordingState::Paused)
    }

    pub fn resume(&self) -> Result<()> {
        self.transition(RecordingState::Paused, RecordingState::Running)
    }

    pub fn request_stop(&self) -> Result<()> {
        if self.stop_requested.load(Ordering::Acquire) {
            return Ok(());
        }
        let runtime = self.runtime.lock().map_err(|_| {
            ScreenRecorderError::Encode("direct recording runtime lock poisoned".into())
        })?;
        let runtime = runtime.as_ref().ok_or_else(|| {
            ScreenRecorderError::InvalidConfig("direct recording session was not started".into())
        })?;
        if !self.stop_requested.swap(true, Ordering::AcqRel) {
            let control = self.control_clock.lock().unwrap_or_else(|e| e.into_inner());
            let at = Instant::now();
            if let Some(clock) = control.as_ref() {
                clock.controller().mark_pause(at);
            }
            let _ = self.stop_boundary.set(at);
            let _ = runtime.control_tx.try_send(ControlCommand::Stop(at));
        }
        Ok(())
    }
    pub fn stop(self) -> Result<DirectRecordingReport> {
        self.request_stop()?;
        let runtime = self
            .runtime
            .lock()
            .map_err(|_| {
                ScreenRecorderError::InvalidConfig(
                    "direct recording runtime lock poisoned".to_string(),
                )
            })?
            .take()
            .ok_or_else(|| {
                ScreenRecorderError::InvalidConfig(
                    "direct recording session was not started".to_string(),
                )
            })?;
        let result = runtime.worker.join().map_err(|_| {
            ScreenRecorderError::Encode("direct recording worker panicked".to_string())
        })?;
        self.state
            .store(state_to_u8(RecordingState::Stopped), Ordering::Release);
        result
    }

    pub fn state(&self) -> RecordingState {
        state_from_u8(self.state.load(Ordering::Acquire))
    }

    fn transition(&self, expected: RecordingState, next: RecordingState) -> Result<()> {
        if self.state() != expected {
            return Err(ScreenRecorderError::InvalidConfig(format!(
                "direct recording transition requires {expected:?} state"
            )));
        }
        let runtime = self.runtime.lock().map_err(|_| {
            ScreenRecorderError::InvalidConfig("direct recording runtime lock poisoned".to_string())
        })?;
        if self.state() != expected {
            return Err(ScreenRecorderError::InvalidConfig(format!(
                "direct recording transition requires {expected:?} state"
            )));
        }
        if self.stop_requested.load(Ordering::Acquire) {
            return Err(ScreenRecorderError::InvalidConfig(
                "direct recording is stopping".into(),
            ));
        }
        let runtime = runtime.as_ref().ok_or_else(|| {
            ScreenRecorderError::InvalidConfig(
                "direct recording runtime is not initialized".to_string(),
            )
        })?;
        if runtime.control_tx.is_full() {
            return Err(ScreenRecorderError::Encode(
                "direct recording control queue is full".into(),
            ));
        }
        let control = self.control_clock.lock().unwrap_or_else(|e| e.into_inner());
        let at = Instant::now();
        let command = match next {
            RecordingState::Paused => ControlCommand::Pause(at),
            RecordingState::Running => ControlCommand::Resume(at),
            _ => unreachable!("invalid internal recording transition"),
        };
        if let Some(clock) = control.as_ref() {
            match command {
                ControlCommand::Pause(at) => clock.controller().mark_pause(at),
                ControlCommand::Resume(at) => clock.controller().mark_resume(at),
                _ => {}
            }
        }
        runtime.control_tx.try_send(command).map_err(|_| {
            ScreenRecorderError::Encode("direct recording worker stopped".to_string())
        })?;
        if self.config.format != ExportFormat::M4a
            && let Some(webcam) = &self.config.webcam
        {
            webcam
                .source
                .set_recording_active(next == RecordingState::Running);
        }
        commit_transition(&self.state, state_to_u8(expected), state_to_u8(next))
    }
}

impl Drop for DirectRecordingSession {
    fn drop(&mut self) {
        let runtime = match self.runtime.get_mut() {
            Ok(runtime) => runtime.take(),
            Err(poisoned) => poisoned.into_inner().take(),
        };
        if let Some(runtime) = runtime {
            self.cancellation.cancel();
            let _ = runtime.control_tx.try_send(ControlCommand::Cancel);
            let _ = runtime.worker.join();
        }
    }
}

/// Sender side of a started session's synthetic overlay inputs
/// (`bench-synthetic-input` builds only). Coordinates are region-relative,
/// matching what the low-level hooks report. Nothing here injects OS input:
/// the mouse and keyboard devices are never touched.
#[cfg(feature = "bench-synthetic-input")]
struct BenchSyntheticInput {
    clicks: Sender<MouseClickObservation>,
    /// Absent when the session records without a keyboard overlay.
    keys: Option<Sender<KeyObservation>>,
    /// Current keyboard generation so synthetic events pass the worker's
    /// overflow rejection check without forcing a reset.
    generation: Option<Arc<AtomicU64>>,
    cursor: Sender<(Instant, i32, i32)>,
    /// Synthetic modifier state mirrored from the observed key edges.
    pressed: [u8; 256],
    layout: usize,
}

#[cfg(feature = "bench-synthetic-input")]
impl BenchSyntheticInput {
    fn observe_key(&mut self, key: u16, down: bool) -> Result<()> {
        let Some(keys) = self.keys.as_ref() else {
            return Err(ScreenRecorderError::InvalidConfig(
                "synthetic keys require an enabled keyboard overlay".into(),
            ));
        };
        if usize::from(key) >= self.pressed.len() {
            return Err(ScreenRecorderError::InvalidConfig(format!(
                "virtual key {key:#04x} is outside the synthetic keyboard state range"
            )));
        }
        self.pressed[usize::from(key)] = u8::from(down) * 0x80;
        let observation = KeyObservation {
            at: Instant::now(),
            key,
            scan: bench_scan_code(key, self.layout),
            down,
            layout: self.layout,
            pressed: self.pressed,
            alt_gr: false,
            generation: self
                .generation
                .as_deref()
                .map_or(0, |generation| generation.load(Ordering::Acquire)),
        };
        keys.try_send(observation)
            .map_err(|error| ScreenRecorderError::Encode(format!("synthetic key: {error}")))
    }
}

#[cfg(all(windows, feature = "bench-synthetic-input"))]
fn bench_keyboard_layout() -> usize {
    unsafe { windows::Win32::UI::Input::KeyboardAndMouse::GetKeyboardLayout(0) }.0 as usize
}

#[cfg(all(not(windows), feature = "bench-synthetic-input"))]
fn bench_keyboard_layout() -> usize {
    0
}

#[cfg(all(windows, feature = "bench-synthetic-input"))]
fn bench_scan_code(key: u16, layout: usize) -> u32 {
    use windows::Win32::UI::Input::KeyboardAndMouse::{HKL, MAPVK_VK_TO_VSC_EX, MapVirtualKeyExW};
    unsafe {
        MapVirtualKeyExW(
            u32::from(key),
            MAPVK_VK_TO_VSC_EX,
            Some(HKL(layout as *mut _)),
        )
    }
}

#[cfg(all(not(windows), feature = "bench-synthetic-input"))]
fn bench_scan_code(_key: u16, _layout: usize) -> u32 {
    0
}

/// Deterministic wedge cursor drawn by the overlays when synthetic cursor
/// positions replace the capture-attached samples.
#[cfg(feature = "bench-synthetic-input")]
fn synthetic_arrow_cursor_shape() -> CursorShape {
    const SIZE: u32 = 24;
    const EDGE: i32 = 2;
    let mut rgba = Vec::with_capacity((SIZE * SIZE * 4) as usize);
    for y in 0..SIZE {
        for x in 0..SIZE {
            let (x, y) = (x as i32, y as i32);
            let pixel = if x <= y {
                [0, 0, 0, 255]
            } else if x <= y + EDGE {
                [255, 255, 255, 255]
            } else {
                [0, 0, 0, 0]
            };
            rgba.extend_from_slice(&pixel);
        }
    }
    CursorShape::from_rgba(0, 0, SIZE, SIZE, CursorCompositionMode::AlphaBlend, rgba)
}

/// A worker can finish after checking a control command but before acknowledging it.
pub(crate) fn commit_transition(state: &AtomicU8, from: u8, to: u8) -> Result<()> {
    state
        .compare_exchange(from, to, Ordering::AcqRel, Ordering::Acquire)
        .map(|_| ())
        .map_err(|_| ScreenRecorderError::InvalidConfig("recording has stopped".into()))
}

fn state_to_u8(state: RecordingState) -> u8 {
    match state {
        RecordingState::Created => 0,
        RecordingState::Running => 1,
        RecordingState::Paused => 2,
        RecordingState::Stopped => 3,
    }
}

fn state_from_u8(value: u8) -> RecordingState {
    match value {
        1 => RecordingState::Running,
        2 => RecordingState::Paused,
        3 => RecordingState::Stopped,
        _ => RecordingState::Created,
    }
}

fn direct_termination(
    cancel: &CancellationToken,
    stop: &OnceLock<Instant>,
) -> Option<(Instant, bool)> {
    if cancel.is_canceled() {
        return Some((Instant::now(), true));
    }
    stop.get().copied().map(|at| (at, false))
}

#[derive(Default)]
struct FrameRefresh {
    pending: bool,
}

impl FrameRefresh {
    fn needed(&self, changed: bool, animating: bool) -> bool {
        changed || animating || self.pending
    }

    fn try_submit(
        &mut self,
        animating: bool,
        submit: impl FnOnce() -> Result<bool>,
    ) -> Result<bool> {
        let submitted = submit()?;
        // Preparation consumes a change even if no GPU surface is available.
        // A submitted animation also needs a final frame to clear its last pixels.
        self.pending = !submitted || animating;
        Ok(submitted)
    }
}

struct DirectWorkerInputs {
    capture_viewport: crate::capture_viewport::CaptureViewportState,
    stop_boundary: Arc<OnceLock<Instant>>,
    cancellation: CancellationToken,
    include_cursor: bool,
    align_capture: bool,
    config: DirectRecordingConfig,
    encoder: RecordingEncoder,
    capture_stream: DirectCapture,
    mouse_hook: MouseHookObserver,
    mouse_positions: Option<MousePositionStream>,
    click_rx: Receiver<MouseClickObservation>,
    keyboard_input: Option<KeyboardInput>,
    compositor: VisualCompositor,
    #[cfg(windows)]
    gpu_compositor: Option<gpu::GpuVisualCompositor>,
    #[cfg(windows)]
    fallback_reason: Option<String>,
    #[cfg(windows)]
    negotiation: gpu::Negotiation,
    control_rx: Receiver<ControlCommand>,
    clock: RecordingClock,
    asynchronous: bool,
    /// Synthetic cursor positions (`bench-synthetic-input` builds only).
    #[cfg(feature = "bench-synthetic-input")]
    bench_cursor_rx: Option<Receiver<(Instant, i32, i32)>>,
}

fn run_direct_worker(inputs: DirectWorkerInputs) -> Result<DirectRecordingReport> {
    let mut webcam_capture = crate::webcam::CaptureLease::new(&inputs.config);
    let DirectWorkerInputs {
        capture_viewport,
        stop_boundary,
        cancellation,
        include_cursor,
        align_capture,
        config,
        mut encoder,
        capture_stream,
        mouse_hook,
        mut mouse_positions,
        click_rx,
        mut keyboard_input,
        mut compositor,
        #[cfg(windows)]
        mut gpu_compositor,
        #[cfg(windows)]
        mut fallback_reason,
        #[cfg(windows)]
        negotiation,
        control_rx,
        clock,
        asynchronous,
        #[cfg(feature = "bench-synthetic-input")]
        bench_cursor_rx,
    } = inputs;
    #[cfg(windows)]
    let mut capture_stream = capture_stream;
    #[cfg(windows)]
    let mut timer = timer::RecordingTimer::new(timer::WindowsTimer);
    #[cfg(windows)]
    let mut gpu_metrics = gpu::Metrics::default();
    #[cfg(feature = "bench-pipeline-timing")]
    let pixel_start = snow_capture::pixel_counters::snapshot();
    // Synthetic cursor positions replace the capture-attached samples so the
    // trail and cursor overlays follow the benchmark's sweep, not the
    // physical pointer (`bench-synthetic-input` builds only).
    #[cfg(feature = "bench-synthetic-input")]
    let bench_cursor = bench_cursor_rx.is_some();
    #[cfg(not(feature = "bench-synthetic-input"))]
    let bench_cursor = false;
    #[cfg(feature = "bench-synthetic-input")]
    let bench_cursor_shape = bench_cursor.then(synthetic_arrow_cursor_shape);
    let clock_controller = clock.controller();
    if align_capture {
        capture_stream.set_pacing_origin(Some(clock.started_at()));
    }
    // Initialization can take time; keys used before the worker is ready are not recording input.
    let mut keyboard_since = Instant::now();
    let mut keyboard_generation = 0;
    let mut mouse_generation = 0;
    let mut paused = false;
    let mut stopping = false;
    let mut canceled = false;
    let mut input_end = None;
    let mut dropped_capture_frames = 0u64;
    let mut capture_backend = String::new();
    #[cfg(feature = "bench-pipeline-timing")]
    let mut output_instants = BTreeMap::new();
    let mut captures = CaptureInbox {
        #[cfg(any(test, feature = "bench-synthetic-input"))]
        track_damage: compositor.partial,
        ..Default::default()
    };
    let mut cursors = CursorInbox::default();
    let mut latest_cursor = None;
    let mut latest_frame = None;
    let mut fresh_since = clock.started_at();
    let mut schedule = crate::output_schedule::OutputSchedule::new(config.output_fps);
    let mut refresh = FrameRefresh::default();
    #[cfg(feature = "bench-stage-timing")]
    let mut capture_stage_timings = StageHistogram::default();
    #[cfg(feature = "bench-pipeline-timing")]
    let mut pipeline_timings = PipelineTimings::default();
    #[cfg(feature = "bench-pipeline-timing")]
    pipeline_timings.begin();

    while !stopping && !canceled {
        if let Some((at, cancel)) = direct_termination(&cancellation, &stop_boundary) {
            input_end = Some(at);
            canceled = cancel;
            break;
        }
        #[cfg(windows)]
        gpu_metrics.sample(gpu_compositor.as_ref());
        #[cfg(windows)]
        let mut gpu_failure: Option<String> = None;
        while let Ok(command) = control_rx.try_recv() {
            match command {
                ControlCommand::DiagnosticDisconnectGpuCapture =>
                {
                    #[cfg(windows)]
                    if gpu_compositor.is_some() {
                        capture_stream.stop();
                    }
                }
                #[cfg(all(windows, any(test, feature = "bench-synthetic-input")))]
                ControlCommand::InjectGpuFailure(stage) => {
                    if let Some(compositor) = gpu_compositor.as_mut() {
                        use snow_recording_export::streaming::GpuFailureStage;
                        match stage {
                            GpuFailureStage::CaptureDisconnected => capture_stream.stop(),
                            GpuFailureStage::Capture => {
                                gpu_failure = Some("injected GPU capture failure".to_owned())
                            }
                            GpuFailureStage::Composition => compositor.inject_failure = true,
                            stage => encoder.inject_gpu_failure(stage),
                        }
                    }
                }
                ControlCommand::Pause(at) if !paused => {
                    captures.clear();
                    cursors.frames.clear();
                    latest_cursor = None;
                    latest_frame = None;
                    compositor.background_key = None;
                    compositor.input_effects.clicks.clear();
                    compositor.reset_mouse_position();
                    if let Some(mouse) = &mouse_positions {
                        mouse.reset(None);
                    }
                    refresh = FrameRefresh::default();
                    capture_stream.pause();
                    reset_keyboard(
                        keyboard_input.as_ref(),
                        &mut compositor,
                        clock.active_elapsed_ms(at),
                    );
                    encoder.pause()?;
                    paused = true;
                }
                ControlCommand::Resume(at) if paused => {
                    if align_capture {
                        capture_stream
                            .set_pacing_origin(at.checked_sub(clock.active_elapsed_duration(at)));
                    }
                    keyboard_since = at;
                    fresh_since = at;
                    captures.clear();
                    cursors.frames.clear();
                    latest_cursor = None;
                    latest_frame = None;
                    compositor.background_key = None;
                    if let Some(mouse) = &mouse_positions {
                        mouse.reset(Some(at));
                    }
                    reset_keyboard(
                        keyboard_input.as_ref(),
                        &mut compositor,
                        clock.active_elapsed_ms(at),
                    );
                    encoder.resume()?;
                    capture_stream.resume();
                    paused = false;
                }
                ControlCommand::Stop(at) => {
                    input_end = Some(at);
                    stopping = true;
                }
                ControlCommand::Cancel => {
                    input_end = Some(Instant::now());
                    canceled = true;
                }
                ControlCommand::Pause(_) | ControlCommand::Resume(_) => {}
            }
        }
        if mouse_hook.generation() != mouse_generation {
            mouse_generation = mouse_hook.generation();
            while click_rx.try_recv().is_ok() {}
            reset_keyboard(
                keyboard_input.as_ref(),
                &mut compositor,
                clock.active_elapsed_ms(Instant::now()),
            );
        }
        drain_click_observations(
            &click_rx,
            &clock,
            paused,
            fresh_since,
            input_end,
            &mut compositor,
        );
        #[cfg(feature = "bench-synthetic-input")]
        if let (Some(receiver), Some(shape)) =
            (bench_cursor_rx.as_ref(), bench_cursor_shape.as_ref())
            && !paused
        {
            while let Ok((at, x, y)) = receiver.try_recv() {
                cursors.push(
                    at,
                    AttachedCursorSample {
                        x,
                        y,
                        visible: true,
                        shape: CursorShapeState::Embedded(shape.clone()),
                    },
                );
            }
        }
        if let (Some(input), Some(style)) = (keyboard_input.as_ref(), config.keyboard.as_ref()) {
            let generation = input.generation.load(Ordering::Acquire);
            if keyboard_generation != generation {
                compositor.keyboard_filter.reset();
                compositor.input_effects.pending_keys.clear();
                if let Some(keyboard) = compositor.input_effects.keyboard.as_mut() {
                    keyboard
                        .model
                        .reset(clock.active_elapsed_ms(Instant::now()));
                }
                keyboard_generation = generation;
            }
            while let Ok(event) = input.receiver.try_recv() {
                if paused
                    || event.at < keyboard_since
                    || event.generation != generation
                    || input_end.is_some_and(|end| event.at > end)
                {
                    continue;
                }
                if compositor.input_effects.pending_keys.len() == 256 {
                    reset_keyboard(
                        Some(input),
                        &mut compositor,
                        clock.active_elapsed_ms(Instant::now()),
                    );
                    break;
                }
                compositor.key_event(
                    config.keyboard_filter,
                    event.event(clock.active_elapsed_ms(event.at), style),
                );
            }
        }
        if !stopping
            && !canceled
            && let Err(error) = encoder.tick()
        {
            return Err(encoder.preserve_failure(error));
        }
        #[cfg(windows)]
        if !canceled
            && gpu_compositor.is_some()
            && let Err(error) = encoder.poll_gpu_packets()
        {
            gpu_failure = Some(error.to_string());
        }
        if stopping || canceled {
            #[cfg(windows)]
            if !canceled && let Some(reason) = gpu_failure {
                encoder.recover_to_software(&reason)?;
                gpu_metrics.sample(gpu_compositor.as_ref());
                gpu_compositor.take();
                fallback_reason = Some(reason);
            }
            break;
        }
        // Control commands and GPU fallback can change the next wait's requirements.
        #[cfg(windows)]
        timer.before_wait(
            &config,
            paused,
            matches!(capture_stream, DirectCapture::Gpu(_)),
        );
        let elapsed = clock.active_elapsed_duration(Instant::now());
        let wait = if paused {
            Duration::from_millis(10)
        } else {
            schedule.wait(elapsed)
        };
        let first = match capture_stream.recv_timeout(wait) {
            Ok(event) => Some(event),
            Err(snow_core::error::RecvTimeoutError::Timeout) => None,
            Err(snow_core::error::RecvTimeoutError::Disconnected) => {
                #[cfg(windows)]
                if gpu_compositor.is_some() {
                    gpu_failure = Some("GPU capture worker disconnected".into());
                } else {
                    stopping = true;
                }
                #[cfg(not(windows))]
                {
                    stopping = true;
                }
                None
            }
        };
        for event in first
            .into_iter()
            .chain(std::iter::from_fn(|| capture_stream.try_recv().ok()))
        {
            match event {
                DirectCaptureEvent::Frame(frame) => {
                    capture_backend = frame.metadata().backend_kind().as_str().to_owned();
                    #[cfg(feature = "bench-stage-timing")]
                    for stage in frame.metadata().stage_timings() {
                        capture_stage_timings.record(stage.name, stage.duration);
                    }
                    let received = Instant::now();
                    #[cfg(feature = "bench-pipeline-timing")]
                    pipeline_timings.observe_capture(frame.metadata(), received);
                    if !paused
                        && frame
                            .metadata()
                            .observation_started_at()
                            .unwrap_or_else(|| frame.instant())
                            >= fresh_since
                        && clock.is_active_at(
                            frame
                                .metadata()
                                .observation_started_at()
                                .unwrap_or_else(|| frame.instant()),
                        )
                    {
                        if let Some(cursor) = frame
                            .metadata()
                            .cursor()
                            .filter(|_| !bench_cursor && !config.follow_mouse)
                        {
                            cursors.push(
                                frame.metadata().queued_at().unwrap_or(received),
                                cursor.clone(),
                            );
                        }
                        captures.push(frame, received);
                    }
                }
                DirectCaptureEvent::FramesDropped { count, .. } => {
                    dropped_capture_frames += u64::from(count)
                }
                DirectCaptureEvent::Error(error) => {
                    #[cfg(windows)]
                    if gpu_compositor.is_some() && error.allows_backend_fallback() {
                        gpu_failure = Some(error.to_string());
                        break;
                    }
                    return Err(encoder.preserve_failure(ScreenRecorderError::Capture(error)));
                }
                DirectCaptureEvent::StreamEnded => {
                    #[cfg(windows)]
                    if gpu_compositor.is_some() {
                        gpu_failure = Some("GPU capture stream ended unexpectedly".into());
                        break;
                    }
                    stopping = true;
                }
                _ => {}
            }
        }
        #[cfg(windows)]
        if let Some(reason) = gpu_failure {
            captures.clear();
            cursors.frames.clear();
            latest_frame = None;
            capture_stream.stop();
            dropped_capture_frames += capture_stream.gpu_dropped_frames();
            encoder.recover_to_software(&reason)?;
            gpu_metrics.sample(gpu_compositor.as_ref());
            gpu_compositor.take();
            capture_stream = DirectCapture::cpu(&config, include_cursor, compositor.follow)
                .map_err(|error| encoder.preserve_failure(error))?;
            if paused {
                capture_stream.pause();
            }
            if align_capture {
                capture_stream.set_pacing_origin(
                    Instant::now().checked_sub(clock.active_elapsed_duration(Instant::now())),
                );
            }
            fallback_reason = Some(reason);
            fresh_since = Instant::now();
            compositor.reset_mouse_position();
            if let Some(mouse) = &mouse_positions {
                mouse.reset((!paused).then_some(fresh_since));
            }
            continue;
        }
        if let Some((at, cancel)) = direct_termination(&cancellation, &stop_boundary) {
            input_end = Some(at);
            canceled = cancel;
            break;
        }
        if paused || stopping {
            continue;
        }
        let Some(slot) = schedule.poll(clock.active_elapsed_duration(Instant::now())) else {
            continue;
        };
        let new_frame = captures.select(&clock, slot.at);
        let mut changed = false;
        if let Some(cursor) = cursors.select(&clock, slot.at) {
            changed = (config.show_cursor || config.mouse_trail_rgba[3] != 0)
                && latest_cursor.as_ref() != Some(&cursor);
            latest_cursor = Some(cursor);
        }
        if let Some(mouse) = &mouse_positions
            && let Some(frame) = latest_frame
                .as_ref()
                .or_else(|| new_frame.as_ref().map(|(frame, _)| frame))
        {
            let (desktop, source_size) = compositor.pointer_viewport.unwrap_or_else(|| {
                let desktop = frame.metadata().capture_transform().map_or_else(
                    || config.region.desktop_rect(),
                    |transform| transform.source,
                );
                (desktop, frame.dimensions())
            });
            compositor.input_effects.set_desktop_view(
                PointerViewport {
                    desktop,
                    content: pointer_rect(source_size),
                },
                source_size,
                compositor.content.dimensions(),
            );
            for sample in mouse.take_through(&clock, slot.at, None) {
                changed |= compositor.observe_mouse_position(&config, sample);
            }
        }
        if let Some((frame, _received)) = new_frame {
            changed |= latest_frame.as_ref().is_none_or(|previous: &DirectFrame| {
                !frame.metadata().is_duplicate()
                    || previous.metadata().content_generation()
                        != frame.metadata().content_generation()
            });
            if config.follow_mouse {
                changed |=
                    admit_follow_cursor(&config, &mut latest_cursor, frame.metadata().cursor());
                changed |= compositor.update_pointer_viewport(
                    &config,
                    frame.metadata().capture_transform(),
                    frame.dimensions(),
                )?;
            }
            latest_frame = Some(frame);
        }
        #[cfg(feature = "bench-compositor-timing")]
        let mut webcam_only = false;
        if let Some(webcam) = &config.webcam {
            #[cfg(feature = "bench-compositor-timing")]
            let started = Instant::now();
            let snapshot = webcam.source.recording_snapshot(&clock, slot.at);
            let updated = compositor.webcam.prepare(
                snapshot.frame.as_deref(),
                webcam.style,
                compositor.output_size,
            );
            #[cfg(feature = "bench-compositor-timing")]
            if updated {
                compositor
                    .timings
                    .record("compose.webcam_prepare", started.elapsed());
                webcam_only = !changed && !refresh.pending;
            }
            changed |= updated;
        }
        let timestamp_ms = slot.at.as_millis() as u64;
        let active = compositor.has_active_animation(&config, timestamp_ms);
        if encoder.needs_video_frame(refresh.needed(changed, active))
            && let Some(frame) = latest_frame.as_ref()
        {
            #[cfg(any(feature = "bench-pipeline-timing", feature = "bench-compositor-timing"))]
            let compose_started = Instant::now();
            #[cfg(any(test, feature = "bench-synthetic-input"))]
            std::mem::swap(&mut compositor.damage, &mut captures.damage);
            let submitted = refresh.try_submit(active, || {
                match frame {
                    DirectFrame::Cpu(frame) => {
                        let rgba = compositor.compose_with_cursor(
                            &config,
                            frame,
                            timestamp_ms,
                            latest_cursor.as_ref(),
                        )?;
                        let recycled = encoder.push_owned_rgba_frame_at_pts(
                            slot.pts,
                            VideoBuffer {
                                pixels: rgba,
                                history: compositor.output_history.take(),
                            },
                        )?;
                        compositor.rgba = recycled.pixels;
                        compositor.buffer_history = recycled.history;
                    }
                    #[cfg(windows)]
                    DirectFrame::Gpu(frame) => {
                        let Some(surface) = encoder.allocate_gpu_frame()? else {
                            dropped_capture_frames += 1;
                            return Ok(false);
                        };
                        gpu_compositor
                            .as_mut()
                            .ok_or_else(|| {
                                ScreenRecorderError::Encode("GPU compositor is unavailable".into())
                            })?
                            .compose(
                                &mut compositor,
                                &config,
                                frame,
                                timestamp_ms,
                                latest_cursor.as_ref(),
                                &surface,
                            )?;
                        encoder.push_gpu_frame_at_pts(slot.pts, surface)?;
                    }
                };
                Ok(true)
            });
            #[cfg(any(test, feature = "bench-synthetic-input"))]
            std::mem::swap(&mut compositor.damage, &mut captures.damage);
            match submitted {
                Ok(true) => {}
                Ok(false) => continue,
                Err(error) => {
                    #[cfg(windows)]
                    if gpu_compositor.is_some() {
                        let reason = error.to_string();
                        captures.clear();
                        cursors.frames.clear();
                        latest_frame = None;
                        capture_stream.stop();
                        dropped_capture_frames += capture_stream.gpu_dropped_frames();
                        encoder.recover_to_software(&reason)?;
                        gpu_metrics.sample(gpu_compositor.as_ref());
                        gpu_compositor.take();
                        capture_stream =
                            DirectCapture::cpu(&config, include_cursor, compositor.follow)
                                .map_err(|error| encoder.preserve_failure(error))?;
                        if align_capture {
                            capture_stream.set_pacing_origin(
                                Instant::now()
                                    .checked_sub(clock.active_elapsed_duration(Instant::now())),
                            );
                        }
                        fallback_reason = Some(reason);
                        fresh_since = Instant::now();
                        compositor.reset_mouse_position();
                        if let Some(mouse) = &mouse_positions {
                            mouse.reset(Some(fresh_since));
                        }
                        continue;
                    }
                    return Err(encoder.preserve_failure(error));
                }
            }
            #[cfg(feature = "bench-compositor-timing")]
            if webcam_only && !active {
                compositor
                    .timings
                    .record("compose.webcam_only_submit", compose_started.elapsed());
            }
            #[cfg(feature = "bench-pipeline-timing")]
            let composed = Instant::now();
            #[cfg(feature = "bench-pipeline-timing")]
            output_instants.insert(slot.pts as i64, frame.instant());
            #[cfg(feature = "bench-pipeline-timing")]
            {
                pipeline_timings
                    .compositions
                    .push((slot.pts, compose_started, composed));
                pipeline_timings.observe_frame(
                    frame.instant(),
                    compose_started,
                    composed,
                    Instant::now(),
                );
                pipeline_timings.output_sources.push((
                    slot.pts,
                    frame.metadata().sequence(),
                    frame
                        .metadata()
                        .content_generation()
                        .unwrap_or(frame.metadata().sequence()),
                    clock
                        .active_elapsed_duration(frame.instant())
                        .as_nanos()
                        .min(u128::from(u64::MAX)) as u64,
                ));
                if !changed {
                    pipeline_timings.synthetic_overlay_frames += 1;
                }
            }
            capture_viewport.publish(
                frame.metadata().capture_transform(),
                frame.metadata().follow_sample(),
            );
        }
    }

    // Stop observation before potentially expensive encoder draining/finalization.
    #[cfg(windows)]
    drop(timer);
    if let Some(mouse) = &mut mouse_positions {
        mouse.stop();
    }
    webcam_capture.stop();
    #[cfg(feature = "bench-stage-timing")]
    if let Some(webcam) = &config.webcam {
        for sample in webcam.source.take_timings() {
            if let Some(copy) = sample.native_copy {
                capture_stage_timings.record("webcam.native_copy", copy);
            }
            capture_stage_timings.record("webcam.resize", sample.resize);
        }
    }
    drop(keyboard_input.take());
    if canceled {
        capture_stream.stop();
        return Err(ScreenRecorderError::ExportCanceled);
    }

    let final_at = input_end.unwrap_or_else(Instant::now);
    let endpoint = schedule.endpoint(clock.active_elapsed_duration(final_at));
    clock_controller.mark_pause(final_at);
    let stream_stats = capture_stream.stats().snapshot();
    // Captures after the accepted stop boundary must not extend the recording.
    #[cfg(windows)]
    {
        dropped_capture_frames += capture_stream.gpu_dropped_frames();
    }
    #[cfg(windows)]
    gpu_metrics.sample(gpu_compositor.as_ref());
    for event in capture_stream.stop_and_drain() {
        if let DirectCaptureEvent::Error(error) = event {
            #[cfg(windows)]
            if gpu_compositor.is_some() {
                let reason = format!("capture at stop: {error}");
                encoder.recover_to_software(&reason)?;
                fallback_reason = Some(reason);
                gpu_compositor.take();
                captures.clear();
                latest_frame.take();
                continue;
            }
            return Err(encoder.preserve_failure(ScreenRecorderError::Capture(error)));
        }
    }
    let audio_frames_dropped = 0;
    let duration_ms = clock
        .active_elapsed_duration(final_at)
        .as_nanos()
        .div_ceil(1_000_000)
        .max(1)
        .min(u128::from(u64::MAX)) as u64;
    let report = encoder.finish_at_duration_ms(endpoint, duration_ms, final_at, cancellation)?;
    #[cfg(windows)]
    let report = {
        let mut report = report;
        negotiation.apply(&mut report);
        report
    };
    clock_controller.finalize(final_at);
    #[cfg(feature = "bench-pipeline-timing")]
    let report = {
        let mut report = report;
        let mut observed_packets = std::collections::BTreeSet::new();
        for (pts, packet_at) in &report.timings.packets {
            if observed_packets.insert(*pts)
                && let Some(source_at) = output_instants.get(pts)
            {
                let latency = packet_at.saturating_duration_since(*source_at);
                pipeline_timings.packet_latencies.push((*pts, latency));
                report
                    .timings
                    .stages
                    .entry("pipeline.capture_to_packet")
                    .or_default()
                    .push(latency);
            }
        }
        report
    };
    let mut report = report_from_encoder(
        report,
        dropped_capture_frames,
        audio_frames_dropped,
        #[cfg(feature = "bench-stage-timing")]
        Some(std::mem::take(&mut capture_stage_timings)),
        #[cfg(feature = "bench-compositor-timing")]
        Some(compositor.timings.clone()),
        #[cfg(feature = "bench-pipeline-timing")]
        Some(pipeline_timings.stats(&stream_stats)),
    );
    #[cfg(windows)]
    {
        report.selected_pipeline = if report.recovery_count > 0 {
            "d3d11_to_software"
        } else if gpu_compositor.is_some() {
            "d3d11"
        } else if report.used_hardware_video_encoder {
            "cpu_to_hardware"
        } else {
            "software"
        }
        .into();
        report.fallback_reason = fallback_reason.or(report.fallback_reason);
        report.fallback_stage = report.fallback_stage.or_else(|| {
            report.fallback_reason.as_deref().map(|reason| {
                if reason.contains("stop") || reason.contains("Stop") {
                    "stop"
                } else if reason.contains("composition") || reason.contains("VideoProcessor") {
                    "composition"
                } else if reason.contains("packet") || reason.contains("Drain") {
                    "encoder_drain"
                } else if reason.contains("submission") || reason.contains("Submission") {
                    "encoder_submission"
                } else {
                    "capture"
                }
                .into()
            })
        });
        report.gpu_memory_bytes = gpu_metrics.memory_bytes;
        report.overlay_upload_bytes = gpu_metrics.overlay_bytes;
    }
    #[cfg(feature = "bench-pipeline-timing")]
    {
        report.pixel_counters = snow_capture::pixel_counters::snapshot().since(pixel_start);
    }
    report.asynchronous = asynchronous;
    report.follow_mouse = config.follow_mouse;
    report.follow_prepare_requests = stream_stats.follow_prepare_requests;
    report.follow_monitor_switches = stream_stats.follow_monitor_switches;
    report.follow_preparation_failures = stream_stats.follow_preparation_failures;
    report.follow_peak_sources = stream_stats.follow_peak_sources;
    report.follow_prepare_latency_max = stream_stats.follow_prepare_latency_max;
    #[cfg(any(test, feature = "bench-synthetic-input"))]
    {
        report.partial_composition = compositor.partial;
    }
    report.restoration_only = compositor.restoration_only;
    report.direct_output = compositor.direct_output;
    report.cursor_attachment_requested = include_cursor;
    report.capture_backend = capture_backend;
    report.resize_threads = compositor.effective_resize_threads;
    report.aligned_capture = align_capture;
    report.superseded_capture_frames = captures.superseded;
    report.missed_output_slots = schedule.missed_slots;
    Ok(report)
}

fn admit_follow_cursor(
    config: &DirectRecordingConfig,
    latest: &mut Option<AttachedCursorSample>,
    captured: Option<&AttachedCursorSample>,
) -> bool {
    let changed =
        (config.show_cursor || config.mouse_trail_rgba[3] != 0) && latest.as_ref() != captured;
    *latest = captured.cloned();
    changed
}

fn report_from_encoder(
    report: StreamingEncoderReport,
    dropped_capture_frames: u64,
    audio_frames_dropped: u64,
    #[cfg(feature = "bench-stage-timing")] capture_stage_timings: Option<StageHistogram>,
    #[cfg(feature = "bench-compositor-timing")] compositor_timings: Option<StageHistogram>,
    #[cfg(feature = "bench-pipeline-timing")] pipeline: Option<CapturePipelineStats>,
) -> DirectRecordingReport {
    DirectRecordingReport {
        playback_source: report.playback_source,
        follow_mouse: false,
        follow_prepare_requests: 0,
        follow_monitor_switches: 0,
        follow_preparation_failures: 0,
        follow_peak_sources: 0,
        follow_prepare_latency_max: Duration::ZERO,
        #[cfg(feature = "bench-pipeline-timing")]
        pixel_counters: Default::default(),
        gpu_memory_bytes: 0,
        recovery_count: report.recovery_count,
        adapter: report.startup.adapter,
        selected_pipeline: "software".into(),
        fallback_reason: report.startup.fallback_reason.or(report.recovery_reason),
        fallback_stage: report.startup.fallback_stage,
        encoder_attempts: report.startup.encoder_attempts,
        abandoned_video_frames: report.abandoned_frames,
        overlay_upload_bytes: 0,
        direct_output: false,
        partial_composition: false,
        restoration_only: false,
        cursor_attachment_requested: true,
        #[cfg(feature = "bench-pipeline-timing")]
        encoder_timings: report.timings,
        encoded_frames: report.encoded_frames,
        superseded_capture_frames: 0,
        missed_output_slots: 0,
        coalesced_frames: report.coalesced_frames,
        dropped_capture_frames,
        video_encoder: report.video_encoder,
        requested_video_encoder: report.requested_video_encoder,
        pixel_format: report.pixel_format,
        conversion_threads: report.conversion_threads,
        conversion_backend: report.conversion_backend,
        effective_conversion_threads: report.effective_conversion_threads,
        queued_video_replacements: report.queued_video_replacements,
        asynchronous: false,
        effective_encode_threads: report.effective_encode_threads,
        hardware_fallback: report.hardware_fallback,
        capture_backend: String::new(),
        resize_threads: 1,
        aligned_capture: false,
        used_hardware_video_encoder: report.used_hardware_video_encoder,
        encoded_audio_frames: report.encoded_audio_frames,
        inserted_silence_frames: report.inserted_silence_frames,
        dropped_audio_frames: report
            .dropped_audio_frames
            .saturating_add(audio_frames_dropped),
        #[cfg(feature = "bench-stage-timing")]
        capture_stage_timings,
        #[cfg(feature = "bench-compositor-timing")]
        compositor_timings,
        #[cfg(feature = "bench-pipeline-timing")]
        pipeline,
    }
}

fn start_optional_audio_stream(
    config: &DirectRecordingConfig,
    controls: AudioControlHandle,
    stop_boundary: &Arc<OnceLock<Instant>>,
    cancellation: &CancellationToken,
) -> Option<AudioStreamHandle> {
    if config.format != ExportFormat::Mp4
        || (!config.enable_system_audio && !config.enable_microphone)
    {
        return None;
    }
    let mut stream_config = config.audio_stream_config(cancellation);
    stream_config.system.required = false;
    stream_config.system.output_format = AudioFormat::new(AUDIO_SAMPLE_RATE, AUDIO_CHANNELS);
    stream_config.system.packet_duration = Duration::from_millis(AUDIO_SLOT_MS);
    stream_config.microphone.required = false;
    stream_config.microphone.output_format = AudioFormat::new(AUDIO_SAMPLE_RATE, AUDIO_CHANNELS);
    stream_config.microphone.packet_duration = Duration::from_millis(AUDIO_SLOT_MS);
    stream_config.event_buffer_depth = 64;
    stream_config.recording_stop = Some(stop_boundary.clone());
    match AudioSession::new()
        .and_then(|session| session.start_streaming_with_controls(stream_config, controls.clone()))
    {
        Ok(stream) => Some(stream),
        Err(snow_audio_recorder::AudioError::Canceled) => {
            controls.mark_stopped();
            None
        }
        Err(error) => {
            let status = if matches!(error, snow_audio_recorder::AudioError::AccessDenied) {
                AudioSourceStatus::PermissionDenied
            } else {
                AudioSourceStatus::Unavailable
            };
            if config.enable_system_audio {
                controls.set_source_status(AudioSourceKind::System, status);
            }
            if config.enable_microphone {
                controls.set_source_status(AudioSourceKind::Microphone, status);
            }
            None
        }
    }
}

#[derive(Default)]
struct AudioMixSlot {
    system: Option<Vec<i16>>,
    microphone: Option<Vec<i16>>,
}

impl AudioMixSlot {
    fn into_mixed(self) -> Option<Vec<i16>> {
        match (self.system, self.microphone) {
            (Some(mut system), Some(microphone)) => {
                for (sample, other) in system.iter_mut().zip(microphone) {
                    *sample = sample.saturating_add(other);
                }
                Some(system)
            }
            (system, microphone) => system.or(microphone),
        }
    }
}

#[derive(Default)]
struct LiveAudioTrack {
    timeline: PcmTimeline,
    written_until: u64,
}

pub(crate) struct LiveAudioMixer {
    enabled_system: bool,
    enabled_microphone: bool,
    next_slot: u64,
    slots: BTreeMap<u64, AudioMixSlot>,
    dropped_frames: u64,
    system: LiveAudioTrack,
    microphone: LiveAudioTrack,
    active_spans: Vec<ActivePcmSpan>,
    corrected_samples: Vec<i16>,
}

impl LiveAudioMixer {
    pub(crate) fn new(enabled_system: bool, enabled_microphone: bool) -> Self {
        Self {
            enabled_system,
            enabled_microphone,
            next_slot: 0,
            slots: BTreeMap::new(),
            dropped_frames: 0,
            system: LiveAudioTrack::default(),
            microphone: LiveAudioTrack::default(),
            active_spans: Vec::new(),
            corrected_samples: Vec::new(),
        }
    }

    pub(crate) fn reset_alignment(&mut self, source: Option<AudioSourceKind>) {
        if source.is_none_or(|source| source == AudioSourceKind::System) {
            self.system.timeline.reset();
        }
        if source.is_none_or(|source| source == AudioSourceKind::Microphone) {
            self.microphone.timeline.reset();
        }
    }

    fn insert_packet(&mut self, packet: AudioPacket, clock: &RecordingClock) {
        self.insert_packet_at(packet, clock, Instant::now());
    }

    fn insert_packet_at(&mut self, packet: AudioPacket, clock: &RecordingClock, now: Instant) {
        if packet.frames == 0
            || packet.format != AudioFormat::new(AUDIO_SAMPLE_RATE, AUDIO_CHANNELS)
            || packet.data.len() != packet.frames as usize * usize::from(AUDIO_CHANNELS)
        {
            return;
        }
        let enabled = match packet.source {
            AudioSourceKind::System => self.enabled_system,
            AudioSourceKind::Microphone => self.enabled_microphone,
        };
        if !enabled {
            return;
        }
        let Some(started_at) = packet.start_capture_time() else {
            return;
        };
        admit_active_pcm(
            clock,
            started_at,
            u64::from(packet.frames),
            AUDIO_SAMPLE_RATE,
            &mut self.active_spans,
        );
        if self.active_spans.is_empty() {
            self.reset_alignment(Some(packet.source));
            return;
        }
        let writable = self.writable_audio_frames(clock.active_elapsed_duration(now));
        let mut scratch = std::mem::take(&mut self.corrected_samples);
        for index in 0..self.active_spans.len() {
            let span = self.active_spans[index];
            let timeline = match packet.source {
                AudioSourceKind::System => &mut self.system.timeline,
                AudioSourceKind::Microphone => &mut self.microphone.timeline,
            };
            let placement = timeline.place(&packet, span, &writable);
            self.insert_samples(
                packet.source,
                placement.start_frame,
                placement.samples(&packet, &mut scratch),
                &writable,
            );
        }
        self.corrected_samples = scratch;
    }

    fn writable_audio_frames(&self, active_elapsed: Duration) -> Range<u64> {
        // The recording worker drains captured audio before emitting it. Overlay rendering
        // or video encoding can stall that worker, leaving next_slot behind valid queued
        // packets. Bound future timestamps against the recording clock, not encoder progress.
        let maximum_slot = (duration_to_frames_round(active_elapsed, AUDIO_SAMPLE_RATE)
            / AUDIO_SLOT_FRAMES)
            .saturating_add(AUDIO_FUTURE_TOLERANCE_MS.div_ceil(AUDIO_SLOT_MS))
            .saturating_add(2);
        self.next_slot.saturating_mul(AUDIO_SLOT_FRAMES)
            ..maximum_slot
                .saturating_add(1)
                .saturating_mul(AUDIO_SLOT_FRAMES)
    }

    fn insert_samples(
        &mut self,
        source: AudioSourceKind,
        start_frame: u64,
        data: &[i16],
        writable: &Range<u64>,
    ) {
        let channels = usize::from(AUDIO_CHANNELS);
        let frames = (data.len() / channels) as u64;
        let track = match source {
            AudioSourceKind::System => &mut self.system,
            AudioSourceKind::Microphone => &mut self.microphone,
        };
        // Re-anchoring can place a packet over queued PCM. Preserve the
        // previously accepted samples, including slots the encoder hasn't read.
        let mut frame = start_frame.max(writable.start).max(track.written_until);
        let end = start_frame.saturating_add(frames).min(writable.end);
        let accepted = end.saturating_sub(frame);
        self.dropped_frames = self.dropped_frames.saturating_add(frames - accepted);
        if accepted == 0 {
            return;
        }
        track.written_until = end;

        while frame < end {
            let slot_index = frame / AUDIO_SLOT_FRAMES;
            let frame_in_slot = frame % AUDIO_SLOT_FRAMES;
            let take = (AUDIO_SLOT_FRAMES - frame_in_slot).min(end - frame);
            let slot_samples = AUDIO_SLOT_FRAMES as usize * channels;
            let source_offset = (frame - start_frame) as usize * channels;
            let destination_offset = frame_in_slot as usize * channels;
            let sample_count = take as usize * channels;
            let slot = self.slots.entry(slot_index).or_default();
            let destination = match source {
                AudioSourceKind::System => slot.system.get_or_insert_with(|| vec![0; slot_samples]),
                AudioSourceKind::Microphone => {
                    slot.microphone.get_or_insert_with(|| vec![0; slot_samples])
                }
            };
            destination[destination_offset..destination_offset + sample_count]
                .copy_from_slice(&data[source_offset..source_offset + sample_count]);
            frame += take;
        }
    }

    fn ready_through(&self, now_frame: u64) -> u64 {
        // Each track accepts samples in order. A complete slot can be committed
        // immediately. A missing source can hold it only until the delivery deadline.
        let mut complete = now_frame;
        if self.enabled_system {
            complete = complete.min(self.system.written_until);
        }
        if self.enabled_microphone {
            complete = complete.min(self.microphone.written_until);
        }
        let max_wait = duration_to_frames_round(
            snow_audio_recorder::MAX_AUDIO_DELIVERY_DELAY,
            AUDIO_SAMPLE_RATE,
        );
        complete.max(now_frame.saturating_sub(max_wait))
    }

    pub(crate) fn emit_ready(
        &mut self,
        active_elapsed: Duration,
        flush: bool,
        encoder: &mut StreamingEncoder,
    ) -> Result<()> {
        let mixed = encoder.has_audio_track("mixed");
        self.emit_ready_with(active_elapsed, flush, mixed, |id, timestamp, samples| {
            encoder
                .push_audio_track_pcm_i16(id, timestamp, samples)
                .map_err(Into::into)
        })
    }

    fn emit_ready_with(
        &mut self,
        active_elapsed: Duration,
        flush: bool,
        mixed: bool,
        mut emit: impl FnMut(&str, u64, &[i16]) -> Result<()>,
    ) -> Result<()> {
        let active_frame = duration_to_frames_round(active_elapsed, AUDIO_SAMPLE_RATE);
        let release_frame = if flush {
            active_frame
        } else {
            self.ready_through(active_frame)
        };
        loop {
            let slot_start = self.next_slot.saturating_mul(AUDIO_SLOT_FRAMES);
            let slot_end = slot_start.saturating_add(AUDIO_SLOT_FRAMES);
            let ready = if flush {
                slot_start < release_frame
            } else {
                slot_end <= release_frame
            };
            if !ready {
                break;
            }
            let slot_index = self.next_slot;
            let slot = self.slots.remove(&slot_index).unwrap_or_default();
            let sample_count = (if flush {
                AUDIO_SLOT_FRAMES.min(release_frame.saturating_sub(slot_start))
            } else {
                AUDIO_SLOT_FRAMES
            }) as usize
                * usize::from(AUDIO_CHANNELS);
            let timestamp_ms = slot_index.saturating_mul(AUDIO_SLOT_MS);
            let mut emit_track = |id: &str, samples: Option<Vec<i16>>| {
                let pcm = samples.as_deref().unwrap_or(&SILENT_AUDIO_SLOT);
                emit(id, timestamp_ms, &pcm[..sample_count])
            };
            if mixed {
                emit_track("mixed", slot.into_mixed())?;
            } else {
                for (id, enabled, samples) in [
                    ("system", self.enabled_system, slot.system),
                    ("microphone", self.enabled_microphone, slot.microphone),
                ] {
                    if enabled {
                        emit_track(id, samples)?;
                    }
                }
            }
            self.next_slot = self.next_slot.saturating_add(1);
        }
        Ok(())
    }
}

fn drain_audio_events(
    audio: Option<&AudioStreamHandle>,
    clock: &RecordingClock,
    mixer: Option<&mut LiveAudioMixer>,
) {
    let (Some(audio), Some(mixer)) = (audio, mixer) else {
        return;
    };
    while let Ok(event) = audio.try_recv() {
        process_audio_event(event, clock, Some(&mut *mixer));
    }
}

pub(crate) fn process_audio_event(
    event: AudioEvent,
    clock: &RecordingClock,
    mixer: Option<&mut LiveAudioMixer>,
) {
    let Some(mixer) = mixer else {
        return;
    };
    match event {
        AudioEvent::Packet(packet) => mixer.insert_packet(packet, clock),
        AudioEvent::Paused { .. } | AudioEvent::Resumed { .. } => mixer.reset_alignment(None),
        AudioEvent::SourceRestarted { source, .. } | AudioEvent::PacketDropped { source, .. } => {
            mixer.reset_alignment(Some(source))
        }
        _ => {}
    }
}

fn frame_instant(frame: &CapturedFrame) -> Instant {
    frame
        .metadata()
        .stream_timestamp()
        .map(|stamp| stamp.instant)
        .unwrap_or_else(Instant::now)
}

#[derive(Default)]
struct CaptureInbox {
    frames: crate::capture_queue::CaptureQueue<(DirectFrame, Instant, Instant)>,
    superseded: u64,
    #[cfg(any(test, feature = "bench-synthetic-input"))]
    damage: Damage,
    #[cfg(any(test, feature = "bench-synthetic-input"))]
    track_damage: bool,
}

impl CaptureInbox {
    fn clear(&mut self) {
        self.frames.clear();
        #[cfg(any(test, feature = "bench-synthetic-input"))]
        {
            self.damage = Damage::default();
        }
    }

    fn push(&mut self, frame: impl Into<DirectFrame>, received: Instant) {
        let frame = frame.into();
        let at = frame.instant();
        if let Some((frame, _, _)) = self.frames.push((frame, received, at)) {
            #[cfg(any(test, feature = "bench-synthetic-input"))]
            self.observe_damage(&frame);
            #[cfg(not(any(test, feature = "bench-synthetic-input")))]
            let _ = frame;
            self.superseded += 1;
        }
    }

    #[cfg(any(test, feature = "bench-synthetic-input"))]
    fn observe_damage(&mut self, frame: &DirectFrame) {
        if !self.track_damage {
            return;
        }
        let metadata = frame.metadata();
        self.damage.observe(
            metadata.sequence(),
            frame.dimensions(),
            metadata.is_duplicate(),
            metadata.dirty_rects(),
        );
    }

    fn select(&mut self, clock: &RecordingClock, at: Duration) -> Option<(DirectFrame, Instant)> {
        let mut selected = None;
        while let Some((frame, received, _)) = self
            .frames
            .pop_if(|(_, _, captured)| clock.active_elapsed_duration(*captured) <= at)
        {
            if selected.is_some() {
                self.superseded += 1;
            }
            #[cfg(any(test, feature = "bench-synthetic-input"))]
            self.observe_damage(&frame);
            selected = Some((frame, received));
        }
        selected
    }
}

/// Cursor observations have a later sampling time than their desktop images.
/// Keep their deadlines independent so fresh desktop pixels need not be delayed.
#[derive(Default)]
struct CursorInbox {
    frames: VecDeque<(Instant, AttachedCursorSample)>,
}
impl CursorInbox {
    fn push(&mut self, at: Instant, cursor: AttachedCursorSample) {
        if self.frames.len() == 2 {
            self.frames.pop_front();
        }
        self.frames.push_back((at, cursor));
    }
    fn select(&mut self, clock: &RecordingClock, at: Duration) -> Option<AttachedCursorSample> {
        let mut selected = None;
        while self
            .frames
            .front()
            .is_some_and(|(observed, _)| clock.active_elapsed_duration(*observed) <= at)
        {
            if let Some((observed, cursor)) = self.frames.pop_front()
                && clock.is_active_at(observed)
            {
                selected = Some(cursor);
            }
        }
        selected
    }
}

fn reset_keyboard(input: Option<&KeyboardInput>, compositor: &mut VisualCompositor, now: u64) {
    if let Some(input) = input {
        input.reset();
    }
    compositor.keyboard_filter.reset();
    compositor.input_effects.reset_keyboard(now);
}

fn drain_click_observations(
    receiver: &Receiver<MouseClickObservation>,
    clock: &RecordingClock,
    paused: bool,
    fresh_since: Instant,
    input_end: Option<Instant>,
    compositor: &mut VisualCompositor,
) {
    while let Ok(observation) = receiver.try_recv() {
        if paused
            || observation.at < fresh_since
            || input_end.is_some_and(|end| observation.at > end)
            || !clock.is_active_at(observation.at)
        {
            continue;
        }
        let enabled = compositor.effects.as_ref().is_some_and(|effects| {
            if observation.button.scroll_direction().is_some() {
                effects.record_mouse_scrolling
            } else {
                effects.record_mouse_clicks
            }
        });
        if let Some(style) = &compositor.mouse_input_style
            && enabled
        {
            let event = observation.event(
                clock.active_elapsed_ms(observation.at),
                style,
                compositor.include_mouse_modifiers,
            );
            if compositor.input_effects.pending_keys.len()
                == snow_recording_effects::state::MAX_PENDING_KEYS
            {
                compositor.keyboard_filter.reset();
            }
            compositor.input_effects.queue_key(event);
        }
        if !observation.down || !observation.button.has_ring() {
            continue;
        }
        let (x, y) = compositor.project_mouse_observation((observation.x, observation.y));
        compositor.input_effects.click(RenderClick {
            timestamp_ms: clock.active_elapsed_ms(observation.at),
            x,
            y,
            button: observation.button,
        });
    }
}

fn open_resize_pool(threads: usize) -> Result<rayon::ThreadPool> {
    rayon::ThreadPoolBuilder::new()
        .start_handler(|_| snow_core::qos::apply_current_thread())
        .num_threads(threads)
        .build()
        .map_err(|error| ScreenRecorderError::Encode(format!("resize pool: {error}")))
}

// Lack of an optional worker must not prevent serial recording. Report a
// failure when a caller explicitly asked for that pool.
fn initial_resize_pool(
    threads: u8,
    explicit: bool,
    open: impl FnOnce(usize) -> Result<rayon::ThreadPool>,
) -> Result<Option<rayon::ThreadPool>> {
    if threads < 2 {
        return Ok(None);
    }
    match open(usize::from(threads)) {
        Ok(pool) => Ok(Some(pool)),
        Err(error) if explicit => Err(error),
        Err(_) => Ok(None),
    }
}

fn update_wgc_resize_pool(
    last_backend: &mut CaptureBackendKind,
    backend: CaptureBackendKind,
    pool: &mut rayon::ThreadPool,
    open: impl FnOnce(usize) -> Result<rayon::ThreadPool>,
) {
    if *last_backend == backend {
        return;
    }
    if !matches!(
        backend,
        CaptureBackendKind::WindowsGraphicsCapture | CaptureBackendKind::DxgiDuplication
    ) {
        return;
    }
    let workers = ResizePolicy::FollowBackend(backend).workers();
    // Try once per backend change. The current pool can resize either source.
    *last_backend = backend;
    if pool.current_num_threads() != workers
        && let Ok(replacement) = open(workers)
    {
        *pool = replacement;
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum ResizePolicy {
    DxgiOnly,
    FollowBackend(CaptureBackendKind),
    Windows,
}

impl ResizePolicy {
    fn workers(self) -> usize {
        match self {
            Self::DxgiOnly | Self::FollowBackend(CaptureBackendKind::DxgiDuplication) => 4,
            Self::FollowBackend(_) | Self::Windows => 2,
        }
    }
}

#[derive(Clone, Copy)]
struct ResizeFrameDomain {
    source: (u32, u32),
    output: (u32, u32),
}

impl ResizeFrameDomain {
    fn permits_windows_backend(
        self,
        backend: CaptureBackendKind,
        source: (u32, u32),
        output: (u32, u32),
    ) -> bool {
        matches!(
            backend,
            CaptureBackendKind::DxgiDuplication | CaptureBackendKind::WindowsGraphicsCapture
        ) && source == self.source
            && output == self.output
    }

    fn permits(self, backend: CaptureBackendKind, source: (u32, u32), output: (u32, u32)) -> bool {
        backend == CaptureBackendKind::DxgiDuplication
            && source == self.source
            && output == self.output
    }
}

fn pointer_rect((width, height): (u32, u32)) -> PixelRect {
    PixelRect {
        x: 0,
        y: 0,
        width,
        height,
    }
}

#[derive(Clone, Copy, PartialEq, Eq)]
struct BackgroundKey {
    backend: CaptureBackendKind,
    configuration: u64,
    generation: u64,
}

struct VisualCompositor {
    follow: Option<FollowViewport>,
    content: PixelRect,
    fitted_pixels: RasterBuffer,
    pointer_viewport: Option<(snow_media::geometry::DesktopRect, (u32, u32))>,
    // Some(None) is a sampled pointer with no visible highlight.
    sampled_highlight: Option<Option<(i32, i32)>>,
    webcam: snow_recording_effects::webcam::WebcamOverlay,
    output_size: (u32, u32),
    background: RasterBuffer,
    rgba: RasterBuffer,
    resize_plan: Option<RecordingResizePlan>,
    resize_pool: Option<rayon::ThreadPool>,
    resize_domain: Option<(ResizeFrameDomain, ResizePolicy)>,
    effective_resize_threads: usize,
    background_key: Option<BackgroundKey>,
    background_holds: u8,
    #[cfg(any(test, feature = "bench-synthetic-input"))]
    partial: bool,
    restoration_only: bool,
    restoration_domain: Option<ResizeFrameDomain>,
    direct_output: bool,
    #[cfg(any(test, feature = "bench-synthetic-input"))]
    damage: Damage,
    background_generation: u64,
    buffer_history: Option<History>,
    output_history: Option<History>,
    input_effects: InputEffectsState,
    effects: Option<snow_recording_model::EffectsConfig>,
    cursor_shape: Option<CursorShape>,
    mouse_input_style: Option<KeyboardOverlayConfig>,
    include_mouse_modifiers: bool,
    keyboard_filter: KeyboardFilter,
    #[cfg(feature = "bench-compositor-timing")]
    timings: StageHistogram,
}

impl VisualCompositor {
    fn new(output_size: (u32, u32)) -> Self {
        Self {
            follow: None,
            content: PixelRect::from_size(output_size),
            fitted_pixels: RasterBuffer::new(),
            pointer_viewport: None,
            sampled_highlight: None,
            webcam: Default::default(),
            output_size,
            background: RasterBuffer::new(),
            rgba: RasterBuffer::new(),
            resize_plan: None,
            resize_pool: None,
            resize_domain: None,
            effective_resize_threads: 1,
            background_key: None,
            background_holds: 0,
            #[cfg(any(test, feature = "bench-synthetic-input"))]
            partial: false,
            restoration_only: false,
            restoration_domain: None,
            direct_output: false,
            #[cfg(any(test, feature = "bench-synthetic-input"))]
            damage: Damage::default(),
            background_generation: 0,
            buffer_history: None,
            output_history: None,
            input_effects: InputEffectsState::default(),
            effects: None,
            cursor_shape: None,
            mouse_input_style: None,
            include_mouse_modifiers: false,
            keyboard_filter: KeyboardFilter::default(),
            #[cfg(feature = "bench-compositor-timing")]
            timings: StageHistogram::default(),
        }
    }

    fn configure_follow_mouse(&mut self, config: &DirectRecordingConfig) -> Result<()> {
        self.follow = capture::follow_viewport(config)?;
        if let Some(follow) = self.follow {
            let size = (config.region.width, config.region.height);
            self.pointer_viewport = Some((config.region.desktop_rect(), size));
            if follow == FollowViewport::FullDisplay {
                self.content = fitted_rect(size, self.output_size)?;
            }
        }
        Ok(())
    }

    fn project_mouse_observation(&self, point: (i32, i32)) -> (i32, i32) {
        self.pointer_viewport.map_or(point, |(desktop, size)| {
            (
                ((f64::from(point.0) - desktop.x) * f64::from(size.0) / desktop.width).round()
                    as i32,
                ((f64::from(point.1) - desktop.y) * f64::from(size.1) / desktop.height).round()
                    as i32,
            )
        })
    }

    fn update_pointer_viewport(
        &mut self,
        config: &DirectRecordingConfig,
        transform: Option<snow_media::geometry::DesktopTransform>,
        source_size: (u32, u32),
    ) -> Result<bool> {
        let (Some((previous, previous_size)), Some(transform)) = (self.pointer_viewport, transform)
        else {
            return Ok(false);
        };
        if (previous, previous_size) == (transform.source, source_size) {
            return Ok(false);
        }
        let content =
            if previous_size != source_size && self.follow == Some(FollowViewport::FullDisplay) {
                fitted_rect(source_size, self.output_size)?
            } else {
                self.content
            };
        let destination = pointer_rect(source_size);
        let source = snow_recording_model::PointerTransform::between(
            previous,
            pointer_rect(previous_size),
            transform.source,
            destination,
        )
        .map_err(ScreenRecorderError::Decode)?;
        let output = snow_recording_model::PointerTransform::between(
            previous,
            pointer_rect(self.content.dimensions()),
            transform.source,
            pointer_rect(content.dimensions()),
        )
        .map_err(ScreenRecorderError::Decode)?;
        self.content = content;
        self.input_effects.reproject_pointer(source, output);
        if self.sampled_highlight.is_some() {
            self.input_effects.set_desktop_view(
                PointerViewport {
                    desktop: transform.source,
                    content: destination,
                },
                source_size,
                content.dimensions(),
            );
            self.sampled_highlight = Some(
                self.input_effects
                    .desktop_sample_in_view()
                    .and_then(|s| s.highlight_position()),
            );
        }
        self.pointer_viewport = Some((transform.source, source_size));
        Ok(
            config.show_cursor
                || config.mouse_trail_rgba[3] != 0
                || config.mouse_click_rgba[3] != 0,
        )
    }

    fn reset_mouse_position(&mut self) {
        self.input_effects.reset_pointer();
        self.sampled_highlight = self.sampled_highlight.map(|_| None);
    }

    fn observe_mouse_position(
        &mut self,
        config: &DirectRecordingConfig,
        sample: DesktopPointerSample,
    ) -> bool {
        self.input_effects
            .observe_desktop(sample, config.mouse_trail_rgba[3] != 0);
        let center = self
            .input_effects
            .desktop_sample_in_view()
            .and_then(|s| s.highlight_position());
        let previous = self.sampled_highlight.replace(center).flatten();
        config.show_cursor && config.mouse_highlight_rgba[3] != 0 && previous != center
    }

    fn highlight_position(
        &self,
        cursor: Option<&AttachedCursorSample>,
        source_size: (u32, u32),
    ) -> Option<(i32, i32)> {
        self.sampled_highlight
            .unwrap_or_else(|| cursor.filter(|c| c.visible).map(|c| (c.x, c.y)))
            .filter(|&(x, y)| {
                x >= 0 && y >= 0 && x < source_size.0 as i32 && y < source_size.1 as i32
            })
    }

    fn align_cursor_with_highlight(&self, cursor: &mut AttachedCursorSample) {
        if let Some(position) = self.sampled_highlight {
            if let Some((x, y)) = position {
                (cursor.x, cursor.y) = (x, y);
            } else {
                cursor.visible = false;
            }
        }
    }

    fn key_event(
        &mut self,
        config: KeyboardFilterConfig,
        event: snow_recording_effects::keyboard_overlay::KeyEvent,
    ) {
        if let Some(event) = self.keyboard_filter.event(config, event) {
            self.input_effects.queue_key(event);
        }
    }

    #[cfg(test)]
    fn compose(
        &mut self,
        config: &DirectRecordingConfig,
        frame: &CapturedFrame,
        timestamp_ms: u64,
    ) -> Result<RasterBuffer> {
        self.compose_with_cursor(config, frame, timestamp_ms, frame.metadata().cursor())
    }

    fn compose_with_cursor(
        &mut self,
        config: &DirectRecordingConfig,
        frame: &CapturedFrame,
        timestamp_ms: u64,
        cursor: Option<&AttachedCursorSample>,
    ) -> Result<RasterBuffer> {
        self.update_pointer_viewport(
            config,
            frame.metadata().capture_transform(),
            frame.dimensions(),
        )?;
        self.input_effects
            .trail
            .set_lifetime_ms(config.mouse_trail_duration_ms);
        let source_size = frame.dimensions();
        let content_size = self.content.dimensions();
        let letterboxed = content_size != self.output_size;
        let backend = frame.metadata().backend_kind();
        let use_resize_pool = self
            .resize_domain
            .is_none_or(|(domain, policy)| match policy {
                ResizePolicy::DxgiOnly => domain.permits(backend, source_size, self.output_size),
                _ => domain.permits_windows_backend(backend, source_size, self.output_size),
            });
        if use_resize_pool
            && let Some((_, ResizePolicy::FollowBackend(last_backend))) = &mut self.resize_domain
            && let Some(pool) = &mut self.resize_pool
        {
            update_wgc_resize_pool(last_backend, backend, pool, open_resize_pool);
        }
        let resize_pool = self.resize_pool.as_ref().filter(|_| use_resize_pool);
        self.effective_resize_threads = self
            .effective_resize_threads
            .max(resize_pool.map_or(1, rayon::ThreadPool::current_num_threads));
        #[cfg(feature = "bench-compositor-timing")]
        let stage = Instant::now();
        let key = BackgroundKey {
            backend,
            configuration: frame.metadata().configuration_generation(),
            generation: frame
                .metadata()
                .content_generation()
                .unwrap_or_else(|| frame.metadata().sequence()),
        };
        let geometry_changed = self
            .resize_plan
            .as_ref()
            .is_none_or(|plan| !plan.matches(source_size, content_size));
        if geometry_changed {
            self.resize_plan = Some(RecordingResizePlan::new(
                source_size.0,
                source_size.1,
                content_size.0,
                content_size.1,
            ));
        }
        let bytes = self.output_size.0 as usize * self.output_size.1 as usize * 4;
        #[cfg(any(test, feature = "bench-synthetic-input"))]
        if self.direct_output
            && !letterboxed
            && !self.webcam.visible()
            && !config.show_cursor
            && config.mouse_trail_rgba[3] == 0
            && config.mouse_click_rgba[3] == 0
            && self.input_effects.keyboard.is_none()
        {
            // A pristine background is needed only when restoring overlays.
            // Fill the returned encoder storage directly when nothing is drawn.
            self.background_key = None;
            self.rgba.resize(bytes, 0);
            let plan = self.resize_plan.as_ref().expect("resize plan");
            if let Some(pool) = resize_pool {
                plan.resize_into_with_pool(frame.as_rgba_bytes(), &mut self.rgba, pool);
            } else {
                plan.resize_into(frame.as_rgba_bytes(), &mut self.rgba);
            }
            #[cfg(feature = "bench-compositor-timing")]
            {
                self.timings
                    .record("compose.resize_pixels", stage.elapsed());
                self.timings.record("compose.restore", Duration::ZERO);
                self.timings.record("compose.resize", stage.elapsed());
            }
            self.buffer_history = None;
            self.output_history = None;
            if self.damage.covers_sequence(frame.metadata().sequence()) {
                self.damage.consumed();
            }
            return Ok(std::mem::take(&mut self.rgba));
        }
        // At native size the immutable capture is already a clean background.
        // Keep a separate copy only when the canvas needs fitting or filtering.
        let native = source_size == self.output_size && !letterboxed;
        let background_changed = geometry_changed || self.background_key != Some(key);
        if background_changed {
            self.background_holds = 0;
            self.background_generation = self
                .background_generation
                .checked_add(1)
                .expect("background generation overflow");
        } else {
            self.background_holds = self.background_holds.saturating_add(1);
        }
        if background_changed && !native {
            self.background.resize(bytes, 0);
            let plan = self.resize_plan.as_ref().expect("resize plan");
            #[cfg(any(test, feature = "bench-synthetic-input"))]
            let partial_updated = if self.partial
                && !letterboxed
                && !geometry_changed
                && self.background_key.is_some_and(|previous| {
                    previous.backend == key.backend && previous.configuration == key.configuration
                })
                && self
                    .damage
                    .is_sparse(resize_pool.map_or(1, rayon::ThreadPool::current_num_threads))
                && self.damage.covers_sequence(frame.metadata().sequence())
            {
                for rect in &self.damage.rects {
                    plan.resize_source_rect_into(
                        frame.as_rgba_bytes(),
                        &mut self.background,
                        (rect.x, rect.y, rect.width, rect.height),
                    );
                }
                true
            } else {
                false
            };
            #[cfg(not(any(test, feature = "bench-synthetic-input")))]
            let partial_updated = false;
            if !partial_updated {
                let resize = |target: &mut [u8]| {
                    if let Some(pool) = resize_pool {
                        plan.resize_into_with_pool(frame.as_rgba_bytes(), target, pool);
                    } else {
                        plan.resize_into(frame.as_rgba_bytes(), target);
                    }
                };
                if letterboxed {
                    let pixels = if source_size == content_size {
                        frame.as_rgba_bytes()
                    } else {
                        self.fitted_pixels
                            .resize(content_size.0 as usize * content_size.1 as usize * 4, 0);
                        resize(&mut self.fitted_pixels);
                        &self.fitted_pixels
                    };
                    place_rgba(
                        pixels,
                        self.content,
                        &mut self.background,
                        self.output_size.0 as usize * 4,
                        false,
                    );
                } else {
                    resize(&mut self.background);
                }
            }
        }
        self.background_key = Some(key);
        #[cfg(any(test, feature = "bench-synthetic-input"))]
        if self.damage.covers_sequence(frame.metadata().sequence()) {
            self.damage.consumed();
        }
        #[cfg(feature = "bench-compositor-timing")]
        self.timings
            .record("compose.resize_pixels", stage.elapsed());
        #[cfg(feature = "bench-compositor-timing")]
        let restore_started = Instant::now();
        // In motion, isolated repeats usually end before the encoder can
        // return a tracked buffer. Wait through two repeats before allocating
        // coverage. Only this buffer's own generation can authorize a restore.
        let partial_overlays = self.restoration_only
            && self.background_holds >= 3
            && self.restoration_domain.is_none_or(|domain| {
                domain.permits_windows_backend(backend, source_size, self.output_size)
            });
        #[cfg(any(test, feature = "bench-synthetic-input"))]
        let partial_overlays = partial_overlays || self.partial;
        let background = if native {
            frame.as_rgba_bytes()
        } else {
            &self.background[..]
        };
        let previous = self.buffer_history.take().filter(|history| {
            partial_overlays
                && self.rgba.len() == bytes
                && history.generation == self.background_generation
        });
        #[cfg(feature = "bench-compositor-timing")]
        let restored_spans = previous.is_some();
        let mut touched = if let Some(mut history) = previous {
            history
                .overlays
                .restore_and_clear(background, &mut self.rgba);
            Some(history.overlays)
        } else {
            self.rgba.resize(bytes, 0);
            self.rgba.copy_from_slice(background);
            partial_overlays.then(|| Rows::new(self.output_size))
        };
        let mut rgba = std::mem::take(&mut self.rgba);
        #[cfg(feature = "bench-compositor-timing")]
        {
            let elapsed = restore_started.elapsed();
            self.timings.record("compose.restore", elapsed);
            if restored_spans {
                self.timings.record("compose.restore_spans", elapsed);
            }
        }
        #[cfg(feature = "bench-compositor-timing")]
        self.timings.record("compose.resize", stage.elapsed());
        #[cfg(feature = "bench-compositor-timing")]
        let webcam_started = self.webcam.visible().then(Instant::now);
        if let Some(rows) = touched.as_mut() {
            self.webcam.draw_to(&mut TrackedSurface {
                pixels: &mut rgba,
                rows,
            });
        } else {
            self.webcam
                .draw_to(&mut snow_recording_effects::surface::RgbaSurface {
                    pixels: &mut rgba,
                    dimensions: self.output_size,
                });
        }
        #[cfg(feature = "bench-compositor-timing")]
        if let Some(started) = webcam_started {
            self.timings
                .record("compose.webcam_draw", started.elapsed());
        }
        let mut cursor = cursor.cloned();
        if config.mouse_highlight_rgba[3] != 0
            && let Some(cursor) = &mut cursor
        {
            self.align_cursor_with_highlight(cursor);
        }
        if let Some(rows) = touched.as_mut() {
            self.draw_pointer_effects(
                &mut TrackedSurface {
                    pixels: &mut rgba,
                    rows,
                },
                config,
                source_size,
                cursor.as_ref(),
                timestamp_ms,
            );
        } else {
            self.draw_pointer_effects(
                &mut RgbaSurface {
                    pixels: &mut rgba,
                    dimensions: self.output_size,
                },
                config,
                source_size,
                cursor.as_ref(),
                timestamp_ms,
            );
        }

        #[cfg(feature = "bench-compositor-timing")]
        let stage = Instant::now();
        if config.show_cursor
            && let Some(cursor) = cursor.as_ref()
        {
            draw_cursor_in(
                &mut rgba,
                self.output_size,
                self.content,
                source_size,
                cursor,
                &mut self.cursor_shape,
                touched.as_mut(),
            );
        }
        #[cfg(feature = "bench-compositor-timing")]
        self.timings.record("compose.cursor", stage.elapsed());

        #[cfg(feature = "bench-compositor-timing")]
        let stage = Instant::now();
        self.input_effects.advance_keys(timestamp_ms);
        if let Some(keyboard) = self.input_effects.keyboard.as_mut() {
            #[cfg(feature = "bench-compositor-timing")]
            let (hits, misses) = keyboard.cache_stats();
            let result = if let Some(rows) = touched.as_mut() {
                keyboard.draw_to(
                    &mut TrackedSurface {
                        pixels: &mut rgba,
                        rows,
                    },
                    timestamp_ms,
                )
            } else {
                keyboard.draw(&mut rgba, timestamp_ms)
            };
            result.map_err(|error| {
                ScreenRecorderError::Encode(format!("keyboard recording: {error}"))
            })?;
            #[cfg(feature = "bench-compositor-timing")]
            {
                let (new_hits, new_misses) = keyboard.cache_stats();
                for _ in hits..new_hits {
                    self.timings.record("keyboard.cache_hit", Duration::ZERO);
                }
                for _ in misses..new_misses {
                    self.timings.record("keyboard.cache_miss", Duration::ZERO);
                }
            }
        }
        #[cfg(feature = "bench-compositor-timing")]
        self.timings.record("compose.keyboard", stage.elapsed());
        self.output_history = touched.map(|overlays| History {
            generation: self.background_generation,
            overlays,
        });
        Ok(rgba)
    }

    fn draw_pointer_effects(
        &mut self,
        canvas: &mut impl Surface,
        config: &DirectRecordingConfig,
        source_size: (u32, u32),
        cursor: Option<&AttachedCursorSample>,
        timestamp_ms: u64,
    ) {
        let surface = &mut ContentSurface {
            surface: canvas,
            rect: self.content,
        };
        let size = surface.size();
        if config.show_cursor
            && config.mouse_highlight_rgba[3] != 0
            && let Some((x, y)) = self.highlight_position(cursor, source_size)
        {
            snow_recording_effects::mouse_effects::draw_highlight_to(
                surface,
                scale_point(x, y, source_size, size),
                config.mouse_highlight_rgba,
                true,
                config.mouse_highlight_radius,
            );
        }
        #[cfg(feature = "bench-compositor-timing")]
        let stage = Instant::now();
        if config.mouse_trail_rgba[3] == 0 {
            self.input_effects.trail.clear();
        } else if self.sampled_highlight.is_none() {
            self.input_effects.trail.observe(
                cursor
                    .filter(|cursor| cursor.visible)
                    .map(|cursor| (cursor.x, cursor.y)),
                source_size,
                size,
                timestamp_ms,
            );
        }
        #[cfg(feature = "bench-compositor-timing")]
        self.timings
            .record("compose.trail_observe", stage.elapsed());
        #[cfg(feature = "bench-compositor-timing")]
        let stage = Instant::now();
        if config.mouse_trail_rgba[3] != 0 {
            self.input_effects
                .trail
                .draw_dense_to(surface, timestamp_ms, config.mouse_trail_rgba);
        }
        #[cfg(feature = "bench-compositor-timing")]
        self.timings.record("compose.trail_draw", stage.elapsed());
        #[cfg(feature = "bench-compositor-timing")]
        let stage = Instant::now();
        while self.input_effects.clicks.front().is_some_and(|click| {
            timestamp_ms.saturating_sub(click.timestamp_ms) > CLICK_ANIMATION_MS
        }) {
            self.input_effects.clicks.pop_front();
        }
        if config.mouse_click_rgba[3] != 0 {
            snow_recording_effects::mouse_effects::draw_clicks_to(
                surface,
                &self.input_effects.clicks,
                timestamp_ms,
                config.mouse_click_rgba,
                source_size,
            );
        }
        #[cfg(feature = "bench-compositor-timing")]
        self.timings.record("compose.clicks", stage.elapsed());
    }

    fn has_active_animation(&mut self, config: &DirectRecordingConfig, timestamp_ms: u64) -> bool {
        let fallback;
        let effects = if let Some(effects) = &self.effects {
            effects
        } else {
            fallback = config.effects_config();
            &fallback
        };
        self.input_effects
            .has_active_animation(effects, timestamp_ms)
    }
}

// Capture observations include the current Arc-backed bitmap. Cached references
// can therefore reuse one shape instead of retaining every shape in a recording.
fn resolve_cursor_shape<'a>(
    retained: &'a mut Option<CursorShape>,
    cursor: &AttachedCursorSample,
) -> Option<&'a CursorShape> {
    match &cursor.shape {
        CursorShapeState::Embedded(shape) => {
            *retained = Some(shape.clone());
            retained.as_ref()
        }
        CursorShapeState::Cached(id) => retained.as_ref().filter(|shape| shape.shape_id == *id),
        CursorShapeState::Unavailable => None,
    }
}

#[cfg(test)]
fn draw_cursor(
    rgba: &mut [u8],
    output_size: (u32, u32),
    source_size: (u32, u32),
    cursor: &AttachedCursorSample,
    retained: &mut Option<CursorShape>,
) {
    draw_cursor_in(
        rgba,
        output_size,
        PixelRect::from_size(output_size),
        source_size,
        cursor,
        retained,
        None,
    );
}

fn draw_cursor_in(
    rgba: &mut [u8],
    output_size: (u32, u32),
    content: PixelRect,
    source_size: (u32, u32),
    cursor: &AttachedCursorSample,
    retained: &mut Option<CursorShape>,
    mut touched: Option<&mut Rows>,
) {
    let shape = resolve_cursor_shape(retained, cursor);
    let Some(shape) = shape else {
        return;
    };
    if !cursor.visible {
        return;
    }
    let fitted = content.dimensions();
    let (origin_x, scaled_width) = scaled_cursor_axis(
        cursor.x,
        shape.hotspot_x,
        shape.width,
        source_size.0,
        fitted.0,
    );
    let (origin_y, scaled_height) = scaled_cursor_axis(
        cursor.y,
        shape.hotspot_y,
        shape.height,
        source_size.1,
        fitted.1,
    );
    // Use the same clipped rectangle for restoration and drawing. Masked
    // cursors can write even when their alpha byte is zero.
    let clip = |origin: i32, extent: u32, limit: u32| {
        let end = (i64::from(origin) + i64::from(extent)).clamp(0, i64::from(limit));
        origin.max(0) as u32..end as u32
    };
    let columns = clip(origin_x, scaled_width, fitted.0);
    if columns.is_empty() {
        return;
    }
    for py in clip(origin_y, scaled_height, fitted.1) {
        if let Some(rows) = touched.as_deref_mut() {
            rows.mark(
                content.x + columns.start,
                content.y + py,
                columns.len() as u32,
            );
        }
        let y = (i64::from(py) - i64::from(origin_y)) as u32;
        let source_y = (u64::from(y) * u64::from(shape.height) / u64::from(scaled_height)) as u32;
        for px in columns.clone() {
            let x = (i64::from(px) - i64::from(origin_x)) as u32;
            let source_x = (u64::from(x) * u64::from(shape.width) / u64::from(scaled_width)) as u32;
            let index = (source_y as usize * shape.width as usize + source_x as usize) * 4;
            if index + 4 > shape.shape_rgba.len() {
                continue;
            }
            composite_cursor_pixel(
                rgba,
                output_size,
                (content.x + px) as i32,
                (content.y + py) as i32,
                [
                    shape.shape_rgba[index],
                    shape.shape_rgba[index + 1],
                    shape.shape_rgba[index + 2],
                    shape.shape_rgba[index + 3],
                ],
                shape.composition_mode,
            );
        }
    }
}

fn composite_cursor_pixel(
    rgba: &mut [u8],
    size: (u32, u32),
    x: i32,
    y: i32,
    color: [u8; 4],
    mode: CursorCompositionMode,
) {
    match (mode, color[3]) {
        (CursorCompositionMode::AlphaBlend, _) | (CursorCompositionMode::MaskedColor, 1..=254) => {
            blend_pixel(rgba, size, x, y, color)
        }
        (CursorCompositionMode::MaskedColor, 0 | 255) => {
            if x < 0 || y < 0 || x as u32 >= size.0 || y as u32 >= size.1 {
                return;
            }
            let index = (y as usize * size.0 as usize + x as usize) * 4;
            if index + 4 > rgba.len() || color == [0, 0, 0, 255] {
                return;
            }
            // Masked cursor alpha stores the AND mask, not opacity: zero copies
            // the color, while 255 XORs it with the existing background.
            for channel in 0..3 {
                rgba[index + channel] = (rgba[index + channel] & color[3]) ^ color[channel];
            }
            rgba[index + 3] = 255;
        }
    }
}

fn blend_pixel(rgba: &mut [u8], size: (u32, u32), x: i32, y: i32, color: [u8; 4]) {
    if x < 0 || y < 0 || x as u32 >= size.0 || y as u32 >= size.1 || color[3] == 0 {
        return;
    }
    let index = (y as usize * size.0 as usize + x as usize) * 4;
    if index + 4 > rgba.len() {
        return;
    }
    let alpha = u16::from(color[3]);
    let inverse = 255u16.saturating_sub(alpha);
    for channel in 0..3 {
        rgba[index + channel] =
            ((u16::from(color[channel]) * alpha + u16::from(rgba[index + channel]) * inverse + 127)
                / 255) as u8;
    }
    rgba[index + 3] = 255;
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::keyboard_overlay::KeyAction;
    use crate::mouse_hook::ObservedMouseButton;
    use snow_cursor::CursorShapeId;

    #[test]
    fn m4a_pending_pause_cannot_overwrite_terminal_worker_state() {
        let running = state_to_u8(RecordingState::Running);
        let paused = state_to_u8(RecordingState::Paused);
        let stopped = state_to_u8(RecordingState::Stopped);
        let state = AtomicU8::new(stopped);
        assert!(commit_transition(&state, running, paused).is_err());
        assert_eq!(state.load(Ordering::Acquire), stopped);
    }

    #[test]
    fn custom_crosshair_keeps_opaque_colors_when_scaled_clipped_cached_and_hidden() {
        let shape = snow_cursor::crosshair_cursor_shape(32, 32).unwrap();
        assert_eq!(shape.composition_mode, CursorCompositionMode::AlphaBlend);
        for background in [
            [0, 0, 0, 255],
            [255; 4],
            [127, 127, 127, 255],
            [37, 91, 163, 255],
        ] {
            for scale in [1, 2] {
                let output = (64 * scale, 48 * scale);
                for (x, y) in [(0, 0), (32, 24), (63, 47)] {
                    let mut retained = None;
                    for state in [
                        CursorShapeState::Embedded(shape.clone()),
                        CursorShapeState::Cached(shape.shape_id),
                    ] {
                        let cursor = AttachedCursorSample {
                            x,
                            y,
                            visible: true,
                            shape: state,
                        };
                        let mut rgba = background.repeat((output.0 * output.1) as usize);
                        draw_cursor(&mut rgba, output, (64, 48), &cursor, &mut retained);
                        let left = (x - shape.hotspot_x as i32) * scale as i32;
                        let top = (y - shape.hotspot_y as i32) * scale as i32;
                        let mut black = 0;
                        let mut white = 0;
                        for py in 0..output.1 as i32 {
                            for px in 0..output.0 as i32 {
                                let local_x = px - left;
                                let local_y = py - top;
                                let expected = if (0..32 * scale as i32).contains(&local_x)
                                    && (0..32 * scale as i32).contains(&local_y)
                                {
                                    let sx = local_x as u32 / scale;
                                    let sy = local_y as u32 / scale;
                                    let offset = ((sy * 32 + sx) * 4) as usize;
                                    let pixel = &shape.shape_rgba[offset..offset + 4];
                                    if pixel[3] == 255 {
                                        black += usize::from(pixel[0] == 0);
                                        white += usize::from(pixel[0] == 255);
                                        [pixel[0], pixel[1], pixel[2], pixel[3]]
                                    } else {
                                        background
                                    }
                                } else {
                                    background
                                };
                                let offset = ((py as u32 * output.0 + px as u32) * 4) as usize;
                                assert_eq!(&rgba[offset..offset + 4], &expected);
                            }
                        }
                        assert!(black > 0 && white > 0);
                        let hidden = AttachedCursorSample {
                            visible: false,
                            ..cursor
                        };
                        let mut rgba = background.repeat((output.0 * output.1) as usize);
                        draw_cursor(&mut rgba, output, (64, 48), &hidden, &mut retained);
                        assert_eq!(rgba, background.repeat((output.0 * output.1) as usize));
                    }
                }
            }
        }
    }

    #[test]
    fn recording_scales_the_current_physical_cursor_once_with_the_video() {
        let mut retained = None;
        for size in [32, 96, 144, 32] {
            let shape = CursorShape::from_rgba(
                size / 4,
                size / 8,
                size,
                size,
                CursorCompositionMode::AlphaBlend,
                [255; 4].repeat((size * size) as usize),
            );
            for state in [
                CursorShapeState::Embedded(shape.clone()),
                CursorShapeState::Cached(shape.shape_id),
            ] {
                let cursor = AttachedCursorSample {
                    x: 128,
                    y: 96,
                    visible: true,
                    shape: state,
                };
                let mut rgba = vec![0u8; 128 * 128 * 4];
                draw_cursor(&mut rgba, (128, 128), (256, 256), &cursor, &mut retained);
                let x = 64 - size / 8;
                let y = 48 - size / 16;
                for (i, pixel) in rgba.chunks_exact(4).enumerate() {
                    let inside = (x..x + size / 2).contains(&(i as u32 % 128))
                        && (y..y + size / 2).contains(&(i as u32 / 128));
                    assert_eq!(pixel, if inside { &[255; 4] } else { &[0; 4] });
                }
            }
        }
    }

    #[test]
    fn hidden_cursor_retains_shape_without_drawing_it() {
        let shape =
            CursorShape::from_rgba(0, 0, 1, 1, CursorCompositionMode::AlphaBlend, vec![255; 4]);
        let sample = AttachedCursorSample {
            x: 0,
            y: 0,
            visible: false,
            shape: CursorShapeState::Embedded(shape.clone()),
        };
        let mut shapes = None;
        let mut pixels = [10, 20, 30, 255];
        draw_cursor(&mut pixels, (1, 1), (1, 1), &sample, &mut shapes);
        assert_eq!(pixels, [10, 20, 30, 255]);
        assert_eq!(shapes.as_ref(), Some(&shape));
    }

    #[test]
    fn changing_cursor_shapes_release_previous_pixels_and_render_cached_current_shape() {
        use snow_cursor::{CursorProjector, CursorShapeCapture, CursorSnapshot, CursorTargetInfo};
        let mut projector = CursorProjector::new();
        let target = CursorTargetInfo {
            origin_x: 0,
            origin_y: 0,
            width: 1,
            height: 1,
        };
        let mut retained = None;
        let mut previous_pixels: Option<std::sync::Weak<[u8]>> = None;
        for index in 0..1024_u32 {
            let expected = [index as u8, (index >> 8) as u8, 50, 255];
            let shape = CursorShape::from_rgba(
                0,
                0,
                1,
                1,
                CursorCompositionMode::AlphaBlend,
                expected.to_vec(),
            );
            let weak = Arc::downgrade(&shape.shape_rgba);
            for _ in 0..2 {
                let sample = projector.project(
                    &target,
                    CursorSnapshot {
                        absolute_x: 0,
                        absolute_y: 0,
                        visible: true,
                        shape: CursorShapeCapture::Captured(shape.clone()),
                    },
                );
                let mut pixels = [0, 0, 0, 255];
                draw_cursor(&mut pixels, (1, 1), (1, 1), &sample, &mut retained);
                assert_eq!(pixels, expected);
            }
            if let Some(previous) = previous_pixels {
                assert!(previous.upgrade().is_none());
            }
            previous_pixels = Some(weak);
        }
        let previous = previous_pixels.unwrap();
        assert!(previous.upgrade().is_some());
        drop(retained);
        assert!(previous.upgrade().is_none());
    }

    #[test]
    fn revisited_cursor_shapes_render_and_unavailable_samples_keep_only_current_pixels() {
        use snow_cursor::{CursorProjector, CursorShapeCapture, CursorSnapshot, CursorTargetInfo};
        let mut projector = CursorProjector::new();
        let target = CursorTargetInfo {
            origin_x: 0,
            origin_y: 0,
            width: 1,
            height: 1,
        };
        let a = CursorShape::from_rgba(
            0,
            0,
            1,
            1,
            CursorCompositionMode::AlphaBlend,
            vec![10, 20, 30, 255],
        );
        let b = CursorShape::from_rgba(
            0,
            0,
            1,
            1,
            CursorCompositionMode::MaskedColor,
            vec![200, 150, 100, 0],
        );
        let mut retained = None;
        for (shape, expected) in [
            (&a, [10, 20, 30, 255]),
            (&b, [200, 150, 100, 255]),
            (&a, [10, 20, 30, 255]),
        ] {
            let sample = projector.project(
                &target,
                CursorSnapshot {
                    absolute_x: 0,
                    absolute_y: 0,
                    visible: true,
                    shape: CursorShapeCapture::Captured(shape.clone()),
                },
            );
            let mut pixels = [0, 0, 0, 255];
            draw_cursor(&mut pixels, (1, 1), (1, 1), &sample, &mut retained);
            assert_eq!(pixels, expected);
        }
        let sample = projector.project(
            &target,
            CursorSnapshot {
                absolute_x: 0,
                absolute_y: 0,
                visible: true,
                shape: CursorShapeCapture::Unavailable,
            },
        );
        let mut pixels = [0, 0, 0, 255];
        draw_cursor(&mut pixels, (1, 1), (1, 1), &sample, &mut retained);
        assert_eq!(pixels, [10, 20, 30, 255]);
        let unknown = AttachedCursorSample {
            shape: CursorShapeState::Cached(b.shape_id),
            ..sample
        };
        assert!(resolve_cursor_shape(&mut retained, &unknown).is_none());
        assert_eq!(retained.as_ref(), Some(&a));
    }

    #[test]
    fn animated_image_loop_preference_reaches_streaming_encoder() {
        for enabled in [false, true] {
            let mut config = config();
            config.loop_animated_images = enabled;
            assert_eq!(config.streaming_config().loop_animated_images, enabled);
        }
    }

    #[test]
    fn streaming_uses_the_recording_profile_for_video_and_animated_outputs() {
        for format in [
            ExportFormat::Mp4,
            ExportFormat::Gif,
            ExportFormat::Apng,
            ExportFormat::Webp,
        ] {
            for (hardware, quality) in [(false, 42), (true, 99)] {
                let config = DirectRecordingConfig {
                    format,
                    region: RecordingRegion::new(0, 0, 101, 65),
                    codec: VideoCodec::H265,
                    prefer_hardware_encoder: hardware,
                    quality,
                    preset: VideoEncodingSpeed::Slow,
                    output_fps: 24,
                    enable_microphone: true,
                    ..config()
                };
                let output = config.streaming_config();
                assert_eq!(
                    output.execution_mode,
                    if hardware && format == ExportFormat::Mp4 {
                        ExportExecutionMode::HardwarePreferred
                    } else {
                        ExportExecutionMode::SoftwareOnly
                    }
                );
                assert_eq!(output.fps, 24);
                assert_eq!(output.video.quality, quality);
                assert_eq!(output.video.speed, VideoEncodingSpeed::Slow);
                assert_eq!(output.audio.is_empty(), format.is_animated_image());

                assert_eq!(output.codec, VideoCodec::H265);
            }
        }
    }

    #[test]
    fn small_animation_sources_keep_hevc_and_restore_the_logical_canvas() {
        use snow_recording_export::clip::{ClipExportOptions, ClipExportTarget, ClipSource};
        for (height, preset, coded_height) in [
            (10, VideoEncodingSpeed::UltraFast, 16),
            (13, VideoEncodingSpeed::VeryFast, 16),
            (15, VideoEncodingSpeed::Medium, 16),
            (14, VideoEncodingSpeed::VerySlow, 16),
            (24, VideoEncodingSpeed::Placebo, 32),
        ] {
            let dir = tempfile::tempdir().unwrap();
            let settings = DirectRecordingConfig {
                region: RecordingRegion::new(0, 0, 320, height),
                output_path: dir.path().join("source.mp4"),
                output_fps: 10,
                animation_source: true,
                codec: VideoCodec::H265,
                preset,
                ..config()
            };
            let capture = settings.streaming_config();
            assert_eq!(capture.codec, VideoCodec::H265);
            let mut encoder = StreamingEncoder::builder(capture.clone())
                .pad_animation_canvas()
                .create()
                .unwrap();
            encoder
                .push_rgba_frame_at_pts(0, &vec![120; 320 * height as usize * 4])
                .unwrap();
            let report = encoder.finish_at_duration_ms(500).unwrap();
            assert_eq!(report.video_encoder, "libx265");
            let source = ClipSource::open(&capture.output_path, capture.clone()).unwrap();
            assert_eq!(source.config.height, coded_height);
            assert_eq!(source.canvas(), (320, height));
            let output = dir.path().join("chosen.gif");
            let options = ClipExportOptions {
                target: Some(ClipExportTarget {
                    format: ExportFormat::Gif,
                    maximum_size: (320, 240),
                    fps: 10,
                    codec: settings.codec,
                    video: capture.video,
                    execution_mode: ExportExecutionMode::SoftwareOnly,
                    loop_images: false,
                    audio_bitrate_kbps: 160,
                }),
                playback_overlay: snow_recording_model::PlaybackOverlay::ProgressBar {
                    rgba: [255; 4],
                    height: 3,
                },
                ..Default::default()
            };
            source
                .export_with_options(
                    source.range(0, source.frame_count()).unwrap(),
                    &options,
                    &output,
                    &Default::default(),
                    |_| {},
                )
                .unwrap();
            let mut profile = capture;
            profile.format = ExportFormat::Gif;
            profile.output_path = output.clone();
            assert_eq!(
                ClipSource::open(&output, profile).unwrap().canvas(),
                (320, height)
            );
        }
    }

    fn config() -> DirectRecordingConfig {
        DirectRecordingConfig {
            format: ExportFormat::Mp4,
            region: RecordingRegion::new(0, 0, 4, 4),
            capture_fps: 30,
            output_fps: 30,
            mouse_effects_fps: 60,
            loop_animated_images: true,
            show_cursor: true,
            show_keyboard: true,
            ..DirectRecordingConfig::audio_only(PathBuf::from("recording.mp4"))
        }
    }

    #[test]
    fn follow_mouse_live_viewport_reprojects_effects_without_changing_output_or_keys() {
        let mut config = config();
        config.follow_mouse = true;
        config.region = RecordingRegion::new(-200, 10, 100, 100);
        let mut state = VisualCompositor::new((200, 200));
        state.configure_follow_mouse(&config).unwrap();
        assert_eq!(state.project_mouse_observation((-150, 60)), (50, 50));
        state.input_effects.click(RenderClick {
            timestamp_ms: 10,
            x: 50,
            y: 50,
            button: crate::mouse_hook::ObservedMouseButton::Left,
        });
        state
            .input_effects
            .trail
            .observe(Some((50, 50)), (100, 100), (200, 200), 10);
        state.input_effects.pending_keys.push_back(KeyEvent {
            action: KeyAction::Plain,
            at_ms: 10,
            key: 0x41,
            down: true,
            label: "A".into(),
            modifiers: vec![],
        });
        let transform = snow_media::geometry::DesktopTransform::new(
            snow_media::geometry::DesktopRect {
                space: state.pointer_viewport.unwrap().0.space,
                x: -150.0,
                y: 30.0,
                width: 50.0,
                height: 50.0,
            },
            snow_media::geometry::PixelSize::new(50, 50).unwrap(),
        )
        .unwrap();
        state
            .update_pointer_viewport(&config, Some(transform), (50, 50))
            .unwrap();
        let click = &state.input_effects.clicks[0];
        assert_eq!((click.x, click.y, click.timestamp_ms), (0, 30, 10));
        assert_eq!(state.project_mouse_observation((-150, 60)), (0, 30));
        assert_eq!(state.output_size, (200, 200));
        assert_eq!(state.input_effects.pending_keys.len(), 1);
        // Reusing a frame/viewport must not reproject history a second time.
        state
            .update_pointer_viewport(&config, Some(transform), (50, 50))
            .unwrap();
        assert_eq!(state.input_effects.clicks[0].y, 30);
    }

    #[test]
    fn full_display_follow_preserves_edges_bars_and_cursor_through_handoffs() {
        use snow_media::geometry::{DesktopTransform, PixelSize};
        let mut config = config();
        config.follow_mouse = true;
        config.show_cursor = true;
        config.region = RecordingRegion::new(0, 0, 16, 12);
        config.mouse_click_rgba = [0; 4];
        config.mouse_trail_rgba = [0; 4];
        config.mouse_highlight_rgba = [0; 4];
        let mut state = VisualCompositor::new((16, 12));
        state.configure_follow_mouse(&config).unwrap();
        state.follow = Some(FollowViewport::FullDisplay);
        let black = [0, 0, 0, 255];
        let cursor_color = [254, 0, 125, 255];
        // Each corner has its own color. Exercise both forms of padding, enlargement,
        // reduction, and overwriting the old bars on return to the original display.
        for (width, height, expected) in [
            (16, 12, (0, 0, 16, 12)),
            (4, 6, (4, 0, 8, 12)),
            (32, 8, (0, 4, 16, 4)),
            (16, 12, (0, 0, 16, 12)),
        ] {
            let region = RecordingRegion::new(-100, 24, width, height);
            let transform = DesktopTransform::new(
                region.desktop_rect(),
                PixelSize::new(width, height).unwrap(),
            )
            .unwrap();
            state
                .update_pointer_viewport(&config, Some(transform), (width, height))
                .unwrap();
            let (left, top, w, h) = expected;
            assert_eq!(
                state.content,
                PixelRect {
                    x: left,
                    y: top,
                    width: w,
                    height: h
                }
            );
            let quadrant = |x, y, w, h| {
                [
                    if x < w / 2 { 30 } else { 200 },
                    if y < h / 2 { 50 } else { 220 },
                    80,
                    255,
                ]
            };
            let pixels = (0..height)
                .flat_map(|y| (0..width).flat_map(move |x| quadrant(x, y, width, height)))
                .collect();
            let frame = CapturedFrame::from(
                snow_capture::frame::Frame::from_rgba8(width, height, pixels).unwrap(),
            );
            let cursor = AttachedCursorSample {
                x: (width / 2) as i32,
                y: (height / 2) as i32,
                visible: true,
                shape: CursorShapeState::Embedded(CursorShape::from_rgba(
                    0,
                    0,
                    1,
                    1,
                    CursorCompositionMode::AlphaBlend,
                    cursor_color.to_vec(),
                )),
            };
            let output = state
                .compose_with_cursor(&config, &frame, 0, Some(&cursor))
                .unwrap();
            let pixel = |x: u32, y: u32| {
                &output[((y * 16 + x) * 4) as usize..((y * 16 + x) * 4 + 4) as usize]
            };
            for y in 0..12 {
                for x in 0..16 {
                    if x < left || x >= left + w || y < top || y >= top + h {
                        assert_eq!(pixel(x, y), black, "bar at {x},{y}");
                    }
                }
            }
            for x in [0, w - 1] {
                for y in [0, h - 1] {
                    assert_eq!(
                        pixel(left + x, top + y),
                        quadrant(x, y, w, h),
                        "corner at {x},{y}"
                    );
                }
            }
            assert_eq!(pixel(left + w / 2, top + h / 2), cursor_color);
            state.rgba = output;
        }
    }

    #[test]
    fn follow_mouse_cursor_only_updates_wake_static_clamped_capture() {
        let mut config = config();
        config.follow_mouse = true;
        config.show_cursor = true;
        let mut latest = None;
        let sample = AttachedCursorSample {
            x: 10,
            y: 20,
            visible: true,
            shape: CursorShapeState::Unavailable,
        };
        assert!(admit_follow_cursor(&config, &mut latest, Some(&sample)));
        assert!(!admit_follow_cursor(&config, &mut latest, Some(&sample)));
        let moved = AttachedCursorSample {
            x: 11,
            ..sample.clone()
        };
        assert!(admit_follow_cursor(&config, &mut latest, Some(&moved)));
        config.show_cursor = false;
        config.mouse_trail_rgba = [255, 0, 0, 128];
        assert!(admit_follow_cursor(&config, &mut latest, Some(&sample)));
        config.mouse_trail_rgba = [0; 4];
        assert!(!admit_follow_cursor(&config, &mut latest, None));
        assert!(latest.is_none());
    }

    #[test]
    fn desktop_trail_crosses_viewport_between_two_outside_samples_and_respects_gaps() {
        let mut config = config();
        config.mouse_trail_rgba = [255, 64, 80, 255];
        config.follow_mouse = true;
        config.region = RecordingRegion::new(0, 0, 100, 100);
        let size = (100, 100);
        let mut compositor = VisualCompositor::new(size);
        compositor.configure_follow_mouse(&config).unwrap();
        let view = PointerViewport {
            desktop: config.region.desktop_rect(),
            content: pointer_rect(size),
        };
        compositor.input_effects.set_desktop_view(view, size, size);
        let observe = |compositor: &mut VisualCompositor, x, at_ms, break_before| {
            compositor.observe_mouse_position(
                &config,
                DesktopPointerSample {
                    position: Some((x, 50.25)),
                    at_ms,
                    cursor_visible: true,
                    break_before,
                },
            );
        };
        let render = |compositor: &mut VisualCompositor, now| {
            let mut pixels = vec![0; 100 * 100 * 4];
            compositor
                .input_effects
                .trail
                .draw(&mut pixels, size, now, config.mouse_trail_rgba);
            pixels
        };
        observe(&mut compositor, -90.0, 0, false);
        observe(&mut compositor, -50.0, 10, false);
        assert!(!compositor.has_active_animation(&config, 10));
        observe(&mut compositor, 350.0, 20, false);
        assert!(compositor.has_active_animation(&config, 20));
        let initial = render(&mut compositor, 20);
        assert!(
            initial
                .chunks_exact(4)
                .skip(50 * 100)
                .take(100)
                .all(|p| p[0] > 0)
        );
        let mut away = view;
        away.desktop.x += 500.375;
        away.desktop.width *= 0.75;
        for _ in 0..5 {
            compositor.input_effects.set_desktop_view(away, size, size);
            assert!(render(&mut compositor, 20).iter().all(|&v| v == 0));
            compositor.input_effects.set_desktop_view(view, size, size);
            assert_eq!(render(&mut compositor, 20), initial);
        }
        compositor.reset_mouse_position();
        observe(&mut compositor, -90.0, 30, false);
        observe(&mut compositor, 350.0, 40, true);
        assert!(!compositor.has_active_animation(&config, 40));
        assert!(render(&mut compositor, 40).iter().all(|&v| v == 0));
        compositor.input_effects.observe_desktop(
            DesktopPointerSample {
                position: None,
                at_ms: 41,
                cursor_visible: false,
                break_before: false,
            },
            true,
        );
        observe(&mut compositor, -90.0, 42, false);
        assert!(!compositor.has_active_animation(&config, 42));
    }

    #[test]
    fn follow_mouse_direct_recovers_a_clipped_pointer_on_pan() {
        let mut config = config();
        config.follow_mouse = true;
        config.region = RecordingRegion::new(0, 0, 100, 100);
        config.mouse_highlight_rgba = [255, 255, 0, 128];
        let size = (100, 100);
        let mut compositor = VisualCompositor::new(size);
        compositor.configure_follow_mouse(&config).unwrap();
        let origin = Instant::now();
        let mouse = MousePositionStream::from_test_positions([(origin, Some((150.0, 50.0)))]);
        let clock = RecordingClock::new(origin);
        let mut source = config.region.desktop_rect();
        for sample in mouse.take_through(&clock, Duration::ZERO, None) {
            compositor.input_effects.set_desktop_view(
                PointerViewport {
                    desktop: source,
                    content: pointer_rect(size),
                },
                size,
                size,
            );
            compositor.observe_mouse_position(&config, sample);
        }
        assert_eq!(compositor.highlight_position(None, size), None);

        source.x = 100.0;
        let transform = snow_media::geometry::DesktopTransform::new(
            source,
            snow_media::geometry::PixelSize::new(100, 100).unwrap(),
        )
        .unwrap();
        assert!(
            compositor
                .update_pointer_viewport(&config, Some(transform), size)
                .unwrap()
        );
        assert_eq!(compositor.highlight_position(None, size), Some((50, 50)));
        assert!(
            !compositor
                .update_pointer_viewport(&config, Some(transform), size)
                .unwrap()
        );
    }

    #[test]
    fn full_control_queue_rejects_transitions_and_still_admits_stop() {
        let session = DirectRecordingSession::create(config()).unwrap();
        let (sender, receiver) = crossbeam_channel::bounded(CONTROL_QUEUE_DEPTH);
        let origin = Instant::now();
        let clock = RecordingClock::new(origin);
        *session.control_clock.lock().unwrap() = Some(clock.clone());
        *session.runtime.lock().unwrap() = Some(RuntimeHandles {
            control_tx: sender.clone(),
            worker: std::thread::spawn(|| {
                Err(ScreenRecorderError::Encode("offscreen worker".into()))
            }),
            #[cfg(feature = "bench-synthetic-input")]
            synthetic: None,
        });
        session
            .state
            .store(state_to_u8(RecordingState::Running), Ordering::Release);
        for _ in 0..CONTROL_QUEUE_DEPTH {
            sender.try_send(ControlCommand::Pause(origin)).unwrap();
        }
        assert!(session.pause().is_err());
        assert_eq!(session.state(), RecordingState::Running);
        assert!(clock.is_active_at(Instant::now()));
        clock.controller().mark_pause(origin);
        session
            .state
            .store(state_to_u8(RecordingState::Paused), Ordering::Release);
        assert!(session.resume().is_err());
        assert_eq!(session.state(), RecordingState::Paused);
        assert!(!clock.is_active_at(Instant::now()));
        session.request_stop().unwrap();
        let stop = *session.stop_boundary.get().unwrap();
        assert_eq!(
            direct_termination(&session.cancellation, &session.stop_boundary),
            Some((stop, false))
        );
        assert_eq!(receiver.len(), CONTROL_QUEUE_DEPTH);
        assert!(session.resume().is_err());
    }

    #[test]
    fn drop_cancels_a_stalled_worker_independently_of_a_full_control_queue() {
        let session = DirectRecordingSession::create(config()).unwrap();
        let (sender, receiver) = crossbeam_channel::bounded(CONTROL_QUEUE_DEPTH);
        for _ in 0..CONTROL_QUEUE_DEPTH {
            sender
                .try_send(ControlCommand::Pause(Instant::now()))
                .unwrap();
        }
        let cancel = session.cancellation.clone();
        let observed = Arc::new(AtomicBool::new(false));
        let worker_observed = Arc::clone(&observed);
        *session.runtime.lock().unwrap() = Some(RuntimeHandles {
            control_tx: sender,
            worker: std::thread::spawn(move || {
                // A paused/stalled source does not drain the command queue.
                // Its independent terminal admission must still release Drop.
                while !cancel.is_canceled() {
                    std::thread::yield_now();
                }
                worker_observed.store(true, Ordering::Release);
                Err(ScreenRecorderError::Encode(
                    "offscreen canceled worker".into(),
                ))
            }),
            #[cfg(feature = "bench-synthetic-input")]
            synthetic: None,
        });
        session
            .state
            .store(state_to_u8(RecordingState::Paused), Ordering::Release);
        drop(session);
        assert!(observed.load(Ordering::Acquire));
        assert_eq!(receiver.len(), CONTROL_QUEUE_DEPTH);
    }

    #[test]
    fn direct_quality_reaches_export_config_and_rejects_out_of_range_values() {
        let mut value = config();
        value.quality = 37;
        assert_eq!(value.streaming_config().video.quality, 37);
        value.quality = 101;
        assert!(value.validate().is_err());
    }

    #[test]
    fn direct_capture_preserves_exclusions_and_bounds_input() {
        let mut value = config();
        value.excluded_windows = vec![7, 9].into();
        value.excluded_processes = vec![42].into();
        let options = capture::capture_options(&value);
        assert_eq!(options.excluded_windows, value.excluded_windows);
        assert_eq!(options.excluded_processes, value.excluded_processes);
        assert_eq!(options.workload, CaptureWorkload::Continuous);
        value.excluded_windows = vec![7; 4097].into();
        assert!(value.validate().is_err());
    }
    #[test]
    fn audio_gain_targets_survive_control_clones_and_reject_invalid_values() {
        let mut value = config();
        value.system_audio_gain_db = -24;
        value.microphone_gain_db = 24;
        let session = DirectRecordingSession::create(value.clone()).unwrap();
        let control = session.audio_control();
        assert_eq!(control.gain_db(AudioSourceKind::System), -24);
        assert_eq!(control.gain_db(AudioSourceKind::Microphone), 24);
        control.set_gain_db(AudioSourceKind::System, 6).unwrap();
        assert_eq!(session.audio_control().gain_db(AudioSourceKind::System), 6);
        value.system_audio_gain_db = -25;
        assert!(value.validate().is_err());
        value.system_audio_gain_db = 0;
        value.microphone_gain_db = 25;
        assert!(value.validate().is_err());
    }

    #[test]
    fn partial_composition_matches_full_restore_with_recycled_buffers_cursor_effect_expiry_and_geometry()
     {
        check_recycled_overlay_restoration(false);
    }

    #[test]
    fn webcam_retry_survives_a_missing_gpu_surface_until_submission() {
        let mut refresh = FrameRefresh::default();
        let mut overlay = snow_recording_effects::webcam::WebcamOverlay::default();
        let mut frame = snow_webcam::Frame {
            revision: 1,
            at: Instant::now(),
            size: 50,
            rgba: Arc::new([20, 80, 120, 255].repeat(50 * 50)),
        };
        let mut submitted = Vec::new();
        for slot in 0..6 {
            frame.at += Duration::from_millis(33);
            // The camera disconnects on slot 3. Both the image and its removal
            // must survive a failed allocation on an otherwise static desktop.
            let changed =
                overlay.prepare((slot < 3).then_some(&frame), Default::default(), (50, 50));
            if refresh.needed(changed, false) {
                refresh
                    .try_submit(false, || {
                        if matches!(slot, 0 | 3) {
                            return Ok(false);
                        }
                        submitted.push((slot, overlay.visible()));
                        Ok(true)
                    })
                    .unwrap();
            }
        }
        assert_eq!(submitted, [(1, true), (4, false)]);
    }

    #[test]
    fn webcam_disconnect_keeps_clean_screen_exporting_in_every_direct_format() {
        struct Camera(
            crossbeam_channel::Receiver<std::result::Result<snow_webcam::RawFrame, String>>,
        );
        impl snow_webcam::CameraBackend for Camera {
            fn poll(
                &mut self,
                timeout: Duration,
            ) -> std::result::Result<Option<snow_webcam::RawFrame>, String> {
                match self.0.recv_timeout(timeout) {
                    Ok(frame) => frame.map(Some),
                    Err(_) => Ok(None),
                }
            }
        }
        let directory = tempfile::tempdir().unwrap();
        for format in [
            ExportFormat::Mp4,
            ExportFormat::Gif,
            ExportFormat::Apng,
            ExportFormat::Webp,
        ] {
            let (sender, receiver) = crossbeam_channel::bounded(1);
            let source = snow_webcam::Source::with_backend(
                snow_webcam::CaptureOptions { size: 50, fps: 10 },
                move |_| Ok(Box::new(Camera(receiver.clone()))),
            )
            .unwrap();
            let mut settings = config();
            settings.region.width = 240;
            settings.region.height = 180;
            settings.maximum_width = None;
            settings.maximum_height = None;
            settings.output_fps = 10;
            settings.capture_fps = 10;
            settings.format = format;
            settings.output_path = directory
                .path()
                .join(format!("camera.{}", format.file_extension()));
            settings.prefer_hardware_encoder = false;
            settings.enable_microphone = false;
            settings.enable_system_audio = false;
            settings.show_cursor = false;
            settings.keyboard = None;
            settings.mouse_click_rgba = [0; 4];
            settings.mouse_trail_rgba = [0; 4];
            let style = snow_webcam::WebcamStyle {
                size: 50,
                shape: snow_webcam::WebcamShape::Circle,
                orientation: snow_webcam::WebcamOrientation::MirroredClockwise90,
                offset_left: 17,
                offset_bottom: 31,
            };
            settings.webcam = Some(snow_webcam::Config {
                source: source.clone(),
                style,
            });
            let _capture = crate::webcam::CaptureLease::new(&settings);
            sender
                .send(Ok(snow_webcam::RawFrame {
                    width: 50,
                    height: 50,
                    stride: 200,
                    rgba: [240, 10, 10, 255].repeat(50 * 50),
                    at: Instant::now(),
                }))
                .unwrap();
            let deadline = Instant::now() + Duration::from_secs(3);
            while source.snapshot(Instant::now()).frame.is_none() {
                assert!(Instant::now() < deadline);
                std::thread::yield_now();
            }
            let original = [20, 40, 60, 255].repeat(240 * 180);
            let frame: CapturedFrame =
                snow_capture::frame::Frame::from_rgba8(240, 180, original.clone())
                    .unwrap()
                    .into();
            let mut compositor = VisualCompositor::new((240, 180));
            compositor.webcam.prepare(
                source.snapshot(Instant::now()).frame.as_deref(),
                style,
                (240, 180),
            );
            let first = compositor
                .compose_with_cursor(&settings, &frame, 0, None)
                .unwrap();
            assert_eq!(&first[(124 * 240 + 42) * 4..][..4], &[240, 10, 10, 255]);
            let mut encoder = StreamingEncoder::builder(settings.streaming_config())
                .create()
                .unwrap();
            encoder.push_rgba_frame_at_pts(0, &first).unwrap();
            compositor.rgba = first;
            sender.send(Err("device disconnected".into())).unwrap();
            while source.snapshot(Instant::now()).error.is_none() {
                assert!(Instant::now() < deadline);
                std::thread::yield_now();
            }
            assert!(compositor.webcam.prepare(
                source.snapshot(Instant::now()).frame.as_deref(),
                style,
                (240, 180)
            ));
            let clean = compositor
                .compose_with_cursor(&settings, &frame, 100, None)
                .unwrap();
            assert_eq!(
                clean, original,
                "{format:?}: camera failure must restore the screen"
            );
            encoder.push_rgba_frame_at_pts(1, &clean).unwrap();
            encoder.finish_at_duration_ms(200).unwrap();
            assert!(std::fs::metadata(&settings.output_path).unwrap().len() > 50);
        }
    }

    #[test]
    fn restoration_waits_out_short_repeats_and_survives_a_long_hold() {
        let config = config();
        let size = (8, 6);
        let mut compositor = VisualCompositor::new(size);
        compositor.restoration_only = true;
        let mut timestamp = 0;
        for (value, frames) in [(42, 2), (81, 3), (96, 300), (70, 1), (28, 5)] {
            let pixels = [value, 43, 135, 255].repeat(8 * 6);
            let frame = CapturedFrame::from(
                snow_capture::frame::Frame::from_rgba8(8, 6, pixels.clone()).unwrap(),
            );
            // Offscreen frames all have sequence zero. Simulate a new capture.
            compositor.background_key = None;
            for index in 0..frames {
                let output = compositor.compose(&config, &frame, timestamp).unwrap();
                assert_eq!(output, pixels);
                assert_eq!(compositor.output_history.is_some(), index >= 3);
                compositor.rgba = output;
                compositor.buffer_history = compositor.output_history.take();
                timestamp += 17;
            }
        }
    }

    #[test]
    fn restoration_rejects_stale_storage_and_invalidates_on_backend_or_viewport_change() {
        let output = (8, 6);
        let source = (12, 9);
        let mut compositor = VisualCompositor::new(output);
        compositor.restoration_only = true;
        let config = config();
        let frame = |value| {
            CapturedFrame::from(
                snow_capture::frame::Frame::from_rgba8(12, 9, vec![value; 12 * 9 * 4]).unwrap(),
            )
        };
        let mut pixels = compositor.compose(&config, &frame(23), 0).unwrap();
        for (step, value) in [23, 23, 79, 147, 147].into_iter().enumerate() {
            if step == 0 || step == 4 {
                // Reach the tracking threshold before exercising the guard.
                for _ in 0..2 {
                    compositor.rgba = pixels;
                    pixels = compositor
                        .compose(&config, &frame(value), step as u64)
                        .unwrap();
                }
            }
            // Offscreen frames default to Auto, configuration 0 and sequence 0.
            // Simulate a returning buffer with incomplete or unrelated contents.
            pixels.fill(0xa5);
            let mut generation = compositor.background_generation;
            match step {
                0 => generation -= 1,
                1 => pixels.clear(),
                2 => {
                    compositor.background_key.as_mut().unwrap().backend =
                        CaptureBackendKind::WindowsGraphicsCapture
                }
                3 => compositor.background_key.as_mut().unwrap().configuration += 1,
                _ => compositor.restoration_domain = Some(ResizeFrameDomain { source, output }),
            }
            compositor.rgba = pixels;
            compositor.buffer_history = Some(History {
                generation,
                overlays: Rows::new(output),
            });
            pixels = compositor
                .compose(&config, &frame(value), step as u64 + 1)
                .unwrap();
            assert_eq!(pixels, vec![value; 8 * 6 * 4], "step {step}");
            assert_eq!(compositor.output_history.is_some(), step <= 1);
        }
    }

    #[test]
    fn tracked_cursor_restores_clipped_cached_and_masked_pixels_inside_fitted_content() {
        let size = (37, 29);
        let content = PixelRect {
            x: 5,
            y: 3,
            width: 27,
            height: 23,
        };
        let source = (41, 35);
        let background = [13, 29, 75, 255].repeat((size.0 * size.1) as usize);
        let mut pixels = background.clone();
        let mut rows = Rows::new(size);
        let shape = CursorShape::from_rgba(
            3,
            2,
            8,
            6,
            CursorCompositionMode::MaskedColor,
            [99, 55, 42, 0, 123, 210, 51, 255].repeat(24),
        );
        let mut retained = None;
        for (index, (x, y)) in [(0, 0), (40, 34), (0, 34), (40, 0), (19, 15), (-20, 40)]
            .into_iter()
            .enumerate()
        {
            let cursor = AttachedCursorSample {
                x,
                y,
                visible: true,
                shape: if index == 0 {
                    CursorShapeState::Embedded(shape.clone())
                } else {
                    CursorShapeState::Cached(shape.shape_id)
                },
            };
            draw_cursor_in(
                &mut pixels,
                size,
                content,
                source,
                &cursor,
                &mut retained,
                Some(&mut rows),
            );
            assert_eq!(pixels != background, index < 5);
            rows.restore_and_clear(&background, &mut pixels);
            assert_eq!(pixels, background, "cursor at {x},{y}");
        }
    }

    #[test]
    fn restoration_only_matches_full_pixels_and_skips_history_on_changed_backgrounds() {
        check_recycled_overlay_restoration(true);
    }

    fn check_recycled_overlay_restoration(restoration_only: bool) {
        for source in [(320, 180), (240, 135), (160, 90), (253, 143)] {
            check_recycled_overlay_at_size(restoration_only, source);
        }
    }

    fn check_recycled_overlay_at_size(restoration_only: bool, initial_source: (u32, u32)) {
        let output = (160, 90);
        let mut config = config();
        config.mouse_highlight_rgba = [255, 255, 0, 128];
        config.mouse_trail_rgba = [255, 85, 0, 255];
        config.mouse_click_rgba = [255, 0, 0, 255];
        let mut full = VisualCompositor::new(output);
        let mut partial = VisualCompositor::new(output);
        partial.partial = !restoration_only;
        partial.restoration_only = restoration_only;
        for compositor in [&mut full, &mut partial] {
            compositor.input_effects.keyboard = Some(KeyboardOverlay::new(
                output,
                Box::new(KeyboardTestRasterizer),
            ));
            compositor.input_effects.pending_keys.push_back(KeyEvent {
                action: KeyAction::Plain,
                at_ms: 0,
                key: 65,
                down: true,
                label: "A".into(),
                modifiers: vec![],
            });
            compositor.input_effects.pending_keys.push_back(KeyEvent {
                action: KeyAction::Plain,
                at_ms: 150,
                key: 65,
                down: false,
                label: "A".into(),
                modifiers: vec![],
            });
            compositor.input_effects.clicks.push_back(RenderClick {
                timestamp_ms: 50,
                x: 50,
                y: 40,
                button: ObservedMouseButton::Left,
            });
        }
        let mut recycled: VecDeque<VideoBuffer> = (0..3).map(|_| VideoBuffer::default()).collect();
        for (index, timestamp) in [0, 33, 66, 100, 150, 250, 400, 600, 1800, 2000, 2200, 2400]
            .into_iter()
            .enumerate()
        {
            let source = if index < 9 {
                initial_source
            } else {
                (181, 321)
            };
            let pixels: Vec<_> = (0..source.0 * source.1 * 4)
                .map(|value| (value % 251) as u8)
                .collect();
            let frame = CapturedFrame::from(
                snow_capture::frame::Frame::from_rgba8(source.0, source.1, pixels).unwrap(),
            );
            let cursor = AttachedCursorSample {
                x: 10 + index as i32 * 15,
                y: 40,
                visible: true,
                shape: CursorShapeState::Embedded(CursorShape {
                    shape_id: CursorShapeId::from_raw(1),
                    hotspot_x: 2,
                    hotspot_y: 2,
                    width: 8,
                    height: 8,
                    composition_mode: CursorCompositionMode::MaskedColor,
                    shape_rgba: vec![125; 8 * 8 * 4].into(),
                }),
            };
            let old = recycled.pop_front().unwrap();
            partial.rgba = old.pixels;
            partial.buffer_history = old.history;
            if index == 8 {
                // Pause/resume discards the background and all cached image history.
                full.background_key = None;
                partial.background_key = None;
            }
            let cursor = (index < 7).then_some(&cursor);
            let webcam = snow_webcam::Frame {
                revision: index as u64 + 1,
                at: Instant::now(),
                size: 50,
                rgba: Arc::new([25, 180, index as u8 * 20, 255].repeat(50 * 50)),
            };
            for compositor in [&mut full, &mut partial] {
                compositor.webcam.prepare(
                    (index < 7).then_some(&webcam),
                    snow_webcam::WebcamStyle {
                        size: 50,
                        shape: snow_webcam::WebcamShape::Circle,
                        ..Default::default()
                    },
                    output,
                );
            }
            let expected = full
                .compose_with_cursor(&config, &frame, timestamp, cursor)
                .unwrap();
            let actual = partial
                .compose_with_cursor(&config, &frame, timestamp, cursor)
                .unwrap();
            assert_eq!(actual, expected, "frame {index}, timestamp {timestamp}");
            if source == output {
                assert!(partial.background.is_empty());
                assert!(
                    frame
                        .as_rgba_bytes()
                        .iter()
                        .enumerate()
                        .all(|(i, &v)| v == (i % 251) as u8)
                );
            }
            if restoration_only {
                assert_eq!(
                    partial.output_history.is_none(),
                    !(3..8).contains(&index),
                    "tracking requires a sustained hold and resets on pause or geometry change",
                );
            }
            recycled.push_back(VideoBuffer {
                pixels: actual,
                history: partial.output_history.take(),
            });
            full.rgba = expected;
        }
    }

    #[test]
    fn direct_config_rejects_incomplete_caps_and_wrong_extension() {
        let mut value = config();
        value.maximum_width = Some(1920);
        assert!(value.validate().is_err());
        value.maximum_height = Some(1080);
        assert!(value.validate().is_ok());
        value.output_path = PathBuf::from("recording.gif");
        assert!(value.validate().is_err());
    }

    #[test]
    fn cursor_attachment_is_unneeded_for_clicks_without_cursor_or_trail() {
        let mut config = config();
        for show in [false, true] {
            for trail in [0, 255] {
                for clicks in [0, 255] {
                    config.show_cursor = show;
                    config.mouse_trail_rgba[3] = trail;
                    config.mouse_click_rgba[3] = clicks;
                    assert_eq!(config.needs_cursor_observations(), show || trail != 0);
                }
            }
        }
    }

    #[test]
    fn automatic_thread_cap_is_limited_to_the_validated_live_configuration() {
        assert!((1..=2).contains(&config().streaming_config().encode_threads));
        for variant in 0..5 {
            let mut other = config();
            match variant {
                0 => other.output_fps = 60,
                1 => other.region = RecordingRegion::new(0, 0, 3840, 2160),
                2 => other.codec = VideoCodec::H265,
                3 => other.prefer_hardware_encoder = true,
                _ => other.preset = VideoEncodingSpeed::Medium,
            }
            assert_eq!(other.streaming_config().encode_threads, 0);
        }
        for format in [ExportFormat::Gif, ExportFormat::Apng, ExportFormat::Webp] {
            let mut other = config();
            other.format = format;
            assert_eq!(other.streaming_config().encode_threads, 0);
        }
    }

    #[test]
    fn resize_workers_require_the_validated_geometry_and_available_workers() {
        let mut value = config();
        value.region = RecordingRegion::new(0, 0, 3840, 2160);
        value.maximum_width = Some(1920);
        value.maximum_height = Some(1080);
        let expected = if DirectRecordingConfig::available_physical_workers() >= 2
            && std::thread::available_parallelism().is_ok_and(|value| value.get() >= 4)
        {
            2
        } else {
            0
        };
        assert_eq!(value.automatic_resize_threads(), expected);
        let mut session = DirectRecordingSession::create(value.clone()).unwrap();
        assert_eq!(session.resize_threads, expected);
        session.set_resize_threads(1).unwrap();
        assert_eq!(session.resize_threads, 1);
        assert!(session.set_resize_threads(5).is_err());
        value.output_fps = 60;
        assert_eq!(value.automatic_resize_threads(), 0);
        value.output_fps = 30;
        value.region = RecordingRegion::new(0, 0, 1920, 1080);
        assert_eq!(value.automatic_resize_threads(), 0);
        value.maximum_width = Some(960);
        value.maximum_height = Some(540);
        assert_eq!(value.automatic_resize_threads(), 0);
    }

    #[test]
    fn explicit_processing_overrides_do_not_retune_other_policies() {
        let mut value = config();
        value.region = RecordingRegion::new(0, 0, 3840, 2160);
        value.maximum_width = Some(1920);
        value.maximum_height = Some(1080);
        let mut session = DirectRecordingSession::create(value).unwrap();
        let resize = session.resize_threads;
        let aligned = session.align_capture;
        assert!(!session.encode_threads_explicit);
        assert!((1..=2).contains(&session.encoder_config().encode_threads));
        for count in [1, 2, 4, 0] {
            session.set_encode_threads(count).unwrap();
            assert_eq!(session.encode_threads, count);
            assert_eq!(session.encoder_config().encode_threads, count);
            assert_eq!(session.resize_threads, resize);
            assert_eq!(session.align_capture, aligned);
        }
        session.set_resize_threads(4).unwrap();
        assert_eq!(session.encode_threads, 0);
        assert_eq!(session.align_capture, aligned);
        session.set_aligned_capture(!aligned).unwrap();
        assert_eq!(session.resize_threads, 4);
        assert_eq!(session.encode_threads, 0);
    }

    #[test]
    fn automatic_fallback_policy_is_separate_and_never_replaces_an_explicit_override() {
        for preferred in [false, true] {
            let mut value = config();
            value.prefer_hardware_encoder = preferred;
            let mut session = DirectRecordingSession::create(value).unwrap();
            assert_eq!(session.software_fallback_threads(), preferred.then_some(0));
            for threads in [1, 2, 4, 0] {
                session.set_encode_threads(threads).unwrap();
                assert_eq!(session.software_fallback_threads(), None);
                assert_eq!(session.encoder_config().encode_threads, threads);
            }
        }
    }

    #[test]
    fn resolved_resize_policy_uses_opened_encoder_and_preserves_overrides() {
        let mut value = config();
        value.region = RecordingRegion::new(0, 0, 3840, 2160);
        value.maximum_width = Some(1920);
        value.maximum_height = Some(1080);
        value.capture_fps = 60;
        value.output_fps = 60;
        for preferred in [false, true] {
            value.prefer_hardware_encoder = preferred;
            for opened in [("libx264", false), ("h264_mf", true)] {
                assert_eq!(
                    value.resize_policy(false, opened, 12),
                    Some(ResizePolicy::DxgiOnly)
                );
                for count in [0, 1, 2, 4] {
                    let mut session = DirectRecordingSession::create(value.clone()).unwrap();
                    session.set_resize_threads(count).unwrap();
                    assert_eq!(
                        value.resize_policy(session.resize_threads_explicit, opened, 12),
                        None
                    );
                    assert_eq!(session.resize_threads, count);
                }
            }
        }
        for opened in [
            ("libopenh264", false),
            ("h264_mf", false),
            ("libx264", true),
            ("h264_nvenc", true),
        ] {
            assert_eq!(value.resize_policy(false, opened, 12), None);
        }
        assert_eq!(value.resize_policy(false, ("libx264", false), 3), None);
        for unsupported in [
            DirectRecordingConfig {
                capture_fps: 30,
                ..value.clone()
            },
            DirectRecordingConfig {
                output_fps: 30,
                ..value.clone()
            },
            DirectRecordingConfig {
                region: RecordingRegion::new(0, 0, 2160, 3840),
                ..value.clone()
            },
            DirectRecordingConfig {
                maximum_width: Some(1280),
                maximum_height: Some(720),
                ..value.clone()
            },
            DirectRecordingConfig {
                format: ExportFormat::Gif,
                ..value.clone()
            },
        ] {
            assert_eq!(
                unsupported.resize_policy(false, ("libx264", false), 12),
                None
            );
        }
        let mut session = DirectRecordingSession::create(value).unwrap();
        assert!(!session.resize_threads_explicit);
        session.set_resize_threads(0).unwrap();
        assert!(
            session.resize_threads_explicit,
            "an explicit serial override must survive policy selection"
        );
    }

    #[test]
    #[cfg(all(windows, target_arch = "x86_64"))]
    fn large_general_resize_policy_limits_workers_and_excludes_fast_or_constrained_paths() {
        let mut value = config();
        value.region = RecordingRegion::new(-50, 24, 3712, 2088);
        value.maximum_width = Some(2560);
        value.maximum_height = Some(1440);
        value.capture_fps = 60;
        value.output_fps = 60;
        let encoder = ("libx264", false);
        for backend in [
            CaptureBackendKind::Auto,
            CaptureBackendKind::WindowsGraphicsCapture,
            CaptureBackendKind::DxgiDuplication,
        ] {
            value.capture_backend = backend;
            assert_eq!(
                value.resize_policy(false, encoder, 12),
                Some(ResizePolicy::Windows)
            );
        }
        assert_eq!(ResizePolicy::Windows.workers(), 2);
        assert_eq!(value.resize_policy(false, encoder, 11), None);
        assert_eq!(value.resize_policy(true, encoder, 12), None);
        assert_eq!(value.resize_policy(false, ("h264_mf", true), 12), None);
        for other in [
            DirectRecordingConfig {
                region: RecordingRegion::new(0, 0, 3840, 2160),
                ..value.clone()
            },
            DirectRecordingConfig {
                region: RecordingRegion::new(0, 0, 2560, 1440),
                ..value.clone()
            },
            DirectRecordingConfig {
                region: RecordingRegion::new(0, 0, 3200, 1800),
                ..value.clone()
            },
            DirectRecordingConfig {
                maximum_width: Some(1920),
                maximum_height: Some(1080),
                ..value.clone()
            },
            DirectRecordingConfig {
                maximum_width: None,
                maximum_height: None,
                ..value.clone()
            },
            DirectRecordingConfig {
                output_fps: 30,
                ..value.clone()
            },
            DirectRecordingConfig {
                prefer_hardware_encoder: true,
                ..value.clone()
            },
            DirectRecordingConfig {
                codec: VideoCodec::H265,
                ..value.clone()
            },
            DirectRecordingConfig {
                follow_mouse: true,
                ..value.clone()
            },
            DirectRecordingConfig {
                animation_source: true,
                ..value.clone()
            },
        ] {
            assert!(other.resize_policy(false, encoder, 12).is_none());
        }
    }

    #[test]
    fn webcam_software_policies_respect_capacity_format_and_opened_encoder() {
        let mut value = config();
        value.region = RecordingRegion::new(0, 0, 1920, 1080);
        let software = ("libx264", false);
        assert_eq!(value.restoration_domain().is_some(), cfg!(windows));
        assert_eq!(value.webcam_conversion_threads(software, 16), 0);
        value.webcam = Some(snow_webcam::Config {
            source: snow_webcam::Source::with_backend(
                snow_webcam::CaptureOptions { size: 150, fps: 30 },
                |_| unreachable!(),
            )
            .unwrap(),
            style: Default::default(),
        });
        assert_eq!(value.restoration_domain().is_some(), cfg!(windows));
        for (cores, workers) in [(1, 0), (5, 0), (6, 2), (11, 2), (12, 4), (16, 4)] {
            assert_eq!(value.webcam_conversion_threads(software, cores), workers);
        }
        for opened in [("libopenh264", false), ("h264_mf", true), ("libx264", true)] {
            assert_eq!(value.webcam_conversion_threads(opened, 16), 0);
        }
        value.output_fps = 60;
        assert_eq!(value.webcam_conversion_threads(software, 16), 0);
        value.output_fps = 24;
        value.region = RecordingRegion::new(0, 0, 640, 480);
        assert_eq!(value.webcam_conversion_threads(software, 16), 0);
        assert_eq!(value.restoration_domain().is_some(), cfg!(windows));
        value.format = ExportFormat::Gif;
        assert!(value.restoration_domain().is_none());
    }

    #[test]
    #[cfg(windows)]
    fn restoration_policy_uses_actual_capture_and_matching_rgba_geometry() {
        let mut value = config();
        value.region = RecordingRegion::new(0, 0, 3840, 2160);
        value.maximum_width = Some(1920);
        value.maximum_height = Some(1080);
        for (backend, rate, codec, hardware) in [
            (CaptureBackendKind::Auto, 60, VideoCodec::H264, true),
            (
                CaptureBackendKind::WindowsGraphicsCapture,
                24,
                VideoCodec::H264,
                false,
            ),
            (
                CaptureBackendKind::DxgiDuplication,
                30,
                VideoCodec::H265,
                false,
            ),
            (
                CaptureBackendKind::WindowsGraphicsCapture,
                120,
                VideoCodec::H265,
                true,
            ),
        ] {
            value.capture_backend = backend;
            value.prefer_hardware_encoder = hardware;
            value.codec = codec;
            value.capture_fps = rate;
            value.output_fps = rate;
            let domain = value.restoration_domain().unwrap();
            assert_eq!(domain.source, (3840, 2160));
            assert_eq!(domain.output, (1920, 1080));
        }
        let domain = value.restoration_domain().unwrap();
        for backend in [
            CaptureBackendKind::DxgiDuplication,
            CaptureBackendKind::WindowsGraphicsCapture,
        ] {
            assert!(domain.permits_windows_backend(backend, domain.source, domain.output));
            assert!(!domain.permits_windows_backend(backend, (2160, 3840), domain.output));
            assert!(!domain.permits_windows_backend(backend, domain.source, (1280, 720)));
        }
        for backend in [
            CaptureBackendKind::Auto,
            CaptureBackendKind::Gdi,
            CaptureBackendKind::ScreenCaptureKit,
        ] {
            assert!(!domain.permits_windows_backend(backend, domain.source, domain.output));
        }
    }

    #[test]
    fn resize_domain_requires_actual_backend_and_exact_frame_geometry() {
        let domain = ResizeFrameDomain {
            source: (3840, 2160),
            output: (1920, 1080),
        };
        assert!(domain.permits(
            CaptureBackendKind::DxgiDuplication,
            domain.source,
            domain.output
        ));
        for backend in [
            CaptureBackendKind::Auto,
            CaptureBackendKind::WindowsGraphicsCapture,
            CaptureBackendKind::Gdi,
        ] {
            assert!(!domain.permits(backend, domain.source, domain.output));
        }
        for geometry in [(2160, 3840), (1920, 1080), (3839, 2160), (0, 0)] {
            assert!(!domain.permits(CaptureBackendKind::DxgiDuplication, geometry, domain.output));
        }
        assert!(!domain.permits(
            CaptureBackendKind::DxgiDuplication,
            domain.source,
            (1280, 720)
        ));
    }

    #[test]
    fn automatic_resize_pool_failure_keeps_serial_recording_and_respects_overrides() {
        let fail = |workers| {
            assert_eq!(workers, 2);
            Err(ScreenRecorderError::Encode(
                "injected resize pool failure".into(),
            ))
        };
        assert!(initial_resize_pool(2, false, fail).unwrap().is_none());
        assert!(initial_resize_pool(2, true, fail).is_err());
        for count in [0, 1] {
            assert!(
                initial_resize_pool(count, true, |_| unreachable!())
                    .unwrap()
                    .is_none()
            );
        }
    }

    #[test]
    fn guarded_resize_pool_preserves_pixels_and_serial_fallback_without_reallocation() {
        let value = config();
        let mut compositor = VisualCompositor::new((7, 5));
        compositor.resize_domain = Some((
            ResizeFrameDomain {
                source: (14, 10),
                output: (7, 5),
            },
            ResizePolicy::DxgiOnly,
        ));
        compositor.resize_pool = Some(
            rayon::ThreadPoolBuilder::new()
                .num_threads(4)
                .build()
                .unwrap(),
        );
        let mut serial = VisualCompositor::new((7, 5));
        // Offscreen frames carry an unknown backend, which must remain serial
        // even when their geometry matches a prepared automatic pool.
        for (width, height) in [(14, 10), (7, 5), (10, 14), (14, 10)] {
            let pixels = (0..width * height * 4)
                .map(|i| (i * 37 % 251) as u8)
                .collect();
            let frame = CapturedFrame::from(
                snow_capture::frame::Frame::from_rgba8(width, height, pixels).unwrap(),
            );
            let actual = compositor.compose(&value, &frame, 0).unwrap();
            let expected = serial.compose(&value, &frame, 0).unwrap();
            assert_eq!(actual, expected);
            assert_eq!(compositor.effective_resize_threads, 1);
            assert_eq!(
                compositor
                    .resize_pool
                    .as_ref()
                    .unwrap()
                    .current_num_threads(),
                4
            );
            compositor.rgba = actual;
            serial.rgba = expected;
        }
        // An explicit pool has no domain restriction and still selects four
        // workers for caller-provided frames.
        compositor.resize_domain = None;
        let frame = CapturedFrame::from(
            snow_capture::frame::Frame::from_rgba8(14, 10, vec![23; 14 * 10 * 4]).unwrap(),
        );
        compositor.compose(&value, &frame, 0).unwrap();
        assert_eq!(compositor.effective_resize_threads, 4);
    }

    #[test]
    fn wgc_resize_keeps_working_pool_when_dxgi_workers_cannot_start() {
        use CaptureBackendKind::{DxgiDuplication, WindowsGraphicsCapture};

        let mut pool = open_resize_pool(2).unwrap();
        let mut backend = WindowsGraphicsCapture;
        update_wgc_resize_pool(&mut backend, DxgiDuplication, &mut pool, |workers| {
            assert_eq!(workers, 4);
            Err(ScreenRecorderError::Encode("worker unavailable".into()))
        });
        update_wgc_resize_pool(&mut backend, DxgiDuplication, &mut pool, |_| {
            panic!("retried the failed allocation on the next DXGI frame")
        });
        assert_eq!(pool.install(rayon::current_num_threads), 2);

        update_wgc_resize_pool(&mut backend, WindowsGraphicsCapture, &mut pool, |_| {
            panic!("replaced the existing two-worker pool")
        });
        update_wgc_resize_pool(&mut backend, DxgiDuplication, &mut pool, open_resize_pool);
        assert_eq!(pool.current_num_threads(), 4);
        update_wgc_resize_pool(
            &mut backend,
            WindowsGraphicsCapture,
            &mut pool,
            open_resize_pool,
        );
        assert_eq!(pool.current_num_threads(), 2);
    }

    #[test]
    #[cfg(windows)]
    fn native_overlay_restoration_uses_output_area_and_excludes_animation() {
        let mut value = config();
        value.capture_fps = 60;
        value.output_fps = 60;
        for (width, height) in [(3840, 2160), (1920, 1080), (720, 1280)] {
            value.region = RecordingRegion::new(0, 0, width, height);
            assert!(value.restoration_domain().is_some());
        }
        value.animation_source = true;
        assert!(value.restoration_domain().is_none());
        value.animation_source = false;
        value.region = RecordingRegion::new(0, 0, 1278, 720);
        assert!(value.restoration_domain().is_none());
    }

    #[test]
    fn precise_timer_depends_on_capture_work_and_format() {
        let mut value = config();
        value.region = RecordingRegion::new(0, 0, 2560, 1440);
        value.capture_fps = 60;
        assert!(value.needs_precise_timer(false));
        value.region = RecordingRegion::new(0, 0, 3840, 2160);
        value.maximum_width = Some(1920);
        value.maximum_height = Some(1080);
        assert!(value.needs_precise_timer(false));
        value.capture_fps = 30;
        assert!(!value.needs_precise_timer(false));
        value.capture_fps = 120;
        value.maximum_width = None;
        value.maximum_height = None;
        value.region = RecordingRegion::new(0, 0, 1920, 1080);
        assert!(value.high_readback_rate());
        assert!(value.needs_precise_timer(false));
        value.region = RecordingRegion::new(0, 0, 2560, 1440);
        assert!(!value.needs_precise_timer(false));
        value.region = RecordingRegion::new(0, 0, 3840, 2160);
        value.capture_fps = 60;
        assert!(!value.needs_precise_timer(false));
        assert!(value.needs_precise_timer(true));
        value.capture_fps = 15;
        assert!(!value.needs_precise_timer(true));
        value.capture_fps = 30;
        value.region = RecordingRegion::new(0, 0, 1920, 1080);
        assert!(value.needs_precise_timer(false));
        value.format = ExportFormat::Gif;
        assert!(!value.needs_precise_timer(false));
        assert!(!value.needs_precise_timer(true));
    }

    #[test]
    fn capture_alignment_default_is_limited_to_the_measured_clock_and_capture_path() {
        let mut value = config();
        value.region = RecordingRegion::new(0, 0, 3840, 2160);
        value.maximum_width = Some(1920);
        value.maximum_height = Some(1080);
        let expected = value.automatic_resize_threads() == 2;
        assert_eq!(value.aligned_capture(), expected);
        let mut session = DirectRecordingSession::create(value.clone()).unwrap();
        assert_eq!(session.align_capture, expected);
        session.set_aligned_capture(false).unwrap();
        assert!(!session.align_capture);
        value.capture_fps = 20;
        assert!(!value.aligned_capture());
        value.capture_fps = 60;
        value.output_fps = 60;
        assert!(!value.aligned_capture());
        value.capture_fps = 30;
        value.output_fps = 30;
        for backend in [
            CaptureBackendKind::WindowsGraphicsCapture,
            CaptureBackendKind::Gdi,
        ] {
            value.capture_backend = backend;
            assert!(!value.aligned_capture());
        }
    }

    #[cfg(windows)]
    #[test]
    fn wgc_alignment_uses_the_fixed_24fps_clock_and_preserves_explicit_free_pacing() {
        let mut value = config();
        value.capture_fps = 24;
        value.output_fps = 24;
        value.capture_backend = CaptureBackendKind::WindowsGraphicsCapture;
        value.maximum_width = Some(1920);
        value.maximum_height = Some(1080);
        for (width, height) in [(2560, 1440), (3840, 2160)] {
            value.region = RecordingRegion::new(0, 0, width, height);
            let mut session = DirectRecordingSession::create(value.clone()).unwrap();
            assert_eq!(session.align_capture, value.automatic_resize_threads() == 2);
            session.set_aligned_capture(false).unwrap();
            assert!(!session.align_capture);
        }
        for other in [
            DirectRecordingConfig {
                capture_backend: CaptureBackendKind::Gdi,
                ..value.clone()
            },
            DirectRecordingConfig {
                capture_fps: 30,
                ..value.clone()
            },
            DirectRecordingConfig {
                follow_mouse: true,
                ..value.clone()
            },
            DirectRecordingConfig {
                animation_source: true,
                ..value.clone()
            },
            DirectRecordingConfig {
                prefer_hardware_encoder: true,
                ..value.clone()
            },
            DirectRecordingConfig {
                region: RecordingRegion::new(0, 0, 5120, 2880),
                ..value.clone()
            },
            DirectRecordingConfig {
                maximum_width: None,
                maximum_height: None,
                ..value
            },
        ] {
            assert!(!other.aligned_capture());
        }
    }

    #[cfg(windows)]
    #[test]
    fn recording_stream_config_uses_the_requested_capture_rate() {
        for (backend, prefer_hardware) in [
            (CaptureBackendKind::DxgiDuplication, true),
            (CaptureBackendKind::WindowsGraphicsCapture, false),
        ] {
            let mut value = DirectRecordingConfig {
                region: RecordingRegion::new(0, 0, 3840, 2160),
                maximum_width: Some(1920),
                maximum_height: Some(1080),
                output_fps: 60,
                capture_backend: backend,
                prefer_hardware_encoder: prefer_hardware,
                ..config()
            };
            for fps in [30, 60, 90, 120] {
                value.capture_fps = fps;
                assert_eq!(capture::stream_config(&value, false).target_fps, fps);
            }
        }
    }

    #[cfg(windows)]
    #[test]
    fn wgc_software_threads_require_fixed_60_fps_and_preserve_explicit_resize() {
        let mut value = config();
        value.capture_backend = CaptureBackendKind::WindowsGraphicsCapture;
        value.region = RecordingRegion::new(0, 0, 3840, 2160);
        value.maximum_width = Some(1920);
        value.maximum_height = Some(1080);
        value.capture_fps = 60;
        value.output_fps = 60;
        let encoder = ("libx264", false);
        let enough_workers = DirectRecordingConfig::available_physical_workers() >= 12;
        let live_session = |config: &DirectRecordingConfig| {
            DirectRecordingSession::create(config.clone()).unwrap()
        };
        let mut session = live_session(&value);
        assert_eq!(value.streaming_config().encode_threads, 0);
        assert_eq!(
            session.encoder_config().encode_threads,
            if enough_workers { 8 } else { 0 }
        );
        for threads in [0, 4] {
            session.set_encode_threads(threads).unwrap();
            assert_eq!(session.encoder_config().encode_threads, threads);
        }
        let wgc = ResizePolicy::FollowBackend(CaptureBackendKind::WindowsGraphicsCapture);
        assert_eq!(value.resize_policy(false, encoder, 12), Some(wgc));
        assert_eq!(wgc.workers(), 2);
        assert_eq!(value.resize_policy(true, encoder, 12), None);
        assert_eq!(
            value.resize_policy(false, ("h264_mf", true), 12),
            Some(ResizePolicy::DxgiOnly)
        );
        let portrait = DirectRecordingConfig {
            region: RecordingRegion::new(0, 0, 2160, 3840),
            maximum_width: Some(1080),
            maximum_height: Some(1920),
            ..value.clone()
        };
        assert_eq!(portrait.resize_policy(false, encoder, 12), None);
        assert_eq!(live_session(&portrait).encoder_config().encode_threads, 0);
        let dxgi_portrait = DirectRecordingConfig {
            capture_backend: CaptureBackendKind::DxgiDuplication,
            ..portrait
        };
        assert_eq!(dxgi_portrait.resize_policy(false, encoder, 12), None);

        value.prefer_hardware_encoder = true;
        assert_eq!(live_session(&value).encoder_config().encode_threads, 0);
        assert_eq!(
            value.resize_policy(false, encoder, 12),
            Some(ResizePolicy::DxgiOnly)
        );
        value.prefer_hardware_encoder = false;
        value.follow_mouse = true;
        assert_eq!(live_session(&value).encoder_config().encode_threads, 0);
        assert_eq!(
            value.resize_policy(false, encoder, 12),
            Some(ResizePolicy::DxgiOnly)
        );
        value.follow_mouse = false;
        value.capture_fps = 30;
        value.output_fps = 30;
        assert_ne!(live_session(&value).encoder_config().encode_threads, 8);
        assert_eq!(value.resize_policy(false, encoder, 12), None);
    }

    #[test]
    fn composed_storage_never_accumulates_overlays_and_geometry_invalidates_plan() {
        let frame = snow_capture::frame::Frame::from_rgba8(4, 4, vec![90; 64]).unwrap();
        let frame = CapturedFrame::from(frame);
        let mut compositor = VisualCompositor::new((2, 2));
        let first = compositor.compose(&config(), &frame, 0).unwrap();
        assert_eq!(first, vec![90; 16]);
        compositor.rgba = first;
        compositor.rgba.fill(255);
        assert_eq!(
            compositor.compose(&config(), &frame, 33).unwrap(),
            vec![90; 16]
        );
        let changed = CapturedFrame::from(
            snow_capture::frame::Frame::from_rgba8(3, 5, vec![42; 60]).unwrap(),
        );
        assert_eq!(
            compositor.compose(&config(), &changed, 66).unwrap(),
            vec![42; 16]
        );
        compositor.background_key = None;
        let resumed = CapturedFrame::from(
            snow_capture::frame::Frame::from_rgba8(3, 5, vec![60; 60]).unwrap(),
        );
        assert_eq!(
            compositor.compose(&config(), &resumed, 100).unwrap(),
            vec![60; 16]
        );
    }

    #[test]
    fn no_overlay_composition_matches_restoration_across_recycled_buffers_and_geometry() {
        let mut without_cursor = config();
        without_cursor.show_cursor = false;
        let with_cursor = config(); // No cursor metadata: identical visible output.
        for output in [(7, 5), (5, 7), (2, 2), (1, 1)] {
            let mut direct = VisualCompositor::new(output);
            direct.direct_output = true;
            let mut restored = VisualCompositor::new(output);
            for (width, height) in [(14, 10), (7, 5), (13, 17), (14, 10)] {
                let pixels = (0..width * height * 4)
                    .map(|i| (i * 37 % 251) as u8)
                    .collect();
                let frame = CapturedFrame::from(
                    snow_capture::frame::Frame::from_rgba8(width, height, pixels).unwrap(),
                );
                let actual = direct.compose(&without_cursor, &frame, 33).unwrap();
                let expected = restored.compose(&with_cursor, &frame, 33).unwrap();
                assert_eq!(actual, expected);
                direct.rgba = actual;
                direct.rgba.fill(165);
                restored.rgba = expected;
            }
        }
    }

    #[test]
    fn source_coordinates_scale_into_output_space() {
        assert_eq!(scale_point(100, 50, (200, 100), (100, 50)), (50, 25));
    }

    #[test]
    fn downscaled_recording_preserves_thin_detail_at_both_pixel_phases() {
        let mut config = config();
        config.show_cursor = false;
        for horizontal in [false, true] {
            for phase in [0, 1] {
                let pixels = (0..16)
                    .flat_map(|i| {
                        let coordinate = if horizontal { i / 4 } else { i % 4 };
                        let value = if coordinate % 2 == phase { 0 } else { 255 };
                        [value, value, value, 255]
                    })
                    .collect();
                let frame: CapturedFrame = snow_capture::frame::Frame::from_rgba8(4, 4, pixels)
                    .unwrap()
                    .into();
                let mut compositor = VisualCompositor::new((2, 2));
                let output = compositor.compose(&config, &frame, 0).unwrap();
                // Point sampling made one phase disappear and the other fill
                // the frame. Each output pixel covers both source phases.
                assert_eq!(&*output, &[128, 128, 128, 255].repeat(4));
            }
        }
    }

    #[test]
    fn fractional_recording_downscale_retains_a_one_pixel_stroke_and_native_pixels() {
        let pixels: Vec<_> = (0..35)
            .flat_map(|i| {
                let value = if i % 7 == 1 { 0 } else { 255 };
                [value, value, value, 255]
            })
            .collect();
        let frame: CapturedFrame = snow_capture::frame::Frame::from_rgba8(7, 5, pixels.clone())
            .unwrap()
            .into();
        let mut config = config();
        config.show_cursor = false;
        let mut compositor = VisualCompositor::new((3, 2));
        let output = compositor.compose(&config, &frame, 0).unwrap();
        for row in output.chunks_exact(12) {
            assert_eq!(
                row,
                &[146, 146, 146, 255, 255, 255, 255, 255, 255, 255, 255, 255]
            );
        }
        let mut native = VisualCompositor::new((7, 5));
        assert_eq!(&*native.compose(&config, &frame, 0).unwrap(), &pixels);
    }

    #[test]
    fn a_held_desktop_frame_renders_mouse_positions_from_between_video_slots() {
        let size = (120, 100);
        let original = vec![255; (size.0 * size.1 * 4) as usize];
        let frame: CapturedFrame =
            snow_capture::frame::Frame::from_rgba8(size.0, size.1, original.clone())
                .unwrap()
                .into();
        let mut config = config();
        config.show_cursor = false;
        config.show_keyboard = false;
        config.mouse_trail_rgba = [255, 40, 60, 180];
        let mut live = VisualCompositor::new(size);
        let mut straight = VisualCompositor::new(size);
        let view = PointerViewport {
            desktop: RecordingRegion::new(0, 0, size.0, size.1).desktop_rect(),
            content: pointer_rect(size),
        };
        for compositor in [&mut live, &mut straight] {
            compositor.input_effects.set_desktop_view(view, size, size);
        }
        for (sequence, (at_ms, point)) in [(5, (10, 10)), (14, (105, 10)), (22, (105, 90))]
            .into_iter()
            .enumerate()
        {
            let sample = DesktopPointerSample {
                position: Some((f64::from(point.0), f64::from(point.1))),
                at_ms,
                cursor_visible: true,
                break_before: false,
            };
            live.observe_mouse_position(&config, sample);
            if sequence != 1 {
                straight.observe_mouse_position(&config, sample);
            }
        }
        assert!(live.has_active_animation(&config, 41));
        let rendered = live.compose(&config, &frame, 41).unwrap();
        assert_ne!(&*rendered, &*straight.compose(&config, &frame, 41).unwrap());
    }

    #[test]
    fn mouse_highlight_uses_hotspot_output_pixels_and_obeys_cursor_visibility() {
        let size = (100, 80);
        let original = [255, 255, 255, 255].repeat(200 * 160);
        let frame: CapturedFrame = snow_capture::frame::Frame::from_rgba8(200, 160, original)
            .unwrap()
            .into();
        let mut config = config();
        config.mouse_highlight_rgba = [255, 255, 0, 128];
        let mut compositor = VisualCompositor::new(size);
        let mut cursor = AttachedCursorSample {
            x: 100,
            y: 80,
            visible: true,
            shape: CursorShapeState::Unavailable,
        };
        let pixels = compositor
            .compose_with_cursor(&config, &frame, 0, Some(&cursor))
            .unwrap();
        assert_eq!(
            &pixels[(40 * 100 + 50) * 4..(40 * 100 + 50) * 4 + 4],
            &[255, 255, 127, 255]
        );
        assert_eq!(
            &pixels[(40 * 100 + 92) * 4..(40 * 100 + 92) * 4 + 4],
            &[255; 4]
        );
        config.mouse_highlight_radius = 8;
        let pixels = compositor
            .compose_with_cursor(&config, &frame, 0, Some(&cursor))
            .unwrap();
        assert_eq!(
            &pixels[(40 * 100 + 56) * 4..(40 * 100 + 56) * 4 + 4],
            &[255, 255, 127, 255]
        );
        assert_eq!(
            &pixels[(40 * 100 + 58) * 4..(40 * 100 + 58) * 4 + 4],
            &[255; 4]
        );
        config.show_cursor = false;
        assert!(
            compositor
                .compose_with_cursor(&config, &frame, 1, Some(&cursor))
                .unwrap()
                .iter()
                .all(|v| *v == 255)
        );
        config.show_cursor = true;
        cursor.visible = false;
        assert!(
            compositor
                .compose_with_cursor(&config, &frame, 2, Some(&cursor))
                .unwrap()
                .iter()
                .all(|v| *v == 255)
        );
        cursor.visible = true;
        cursor.x = -1;
        assert!(
            compositor
                .compose_with_cursor(&config, &frame, 3, Some(&cursor))
                .unwrap()
                .iter()
                .all(|v| *v == 255)
        );
    }

    struct KeyboardTestRasterizer;
    impl crate::keyboard_overlay::KeycapRasterizer for KeyboardTestRasterizer {
        fn rasterize(
            &mut self,
            _: &str,
            _: f32,
            _: Option<snow_core::keycap_layout::InlineCount<'_>>,
        ) -> std::result::Result<crate::keyboard_overlay::Keycap, String> {
            Ok(crate::keyboard_overlay::Keycap {
                width: 40,
                height: 20,
                pixels: [200, 0, 0, 255].repeat(800),
            })
        }
    }

    #[test]
    fn keyboard_compositor_waits_for_event_time_and_emits_final_clean_static_frame() {
        let config = config();
        let size = (320, 180);
        let original = [20, 40, 60, 255].repeat(size.0 as usize * size.1 as usize);
        let frame: CapturedFrame =
            snow_capture::frame::Frame::from_rgba8(size.0, size.1, original.clone())
                .unwrap()
                .into();
        let mut compositor = VisualCompositor::new(size);
        compositor.input_effects.keyboard =
            Some(KeyboardOverlay::new(size, Box::new(KeyboardTestRasterizer)));
        for (at_ms, down) in [(100, true), (200, false)] {
            compositor.input_effects.pending_keys.push_back(KeyEvent {
                action: KeyAction::Plain,
                at_ms,
                key: 65,
                down,
                label: "A".into(),
                modifiers: vec![],
            });
        }
        assert!(!compositor.has_active_animation(&config, 50));
        assert_eq!(compositor.compose(&config, &frame, 50).unwrap(), original);
        assert!(compositor.has_active_animation(&config, 100));
        assert_ne!(compositor.compose(&config, &frame, 300).unwrap(), original);
        assert!(
            !compositor.has_active_animation(&config, 1000),
            "retention is stationary"
        );
        assert!(
            compositor.has_active_animation(&config, 1500),
            "fade schedules on static desktop"
        );
        assert!(
            compositor.has_active_animation(&config, 1800),
            "expiration still owes a clean frame"
        );
        assert_eq!(compositor.compose(&config, &frame, 1800).unwrap(), original);
        assert!(!compositor.has_active_animation(&config, 1800));
    }

    #[test]
    fn keyboard_pause_discards_queued_input_and_freezes_history_on_recording_clock() {
        let config = config();
        let size = (320, 180);
        let original = [20, 40, 60, 255].repeat(size.0 as usize * size.1 as usize);
        let frame: CapturedFrame =
            snow_capture::frame::Frame::from_rgba8(size.0, size.1, original.clone())
                .unwrap()
                .into();
        let mut compositor = VisualCompositor::new(size);
        compositor.input_effects.keyboard =
            Some(KeyboardOverlay::new(size, Box::new(KeyboardTestRasterizer)));
        compositor.input_effects.pending_keys.push_back(KeyEvent {
            action: KeyAction::Plain,
            at_ms: 0,
            key: 65,
            down: true,
            label: "A".into(),
            modifiers: vec![],
        });
        compositor.compose(&config, &frame, 0).unwrap();
        compositor.input_effects.pending_keys.push_back(KeyEvent {
            action: KeyAction::Plain,
            at_ms: 210,
            key: 66,
            down: true,
            label: "B".into(),
            modifiers: vec![],
        });
        reset_keyboard(None, &mut compositor, 200);
        assert!(compositor.input_effects.pending_keys.is_empty());
        let started = Instant::now();
        let clock = RecordingClock::new(started);
        clock
            .controller()
            .mark_pause(started + Duration::from_millis(200));
        clock
            .controller()
            .mark_resume(started + Duration::from_millis(5200));
        let active = clock.active_elapsed_ms(started + Duration::from_millis(5300));
        assert_eq!(active, 300);
        assert_ne!(
            compositor.compose(&config, &frame, active).unwrap(),
            original
        );
        assert_eq!(compositor.compose(&config, &frame, 1800).unwrap(), original);
    }

    #[test]
    fn transparent_and_visible_overlays_respect_alpha() {
        let mut rgba = vec![0u8; 8 * 8 * 4];
        blend_pixel(&mut rgba, (8, 8), 2, 2, [255, 0, 0, 0]);
        assert_eq!(rgba[(2 * 8 + 2) * 4], 0);
        blend_pixel(&mut rgba, (8, 8), 2, 2, [255, 0, 0, 128]);
        assert!(rgba[(2 * 8 + 2) * 4] > 0);
    }

    #[test]
    fn cursor_is_composed_last_when_visible() {
        let shape = CursorShape {
            shape_id: CursorShapeId::from_raw(1),
            hotspot_x: 0,
            hotspot_y: 0,
            width: 1,
            height: 1,
            composition_mode: CursorCompositionMode::AlphaBlend,
            shape_rgba: vec![0, 255, 0, 255].into(),
        };
        let cursor = AttachedCursorSample {
            x: 1,
            y: 1,
            visible: true,
            shape: CursorShapeState::Embedded(shape),
        };
        let mut rgba = vec![0u8; 2 * 2 * 4];
        let mut shapes = None;
        draw_cursor(&mut rgba, (2, 2), (2, 2), &cursor, &mut shapes);
        let index = (2 + 1) * 4;
        assert_eq!(&rgba[index..index + 4], &[0, 255, 0, 255]);
    }

    #[test]
    fn cursor_composition_respects_mask_operations_and_alpha() {
        let cases = [
            (CursorCompositionMode::MaskedColor, [0, 0, 0, 255]),
            (CursorCompositionMode::MaskedColor, [0, 0, 0, 0]),
            (CursorCompositionMode::MaskedColor, [255, 255, 255, 0]),
            (CursorCompositionMode::MaskedColor, [255, 255, 255, 255]),
            (CursorCompositionMode::MaskedColor, [53, 170, 204, 0]),
            (CursorCompositionMode::MaskedColor, [53, 170, 204, 255]),
            (CursorCompositionMode::MaskedColor, [53, 170, 204, 128]),
            (CursorCompositionMode::AlphaBlend, [53, 170, 204, 0]),
            (CursorCompositionMode::AlphaBlend, [53, 170, 204, 128]),
            (CursorCompositionMode::AlphaBlend, [53, 170, 204, 255]),
        ];
        for background in [
            [37, 91, 163, 255],
            [255, 255, 255, 255],
            [0, 0, 0, 255],
            [0x7f, 0x7f, 0x7f, 255],
            [0x80, 0x80, 0x80, 255],
        ] {
            for (mode, pixel) in cases {
                let mut expected = background;
                if mode == CursorCompositionMode::MaskedColor && matches!(pixel[3], 0 | 255) {
                    // Windows masked cursors apply (destination AND mask) XOR color.
                    for channel in 0..3 {
                        expected[channel] = (background[channel] & pixel[3]) ^ pixel[channel];
                    }
                } else {
                    for channel in 0..3 {
                        expected[channel] = ((u32::from(pixel[channel]) * u32::from(pixel[3])
                            + u32::from(background[channel]) * (255 - u32::from(pixel[3]))
                            + 127)
                            / 255) as u8;
                    }
                }
                let shape = CursorShape::from_rgba(0, 0, 1, 1, mode, pixel.to_vec());
                let shape_id = shape.shape_id;
                let mut shapes = None;
                for state in [
                    CursorShapeState::Embedded(shape),
                    CursorShapeState::Cached(shape_id),
                ] {
                    let cursor = AttachedCursorSample {
                        x: 0,
                        y: 0,
                        visible: true,
                        shape: state,
                    };
                    for output_size in [(1, 1), (2, 2)] {
                        let count = (output_size.0 * output_size.1) as usize;
                        let mut rgba = background.repeat(count);
                        draw_cursor(&mut rgba, output_size, (1, 1), &cursor, &mut shapes);
                        assert_eq!(
                            rgba,
                            expected.repeat(count),
                            "{mode:?}, {pixel:?}, {background:?}"
                        );
                    }
                }
            }
        }
    }

    #[test]
    fn masked_cursor_preserves_background_around_visible_pixels_when_clipped() {
        let background = [37, 91, 163, 255];
        let mut pixels = [0, 0, 0, 255].repeat(9);
        pixels[16..20].copy_from_slice(&[255, 255, 255, 255]);
        let cursor = AttachedCursorSample {
            x: 0,
            y: 0,
            visible: true,
            shape: CursorShapeState::Embedded(CursorShape::from_rgba(
                1,
                1,
                3,
                3,
                CursorCompositionMode::MaskedColor,
                pixels,
            )),
        };
        let mut rgba = background.repeat(4);
        let mut expected = rgba.clone();
        expected[..4].copy_from_slice(&[218, 164, 92, 255]);
        draw_cursor(&mut rgba, (2, 2), (2, 2), &cursor, &mut None);
        assert_eq!(rgba, expected);
    }

    fn mix_audio_slot(slot: AudioMixSlot, sample_count: usize) -> Vec<i16> {
        slot.into_mixed().as_deref().unwrap_or(&SILENT_AUDIO_SLOT)[..sample_count].to_vec()
    }

    #[test]
    fn mix_audio_slot_reuses_pcm_and_handles_partial_slots() {
        for (system, microphone, expected) in [
            (None, None, [0, 0]),
            (Some(vec![20, -30, 77]), None, [20, -30]),
            (None, Some(vec![40, 30, 88]), [40, 30]),
            (
                Some(vec![i16::MAX, i16::MIN, 0]),
                Some(vec![1, -1, 10]),
                [i16::MAX, i16::MIN],
            ),
        ] {
            let slot = AudioMixSlot { system, microphone };
            let buffer = slot
                .system
                .as_deref()
                .or(slot.microphone.as_deref())
                .unwrap_or(&SILENT_AUDIO_SLOT)
                .as_ptr();
            let mixed = slot.into_mixed();
            let mixed = &mixed.as_deref().unwrap_or(&SILENT_AUDIO_SLOT)[..2];
            assert_eq!(mixed, expected);
            assert_eq!(mixed.as_ptr(), buffer);
        }
    }

    #[test]
    fn live_audio_mixer_preserves_backlog_after_recording_worker_stalls() {
        // Overlay composition/encoding can delay the consumer while capture continues.
        // All packets here fit in the capture queue, and none has been emitted yet.
        let started_at = Instant::now() - Duration::from_secs(1);
        let clock = RecordingClock::new(started_at);
        for sources in [
            vec![AudioSourceKind::System],
            vec![AudioSourceKind::Microphone],
            vec![AudioSourceKind::System, AudioSourceKind::Microphone],
        ] {
            let mut mixer = LiveAudioMixer::new(true, true);
            for source in &sources {
                for index in 0..20 {
                    mixer.insert_packet(
                        test_audio_packet(
                            *source,
                            started_at + Duration::from_millis((index + 1) * 10),
                            index + 1,
                            vec![index as i16 + 1; 960],
                        ),
                        &clock,
                    );
                }
            }
            assert_eq!(mixer.dropped_frames, 0, "queued PCM must not be discarded");
            for index in 0..20 {
                let actual = mix_audio_slot(mixer.slots.remove(&index).unwrap_or_default(), 960);
                assert_eq!(actual, vec![(index as i16 + 1) * sources.len() as i16; 960]);
            }
        }
    }

    #[test]
    fn live_audio_pause_observations_do_not_shift_resumed_pcm() {
        let start = Instant::now() - Duration::from_secs(1);
        let clock = RecordingClock::new(start);
        clock
            .controller()
            .mark_pause(start + Duration::from_millis(100));
        clock
            .controller()
            .mark_resume(start + Duration::from_millis(300));
        let mut mixer = LiveAudioMixer::new(true, false);
        for (at, value) in [(100, 1), (200, 2), (320, 3)] {
            // The worker resets continuity at pause/resume control boundaries.
            mixer.reset_alignment(None);
            mixer.insert_packet(
                test_audio_packet(
                    AudioSourceKind::System,
                    start + Duration::from_millis(at),
                    at,
                    vec![value; 960],
                ),
                &clock,
            );
        }
        assert_eq!(
            mix_audio_slot(mixer.slots.remove(&9).unwrap(), 960),
            vec![1; 960]
        );
        assert_eq!(
            mix_audio_slot(mixer.slots.remove(&11).unwrap(), 960),
            vec![3; 960]
        );
        assert!(
            mixer.slots.is_empty(),
            "paused PCM must not enter the active timeline"
        );
    }

    #[test]
    fn cancel_before_direct_start_skips_native_acquisition() {
        for mut config in [
            config(),
            DirectRecordingConfig::audio_only(PathBuf::from("recording.m4a")),
        ] {
            config.enable_microphone = true;
            config.microphone_device_id = Some("usb".into());
            let mut session = DirectRecordingSession::create(config).unwrap();
            let token = session.cancellation();
            token.cancel();
            assert!(matches!(
                session.start(),
                Err(ScreenRecorderError::ExportCanceled)
            ));
            assert!(session.runtime.lock().unwrap().is_none());
        }
    }

    #[test]
    fn direct_microphone_startup_shares_recording_cancellation() {
        let mut config = config();
        config.enable_microphone = true;
        config.microphone_device_id = Some(" usb ".into());
        let cancellation = CancellationToken::default();
        let audio = config.audio_stream_config(&cancellation);
        assert_eq!(
            audio.microphone_selection,
            snow_audio_recorder::MicrophoneSelection::Preferred(" usb ".into())
        );
        assert!(audio.validate().is_ok());
        cancellation.cancel();
        assert!(matches!(
            audio.validate(),
            Err(snow_audio_recorder::AudioError::Canceled)
        ));
    }

    #[test]
    fn direct_audio_modes_respect_format_and_source_selection() {
        for mode in [RecordingAudioMode::Mixed, RecordingAudioMode::Separate] {
            for system in [false, true] {
                for microphone in [false, true] {
                    let mut config = config();
                    config.audio_mode = mode;
                    config.enable_system_audio = system;
                    config.enable_microphone = microphone;
                    let count = if mode == RecordingAudioMode::Mixed {
                        usize::from(system || microphone)
                    } else {
                        usize::from(system) + usize::from(microphone)
                    };
                    for format in [ExportFormat::Mp4, ExportFormat::M4a] {
                        for bitrate in [128, 160, 192] {
                            config.format = format;
                            config.audio_bitrate_kbps = bitrate;
                            let tracks = config.streaming_config().audio;
                            assert_eq!(tracks.len(), count);
                            assert!(tracks.iter().all(|track| track.bitrate_kbps == bitrate
                                && track.sample_rate_hz == AUDIO_SAMPLE_RATE
                                && track.channels == AUDIO_CHANNELS));
                            assert_eq!(
                                tracks.iter().filter(|track| track.default).count(),
                                usize::from(count > 0)
                            );
                            if mode == RecordingAudioMode::Separate && count > 0 {
                                assert_eq!(
                                    tracks[0].track_id,
                                    if system { "system" } else { "microphone" }
                                );
                            }
                        }
                    }
                    for format in [ExportFormat::Gif, ExportFormat::Apng, ExportFormat::Webp] {
                        config.format = format;
                        assert!(config.streaming_config().audio.is_empty());
                    }
                }
            }
        }
    }

    #[cfg(any(windows, target_os = "macos"))]
    #[test]
    #[ignore = "opens the default system audio endpoint"]
    fn native_m4a_system_audio_records_pauses_and_finalizes() {
        #[cfg(target_os = "macos")]
        use crate::macos::DirectSession as Session;
        #[cfg(windows)]
        use DirectRecordingSession as Session;

        let directory = tempfile::tempdir().unwrap();
        let mut config = config();
        config.format = ExportFormat::M4a;
        config.output_path = directory.path().join("capture.m4a");
        config.enable_system_audio = true;
        let stream_config = config.streaming_config();
        let mut session = Session::create(config).unwrap();
        session.start().unwrap();
        std::thread::sleep(Duration::from_millis(160));
        session.pause().unwrap();
        std::thread::sleep(Duration::from_millis(400));
        session.resume().unwrap();
        std::thread::sleep(Duration::from_millis(160));
        session.stop().unwrap();
        let clip = snow_recording_export::clip::ClipSource::open(
            &stream_config.output_path.clone(),
            stream_config,
        )
        .unwrap();
        assert_eq!((clip.config.width, clip.config.height), (0, 0));
        assert_eq!(clip.config.audio.len(), 1);
        assert_eq!(clip.config.audio[0].bitrate_kbps, 160);
        assert!(
            (300_000..600_000).contains(&clip.duration_us),
            "{}",
            clip.duration_us
        );
    }

    #[test]
    fn live_audio_separate_sources_keep_silence_and_a_common_endpoint() {
        // Exercise the same routing sink used by the encoder with exact PCM assertions.
        for mixed in [false, true] {
            let mut mixer = LiveAudioMixer::new(true, true);
            let writable = mixer.writable_audio_frames(Duration::from_millis(1010));
            mixer.insert_samples(
                AudioSourceKind::System,
                0,
                &vec![1000; 48_480 * 2],
                &writable,
            );
            mixer.insert_samples(
                AudioSourceKind::Microphone,
                24_000,
                &vec![2000; 24_480 * 2],
                &writable,
            );
            let mut tracks: BTreeMap<String, Vec<i16>> = BTreeMap::new();
            let mut timestamps: BTreeMap<String, Vec<u64>> = BTreeMap::new();
            mixer
                .emit_ready_with(
                    Duration::from_millis(1001),
                    true,
                    mixed,
                    |id, timestamp, samples| {
                        tracks
                            .entry(id.into())
                            .or_default()
                            .extend_from_slice(samples);
                        timestamps.entry(id.into()).or_default().push(timestamp);
                        Ok(())
                    },
                )
                .unwrap();
            assert_eq!(mixer.dropped_frames, 0);
            for samples in tracks.values() {
                assert_eq!(samples.len(), 48_048 * 2);
            }
            if mixed {
                assert_eq!(tracks.len(), 1);
                assert!(
                    tracks["mixed"][..48_000]
                        .iter()
                        .all(|sample| *sample == 1000)
                );
                assert!(
                    tracks["mixed"][48_000..]
                        .iter()
                        .all(|sample| *sample == 3000)
                );
            } else {
                assert_eq!(tracks.len(), 2);
                assert!(tracks["system"].iter().all(|sample| *sample == 1000));
                assert!(
                    tracks["microphone"][..48_000]
                        .iter()
                        .all(|sample| *sample == 0)
                );
                assert!(
                    tracks["microphone"][48_000..]
                        .iter()
                        .all(|sample| *sample == 2000)
                );
                assert_eq!(timestamps["system"], timestamps["microphone"]);
                assert_eq!(timestamps["system"].last(), Some(&1000));
            }
        }
    }

    #[test]
    fn live_audio_final_flush_stops_inside_the_last_pcm_slot() {
        let mut config = config();
        config.output_path =
            std::env::temp_dir().join(format!("snow-audio-endpoint-{}.mp4", uuid::Uuid::new_v4()));
        config.enable_system_audio = true;
        let mut encoder = StreamingEncoder::create(config.streaming_config()).unwrap();
        encoder
            .push_raster_rgba_frame_at_pts(0, vec![128; 4 * 4 * 4].into())
            .unwrap();
        let mut mixer = LiveAudioMixer::new(true, false);
        mixer.insert_samples(
            AudioSourceKind::System,
            0,
            &vec![1000; 48_480 * 2],
            &mixer.writable_audio_frames(Duration::from_millis(1010)),
        );
        mixer
            .emit_ready(Duration::from_millis(1001), true, &mut encoder)
            .unwrap();
        let report = encoder.finish_at_pts(31).unwrap();
        assert_eq!(
            report.encoded_audio_frames, 48_048,
            "finalization must not emit the rest of the 10ms slot"
        );
        assert_eq!(report.dropped_audio_frames, 0);
        std::fs::remove_file(config.output_path).unwrap();
    }

    #[test]
    fn live_audio_mixer_accepts_delayed_start_but_never_rewrites_emitted_audio() {
        let mut mixer = LiveAudioMixer::new(true, false);
        let samples = vec![1000; 960];
        let elapsed = Duration::from_millis(500);
        // A source can initialize after the worker starts, including at final drain.
        mixer.insert_samples(
            AudioSourceKind::System,
            23_520,
            &samples,
            &mixer.writable_audio_frames(elapsed),
        );
        assert_eq!(mixer.dropped_frames, 0);
        assert_eq!(
            mix_audio_slot(mixer.slots.remove(&49).unwrap(), 960),
            samples
        );

        mixer.next_slot = 50;
        let writable = mixer.writable_audio_frames(elapsed);
        mixer.insert_samples(AudioSourceKind::System, 23_520, &samples, &writable);
        assert!(mixer.slots.is_empty());
        assert_eq!(mixer.dropped_frames, 480);

        // A stalled consumer must not allow genuinely future timestamps either.
        mixer.insert_samples(AudioSourceKind::System, 48_000, &samples, &writable);
        assert!(mixer.slots.is_empty());
        assert_eq!(mixer.dropped_frames, 960);
    }

    #[test]
    fn live_audio_mixer_trims_only_the_overlapping_prefix() {
        let mut mixer = LiveAudioMixer::new(true, false);
        let writable = mixer.writable_audio_frames(Duration::ZERO);
        mixer.insert_samples(AudioSourceKind::System, 0, &[1; 960], &writable);
        let samples: Vec<i16> = (2..=961).collect();
        mixer.insert_samples(AudioSourceKind::System, 240, &samples, &writable);

        assert_eq!(mixer.dropped_frames, 240);
        assert_eq!(mixer.slots[&0].system.as_deref(), Some([1; 960].as_slice()));
        let tail = mixer.slots[&1].system.as_deref().unwrap();
        assert_eq!(&tail[..480], &samples[480..]);
        assert_eq!(&tail[480..], &[0; 480]);
    }

    #[test]
    fn live_audio_mixer_preserves_late_microphone_blocks_alongside_system_audio() {
        // A 48 kHz input tap delivers 100 ms of PCM plus device and scheduling latency.
        // The mixer wakes every 10 ms and may already have system audio for those slots.
        const BLOCKS: u64 = 8;
        let origin = Instant::now();
        let clock = RecordingClock::new(origin);
        let microphone: Vec<i16> = (0..BLOCKS * 4800)
            .flat_map(|i| {
                let level = (i % 997) as i16 - 498;
                [level, -level]
            })
            .collect();
        let system = [11i16, 22].repeat(480);
        for mixed in [false, true] {
            let mut mixer = LiveAudioMixer::new(true, true);
            let mut tracks = BTreeMap::<String, Vec<i16>>::new();
            let mut emit = |id: &str, ms: u64, pcm: &[i16]| {
                let track = tracks.entry(id.to_owned()).or_default();
                assert_eq!(track.len() as u64, ms * 48 * 2);
                track.extend_from_slice(pcm);
                Ok(())
            };
            for tick in 1..=BLOCKS * 10 + 2 {
                let elapsed = Duration::from_millis(tick * 10);
                let now = origin + elapsed;
                if tick <= BLOCKS * 10 {
                    mixer.insert_packet_at(
                        test_audio_packet(AudioSourceKind::System, now, tick, system.clone()),
                        &clock,
                        now,
                    );
                }
                if tick >= 12 && tick % 10 == 2 {
                    let end = (tick / 10) as usize * 9600;
                    let packet = test_audio_packet(
                        AudioSourceKind::Microphone,
                        now - Duration::from_millis(20),
                        tick / 10,
                        microphone[end - 9600..end].to_vec(),
                    );
                    mixer.insert_packet_at(packet, &clock, now);
                }
                mixer
                    .emit_ready_with(elapsed, false, mixed, &mut emit)
                    .unwrap();
            }
            mixer
                .emit_ready_with(Duration::from_millis(BLOCKS * 100), true, mixed, emit)
                .unwrap();
            assert_eq!(mixer.dropped_frames, 0);
            let system_track = system.repeat(BLOCKS as usize * 10);
            if mixed {
                let expected = microphone
                    .iter()
                    .zip(system_track)
                    .map(|(mic, sys)| mic + sys);
                assert!(tracks["mixed"].iter().copied().eq(expected));
            } else {
                assert!(tracks["microphone"] == microphone);
                assert!(tracks["system"] == system_track);
            }
        }
    }

    #[test]
    fn live_audio_mixer_keeps_batched_ten_ms_packets_from_either_endpoint() {
        // A delayed WASAPI wake can deliver many individually timestamped packets at once.
        let origin = Instant::now();
        let clock = RecordingClock::new(origin);
        for source in [AudioSourceKind::System, AudioSourceKind::Microphone] {
            let mut mixer = LiveAudioMixer::new(
                source == AudioSourceKind::System,
                source == AudioSourceKind::Microphone,
            );
            let mut output = Vec::new();
            for tick in 1..=48 {
                let elapsed = Duration::from_millis(tick * 10);
                if tick % 16 == 0 {
                    for seq in tick - 15..=tick {
                        let end = origin + Duration::from_millis(seq * 10);
                        let data = [seq as i16, -(seq as i16)].repeat(480);
                        mixer.insert_packet_at(
                            test_audio_packet(source, end, seq, data),
                            &clock,
                            origin + elapsed,
                        );
                    }
                }
                mixer
                    .emit_ready_with(elapsed, false, true, |_, _, pcm| {
                        output.extend_from_slice(pcm);
                        Ok(())
                    })
                    .unwrap();
            }
            assert_eq!(mixer.dropped_frames, 0, "{source:?}");
            assert_eq!(output.len(), 48 * 960);
            for (index, frame) in output.chunks_exact(2).enumerate() {
                let seq = (index / 480 + 1) as i16;
                assert_eq!(frame, [seq, -seq], "{source:?} frame {index}");
            }
        }
    }

    #[test]
    fn live_audio_mixer_releases_system_audio_when_the_microphone_stalls() {
        let origin = Instant::now();
        let clock = RecordingClock::new(origin);
        let mut mixer = LiveAudioMixer::new(true, true);
        let mut output = Vec::new();
        for tick in 1..=60 {
            let elapsed = Duration::from_millis(tick * 10);
            let now = origin + elapsed;
            mixer.insert_packet_at(
                test_audio_packet(AudioSourceKind::System, now, tick, vec![100; 960]),
                &clock,
                now,
            );
            if tick == 1 {
                mixer.insert_packet_at(
                    test_audio_packet(AudioSourceKind::Microphone, now, tick, vec![200; 960]),
                    &clock,
                    now,
                );
            }
            mixer
                .emit_ready_with(elapsed, false, true, |_, _, pcm| {
                    output.extend_from_slice(pcm);
                    Ok(())
                })
                .unwrap();
            if tick == 1 {
                assert_eq!(output, [300; 960]);
            }
        }
        assert_eq!(output.len(), 10 * 960);
        assert!(output[960..].iter().all(|&sample| sample == 100));
    }

    #[test]
    fn live_audio_mixer_preserves_contiguous_samples_despite_timestamp_jitter() {
        for source in [AudioSourceKind::System, AudioSourceKind::Microphone] {
            let started_at = Instant::now();
            let clock = RecordingClock::new(started_at);
            let mut mixer = LiveAudioMixer::new(true, true);
            let mut expected = Vec::new();
            for (index, end_us) in [10_000, 20_500, 29_500].into_iter().enumerate() {
                let data: Vec<i16> = (0..960)
                    .map(|sample| (index * 960 + sample + 1) as i16)
                    .collect();
                expected.extend_from_slice(&data);
                mixer.insert_packet(
                    test_audio_packet(
                        source,
                        started_at + Duration::from_micros(end_us),
                        index as u64 + 1,
                        data,
                    ),
                    &clock,
                );
            }
            let actual: Vec<i16> = (0..3)
                .flat_map(|slot| mix_audio_slot(mixer.slots.remove(&slot).unwrap_or_default(), 960))
                .collect();
            let mismatches = actual.iter().zip(&expected).filter(|(a, b)| a != b).count();
            assert_eq!(
                mismatches, 0,
                "{source:?}: contiguous PCM must survive timestamp jitter"
            );
        }
    }

    #[test]
    fn live_audio_mixer_preserves_pcm_across_clock_corrections() {
        const PACKETS: u64 = 2_000;
        for drift_per_packet_ns in [-10_000i64, 10_000] {
            let origin = Instant::now();
            let clock = RecordingClock::new(origin);
            let mut mixer = LiveAudioMixer::new(true, false);
            let mut checked_slots = 0;
            let mut silent_slots = 0;
            for seq in 1..=PACKETS {
                let elapsed = Duration::from_nanos(
                    10_000_000 + (seq - 1) * (10_000_000i64 + drift_per_packet_ns) as u64,
                );
                let now = origin + elapsed;
                let samples = [1200, -800].repeat(480);
                mixer.insert_packet_at(
                    test_audio_packet(AudioSourceKind::System, now, seq, samples),
                    &clock,
                    now,
                );
                mixer
                    .emit_ready_with(elapsed, false, false, |id, ms, pcm| {
                        assert_eq!(id, "system");
                        if ms >= 100 {
                            checked_slots += 1;
                            // A constant stereo fixture makes gaps and channel mixing visible.
                            if pcm.chunks_exact(2).any(|pair| pair != [1200, -800]) {
                                silent_slots += 1;
                            }
                        }
                        Ok(())
                    })
                    .unwrap();
            }
            assert!(checked_slots > 1_970);
            assert_eq!(
                silent_slots, 0,
                "continuous PCM was lost with clock drift of {drift_per_packet_ns} ns/packet"
            );
            assert_eq!(mixer.dropped_frames, 0);
        }
    }

    #[test]
    fn live_audio_mixer_preserves_pcm_when_estimated_packets_are_read_together() {
        for source in [AudioSourceKind::System, AudioSourceKind::Microphone] {
            let origin = Instant::now();
            let clock = RecordingClock::new(origin);
            let mut mixer = LiveAudioMixer::new(true, true);
            let samples: Vec<i16> = (1..=960).collect();
            for seq in 1..=18 {
                let batched = (11..=18).contains(&seq);
                let elapsed = Duration::from_millis(if batched { 180 } else { seq * 10 });
                let now = origin + elapsed;
                let mut packet = test_audio_packet(source, now, seq, samples.clone());
                packet.metadata.capture_time_estimated = batched;
                mixer.insert_packet_at(packet, &clock, now);
            }
            let mut emitted = 0;
            mixer
                .emit_ready_with(Duration::from_millis(180), true, false, |id, _, pcm| {
                    if (id == "system") == (source == AudioSourceKind::System) {
                        assert_eq!(pcm, samples);
                        emitted += 1;
                    }
                    Ok(())
                })
                .unwrap();
            assert_eq!(emitted, 18);
            assert_eq!(mixer.dropped_frames, 0);
        }
    }

    #[test]
    fn live_audio_mixer_reanchoring_preserves_queued_pcm_and_counts_overlap() {
        let origin = Instant::now();
        let clock = RecordingClock::new(origin);
        let mut mixer = LiveAudioMixer::new(true, false);
        for sequence in 1..=22 {
            let estimated = sequence <= 11;
            let end_ms = if estimated { 110 } else { sequence * 10 };
            let now = origin + Duration::from_millis(end_ms);
            let mut packet = test_audio_packet(
                AudioSourceKind::System,
                now,
                sequence,
                vec![sequence as i16; 960],
            );
            packet.metadata.capture_time_estimated = estimated;
            mixer.insert_packet_at(packet, &clock, now);
        }
        mixer
            .emit_ready_with(Duration::from_millis(220), true, false, |id, ms, pcm| {
                assert_eq!(id, "system");
                let expected = match ms {
                    100..=200 => (ms / 10 - 9) as i16,
                    210 => 22,
                    _ => 0,
                };
                assert!(pcm.iter().all(|&sample| sample == expected), "slot {ms} ms");
                Ok(())
            })
            .unwrap();
        assert_eq!(mixer.dropped_frames, 10 * 480);
    }

    fn test_audio_packet(
        source: AudioSourceKind,
        end: Instant,
        sequence: u64,
        data: Vec<i16>,
    ) -> AudioPacket {
        AudioPacket {
            source,
            format: AudioFormat::new(AUDIO_SAMPLE_RATE, AUDIO_CHANNELS),
            frames: (data.len() / usize::from(AUDIO_CHANNELS)) as u32,
            data,
            metadata: snow_audio_recorder::AudioPacketMetadata {
                sequence,
                stream_timestamp: Some(snow_core::timestamp::StreamTimestamp {
                    instant: end,
                    raw_os_ticks: None,
                    tick_format: snow_core::timestamp::TickFormat::Hns100,
                }),
                ..Default::default()
            },
        }
    }

    #[test]
    fn live_audio_packets_clip_startup_pause_and_accepted_stop_samples() {
        let origin = Instant::now();
        let clock = RecordingClock::new(origin);
        clock.controller().mark_pause(origin);
        clock
            .controller()
            .mark_resume(origin + Duration::from_millis(10));
        clock
            .controller()
            .mark_pause(origin + Duration::from_millis(20));
        clock
            .controller()
            .mark_resume(origin + Duration::from_millis(30));
        clock
            .controller()
            .mark_pause(origin + Duration::from_millis(40));
        for source in [AudioSourceKind::System, AudioSourceKind::Microphone] {
            let mut mixer = LiveAudioMixer::new(true, true);
            // One packet contains pre-roll, active audio, a pause, resumed audio
            // and samples captured after the accepted Stop boundary.
            let mut pcm = Vec::new();
            for value in [9000, 1000, 9000, 2000, 9000] {
                pcm.extend(vec![value; 480 * usize::from(AUDIO_CHANNELS)]);
            }
            mixer.insert_packet(
                test_audio_packet(source, origin + Duration::from_millis(50), 1, pcm),
                &clock,
            );
            let actual: Vec<_> = (0..2)
                .flat_map(|slot| mix_audio_slot(mixer.slots.remove(&slot).unwrap(), 960))
                .collect();
            assert_eq!(&actual[..960], &[1000; 960]);
            assert_eq!(&actual[960..], &[2000; 960]);
            assert!(mixer.slots.is_empty());
        }
    }

    #[test]
    fn live_audio_mixer_keeps_delayed_pre_pause_pcm() {
        let origin = Instant::now() - Duration::from_secs(1);
        let clock = RecordingClock::new(origin);
        clock
            .controller()
            .mark_pause(origin + Duration::from_millis(10));
        let mut mixer = LiveAudioMixer::new(false, true);
        let mut pcm = vec![123; 960];
        pcm.extend([456; 960]);
        process_audio_event(
            AudioEvent::Packet(test_audio_packet(
                AudioSourceKind::Microphone,
                origin + Duration::from_millis(20),
                1,
                pcm,
            )),
            &clock,
            Some(&mut mixer),
        );

        let mut output = Vec::new();
        mixer
            .emit_ready_with(
                clock.active_elapsed_duration(Instant::now()),
                true,
                true,
                |_, _, pcm| {
                    output.extend_from_slice(pcm);
                    Ok(())
                },
            )
            .unwrap();
        assert_eq!(output, [123; 960]);
    }

    #[test]
    fn live_audio_mixer_realigns_at_stream_boundaries() {
        let started_at = Instant::now();
        let clock = RecordingClock::new(started_at);
        for event in [
            AudioEvent::PacketDropped {
                source: AudioSourceKind::System,
                dropped_frames: 480,
            },
            AudioEvent::SourceRestarted {
                source: AudioSourceKind::System,
                old_device_id: None,
                new_device_id: "test".to_string(),
                downtime: Duration::from_millis(10),
            },
            AudioEvent::Paused { at: started_at },
            AudioEvent::Resumed {
                at: started_at,
                gap: Duration::from_millis(10),
            },
        ] {
            let mut mixer = LiveAudioMixer::new(true, true);
            mixer.insert_packet(
                test_audio_packet(
                    AudioSourceKind::System,
                    started_at + Duration::from_millis(10),
                    1,
                    vec![1000; 960],
                ),
                &clock,
            );
            process_audio_event(event, &clock, Some(&mut mixer));
            mixer.insert_packet(
                test_audio_packet(
                    AudioSourceKind::System,
                    started_at + Duration::from_millis(30),
                    2,
                    vec![2000; 960],
                ),
                &clock,
            );
            assert!(
                !mixer.slots.contains_key(&1),
                "a real gap must remain silent"
            );
            assert_eq!(
                mix_audio_slot(mixer.slots.remove(&2).unwrap(), 960),
                vec![2000; 960]
            );
        }
    }

    #[test]
    fn live_audio_mixer_keeps_source_positions_independent_and_realigns_discontinuities() {
        let started_at = Instant::now();
        let clock = RecordingClock::new(started_at);
        let mut mixer = LiveAudioMixer::new(true, true);
        mixer.insert_packet(
            test_audio_packet(
                AudioSourceKind::System,
                started_at + Duration::from_millis(10),
                1,
                vec![1000; 960],
            ),
            &clock,
        );
        mixer.insert_packet(
            test_audio_packet(
                AudioSourceKind::Microphone,
                started_at + Duration::from_millis(20),
                1,
                vec![2000; 960],
            ),
            &clock,
        );
        let mut packet = test_audio_packet(
            AudioSourceKind::System,
            started_at + Duration::from_millis(30),
            2,
            vec![3000; 960],
        );
        packet.metadata.discontinuity = true;
        mixer.insert_packet(packet, &clock);
        assert_eq!(
            mix_audio_slot(mixer.slots.remove(&0).unwrap(), 960),
            vec![1000; 960]
        );
        assert_eq!(
            mix_audio_slot(mixer.slots.remove(&1).unwrap(), 960),
            vec![2000; 960]
        );
        assert_eq!(
            mix_audio_slot(mixer.slots.remove(&2).unwrap(), 960),
            vec![3000; 960]
        );
    }

    #[test]
    fn live_audio_mixer_saturates_sources_and_bounds_future_slots() {
        let mut mixer = LiveAudioMixer::new(true, true);
        let writable = mixer.writable_audio_frames(Duration::ZERO);
        let samples = vec![24_000i16; 480 * 2];
        mixer.insert_samples(AudioSourceKind::System, 0, &samples, &writable);
        mixer.insert_samples(AudioSourceKind::Microphone, 0, &samples, &writable);
        let slot = mixer.slots.remove(&0).unwrap();
        let mixed = mix_audio_slot(slot, 480 * 2);
        assert!(mixed.iter().all(|sample| *sample == i16::MAX));

        mixer.insert_samples(AudioSourceKind::System, 48_000, &samples, &writable);
        assert!(mixer.slots.is_empty());
        assert_eq!(mixer.dropped_frames, 480);
    }

    #[test]
    fn overlay_scheduler_stays_active_for_trail_and_click_decay() {
        let mut value = config();
        value.mouse_trail_rgba = [255, 0, 0, 255];
        value.mouse_click_rgba = [0, 255, 0, 128];
        let mut compositor = VisualCompositor::new((4, 4));
        compositor
            .input_effects
            .trail
            .observe(Some((1, 1)), (4, 4), (4, 4), 0);
        compositor
            .input_effects
            .trail
            .observe(Some((2, 1)), (4, 4), (4, 4), 100);
        assert!(compositor.has_active_animation(&value, 599));
        assert!(!compositor.has_active_animation(&value, 600));
        compositor.input_effects.trail.clear();
        compositor.input_effects.clicks.push_back(RenderClick {
            timestamp_ms: 500,
            x: 1,
            y: 1,
            button: ObservedMouseButton::Left,
        });
        assert!(compositor.has_active_animation(&value, 1100));
        assert!(!compositor.has_active_animation(&value, 1101));
    }

    #[test]
    fn click_animation_history_remains_bounded_before_the_first_frame() {
        let (sender, receiver) = crossbeam_channel::unbounded();
        let started_at = Instant::now();
        let clock = RecordingClock::new(started_at);
        for index in 0..CLICK_QUEUE_DEPTH * 3 {
            sender
                .send(MouseClickObservation {
                    down: true,
                    modifiers: [false; 8],
                    at: started_at + Duration::from_millis(index as u64),
                    x: index as i32,
                    y: 0,
                    button: ObservedMouseButton::Left,
                })
                .unwrap();
        }
        let mut compositor = VisualCompositor::new((4, 4));
        drain_click_observations(&receiver, &clock, false, started_at, None, &mut compositor);
        assert_eq!(compositor.input_effects.clicks.len(), CLICK_QUEUE_DEPTH);
        assert_eq!(
            compositor.input_effects.clicks.front().map(|click| click.x),
            Some((CLICK_QUEUE_DEPTH * 2) as i32)
        );
    }

    #[test]
    fn scroll_observations_respect_pause_clock_and_disabled_policy_without_click_rings() {
        let (sender, receiver) = crossbeam_channel::unbounded();
        let start = Instant::now();
        let clock = RecordingClock::new(start);
        clock
            .controller()
            .mark_pause(start + Duration::from_millis(100));
        clock
            .controller()
            .mark_resume(start + Duration::from_millis(300));
        let style = KeyboardOverlayConfig {
            font: None,
            keycap_size: 64,
            merge_consecutive_text: false,
            background_rgba: [0; 4],
            text_rgba: [255; 4],
            border_rgba: [0; 4],
            labels: Default::default(),
        };
        let mut compositor = VisualCompositor::new((320, 240));
        compositor.effects = Some(snow_recording_model::EffectsConfig {
            record_mouse_scrolling: true,
            keyboard: Some(style.clone()),
            ..Default::default()
        });
        compositor.mouse_input_style = Some(style);
        for ms in [50, 150, 299, 301, 401] {
            sender
                .send(MouseClickObservation {
                    at: start + Duration::from_millis(ms),
                    x: 0,
                    y: 0,
                    button: ObservedMouseButton::ScrollUp,
                    down: true,
                    modifiers: [false; 8],
                })
                .unwrap();
        }
        drain_click_observations(
            &receiver,
            &clock,
            false,
            start + Duration::from_millis(300),
            Some(start + Duration::from_millis(301)),
            &mut compositor,
        );
        assert!(compositor.input_effects.clicks.is_empty());
        assert_eq!(compositor.input_effects.pending_keys.len(), 1);
        assert_eq!(compositor.input_effects.pending_keys[0].at_ms, 101);
        compositor.input_effects.reset_inputs(102);
        compositor.effects.as_mut().unwrap().record_mouse_scrolling = false;
        sender
            .send(MouseClickObservation {
                at: start + Duration::from_millis(400),
                x: 0,
                y: 0,
                button: ObservedMouseButton::ScrollDown,
                down: true,
                modifiers: [false; 8],
            })
            .unwrap();
        drain_click_observations(&receiver, &clock, false, start, None, &mut compositor);
        assert!(compositor.input_effects.pending_keys.is_empty());
        assert!(compositor.input_effects.clicks.is_empty());
    }

    #[test]
    fn resumed_clicks_reject_paused_and_pre_resume_observations() {
        let (sender, receiver) = crossbeam_channel::unbounded();
        let start = Instant::now();
        let clock = RecordingClock::new(start);
        clock
            .controller()
            .mark_pause(start + Duration::from_millis(100));
        clock
            .controller()
            .mark_resume(start + Duration::from_millis(300));
        for ms in [50, 150, 299, 301, 401] {
            sender
                .send(MouseClickObservation {
                    down: true,
                    modifiers: [false; 8],
                    at: start + Duration::from_millis(ms),
                    x: ms as i32,
                    y: 0,
                    button: ObservedMouseButton::Left,
                })
                .unwrap();
        }
        let mut compositor = VisualCompositor::new((4, 4));
        drain_click_observations(
            &receiver,
            &clock,
            false,
            start + Duration::from_millis(300),
            Some(start + Duration::from_millis(301)),
            &mut compositor,
        );
        assert_eq!(compositor.input_effects.clicks.len(), 1);
        assert_eq!(compositor.input_effects.clicks[0].timestamp_ms, 101);
    }

    #[cfg(feature = "bench-compositor-timing")]
    #[test]
    fn compositor_records_every_stage_once_per_frame() {
        let mut value = config();
        value.mouse_trail_rgba = [255, 0, 0, 255];
        value.mouse_click_rgba = [0, 255, 0, 128];
        let size = (320, 180);
        let original = [20, 40, 60, 255].repeat(size.0 as usize * size.1 as usize);
        let frame: CapturedFrame = snow_capture::frame::Frame::from_rgba8(size.0, size.1, original)
            .unwrap()
            .into();
        let mut compositor = VisualCompositor::new(size);
        compositor.input_effects.keyboard =
            Some(KeyboardOverlay::new(size, Box::new(KeyboardTestRasterizer)));
        compositor.compose(&value, &frame, 100).unwrap();
        let snapshot = compositor.timings.snapshot();
        for name in [
            "compose.resize",
            "compose.trail_observe",
            "compose.trail_draw",
            "compose.clicks",
            "compose.cursor",
            "compose.keyboard",
        ] {
            assert_eq!(
                snapshot.get(name).map(|stats| stats.count),
                Some(1),
                "{name} must be recorded exactly once per composited frame"
            );
        }
    }

    #[cfg(feature = "bench-synthetic-input")]
    mod bench_synthetic_input_tests {
        use super::*;

        struct Synthetic {
            input: BenchSyntheticInput,
            clicks: crossbeam_channel::Receiver<MouseClickObservation>,
            keys: crossbeam_channel::Receiver<KeyObservation>,
            cursor: crossbeam_channel::Receiver<(Instant, i32, i32)>,
        }

        fn synthetic() -> Synthetic {
            let (click_tx, click_rx) = crossbeam_channel::bounded(CLICK_QUEUE_DEPTH);
            let (key_tx, key_rx) = crossbeam_channel::bounded(64);
            let (cursor_tx, cursor_rx) = crossbeam_channel::bounded(BENCH_CURSOR_QUEUE_DEPTH);
            Synthetic {
                input: BenchSyntheticInput {
                    clicks: click_tx,
                    keys: Some(key_tx),
                    generation: None,
                    cursor: cursor_tx,
                    pressed: [0; 256],
                    layout: bench_keyboard_layout(),
                },
                clicks: click_rx,
                keys: key_rx,
                cursor: cursor_rx,
            }
        }

        #[test]
        fn synthetic_keys_track_modifier_state_for_overlay_chords() {
            let mut synthetic = synthetic();
            let chord = [
                (0xa2u16, true),
                (0xa0, true),
                (u16::from(b'S'), true),
                (u16::from(b'S'), false),
                (0xa0, false),
                (0xa2, false),
            ];
            for (key, down) in chord {
                synthetic.input.observe_key(key, down).unwrap();
            }
            let config = KeyboardOverlayConfig {
                font: None,
                keycap_size: 64,
                merge_consecutive_text: false,
                background_rgba: [0; 4],
                text_rgba: [0; 4],
                border_rgba: [0; 4],
                labels: [
                    (0x11, "Ctrl".into()),
                    (0x10, "Shift".into()),
                    (u16::from(b'S'), "S".into()),
                ]
                .into(),
            };
            // Drain without blocking: the sender stays alive inside `synthetic`.
            let events: Vec<_> = std::iter::from_fn(|| synthetic.keys.try_recv().ok()).collect();
            assert_eq!(events.len(), chord.len());
            assert!(events.iter().all(|event| event.generation == 0));
            let press = events[2].event(0, &config);
            assert_eq!(press.key, u16::from(b'S'));
            assert!(press.down);
            assert_eq!(
                press
                    .modifiers
                    .iter()
                    .map(|(key, _)| *key)
                    .collect::<Vec<_>>(),
                [0xa2, 0xa0]
            );
            assert!(events[5].pressed.iter().all(|&state| state == 0));
        }

        #[test]
        fn synthetic_keys_without_an_overlay_are_rejected() {
            let mut synthetic = synthetic();
            synthetic.input.keys = None;
            assert!(synthetic.input.observe_key(u16::from(b'A'), true).is_err());
        }

        #[test]
        fn synthetic_clicks_and_cursor_carry_region_relative_positions() {
            let synthetic = synthetic();
            synthetic
                .input
                .clicks
                .try_send(MouseClickObservation {
                    down: true,
                    modifiers: [false; 8],
                    at: Instant::now(),
                    x: 12,
                    y: 34,
                    button: ObservedMouseButton::Left,
                })
                .unwrap();
            synthetic
                .input
                .cursor
                .try_send((Instant::now(), 56, 78))
                .unwrap();
            let click = synthetic.clicks.try_recv().unwrap();
            assert_eq!((click.x, click.y), (12, 34));
            let (_, x, y) = synthetic.cursor.try_recv().unwrap();
            assert_eq!((x, y), (56, 78));
        }

        #[test]
        fn synthetic_cursor_shape_has_opaque_and_transparent_pixels() {
            let shape = synthetic_arrow_cursor_shape();
            assert_eq!((shape.width, shape.height), (24, 24));
            assert_eq!(shape.shape_rgba.len(), 24 * 24 * 4);
            assert!(shape.shape_rgba.chunks(4).any(|pixel| pixel[3] == 255));
            assert!(shape.shape_rgba.chunks(4).any(|pixel| pixel[3] == 0));
        }
    }
}

#[cfg(test)]
mod scheduling_tests {
    use super::*;
    fn frame(value: u8) -> CapturedFrame {
        snow_capture::frame::Frame::from_rgba8(2, 2, vec![value; 16])
            .unwrap()
            .into()
    }

    #[test]
    fn capture_selection_keeps_future_frames_and_discards_only_superseded_history() {
        let start = Instant::now();
        let clock = RecordingClock::new(start);
        let mut inbox = CaptureInbox::default();
        inbox
            .frames
            .push((frame(1).into(), start, start + Duration::from_millis(30)));
        inbox
            .frames
            .push((frame(2).into(), start, start + Duration::from_millis(35)));
        assert_eq!(
            inbox
                .select(&clock, Duration::from_millis(33))
                .unwrap()
                .0
                .expect_cpu()
                .as_rgba_bytes()[0],
            1
        );
        assert!(inbox.select(&clock, Duration::from_millis(33)).is_none());
        assert_eq!(
            inbox
                .select(&clock, Duration::from_millis(66))
                .unwrap()
                .0
                .expect_cpu()
                .as_rgba_bytes()[0],
            2
        );
    }

    #[test]
    fn capture_backlog_remains_bounded_and_newest_eligible_frame_wins() {
        let start = Instant::now();
        let clock = RecordingClock::new(start);
        let mut inbox = CaptureInbox::default();
        for value in 0..20 {
            inbox.push(frame(value), start);
        }
        assert_eq!(inbox.frames.len(), 2);
        assert_eq!(inbox.superseded, 18);
        assert_eq!(
            inbox
                .select(&clock, Duration::from_secs(1))
                .unwrap()
                .0
                .expect_cpu()
                .as_rgba_bytes()[0],
            19
        );
        assert_eq!(inbox.superseded, 19);
        inbox.clear();
        assert!(inbox.select(&clock, Duration::from_secs(2)).is_none());
    }
    #[test]
    fn cursor_sampling_after_a_desktop_deadline_does_not_delay_the_desktop() {
        let start = Instant::now();
        let clock = RecordingClock::new(start);
        let mut desktop = CaptureInbox::default();
        desktop.frames.push((
            frame(42).into(),
            start + Duration::from_millis(35),
            start + Duration::from_millis(30),
        ));
        let mut cursor = CursorInbox::default();
        cursor.push(
            start + Duration::from_millis(35),
            AttachedCursorSample {
                x: 20,
                y: 30,
                visible: true,
                shape: CursorShapeState::Unavailable,
            },
        );
        assert_eq!(
            desktop
                .select(&clock, Duration::from_millis(33))
                .unwrap()
                .0
                .expect_cpu()
                .as_rgba_bytes()[0],
            42
        );
        assert!(cursor.select(&clock, Duration::from_millis(33)).is_none());
        assert_eq!(
            cursor.select(&clock, Duration::from_millis(66)).unwrap().x,
            20
        );
    }
}
