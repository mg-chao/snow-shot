use snow_memory::RasterBuffer;
use std::collections::VecDeque;
use std::fs::{self, OpenOptions};
use std::path::{Path, PathBuf};
use std::time::{Duration, SystemTime};

use crate::animation::RgbaFrame;
use crate::clip::CaptureFile;
use crate::presets::{AppliedPreset, PresetRequest, SourceVideoEncoding};
use ffmpeg_next as ffmpeg;
use snow_recording_model::{VideoCodec, VideoEncodeConfig, VideoEncodingSpeed};
use uuid::Uuid;

use crate::codec::{
    VideoEncoderPurpose, choose_audio_channel_layout, choose_audio_codec,
    choose_audio_sample_format, choose_audio_sample_rate, choose_video_pixel_format,
    configure_codec_threads, drain_audio_packets_with_callback, effective_audio_bitrate_kbps,
    ensure_video_frame_writable, is_hardware_video_encoder, open_audio_encoder, open_video_encoder,
    opened_video_encoder_uses_hardware, video_encoder_candidates,
};
use crate::config::{ExportExecutionMode, ExportFormat};
use crate::error::{RecordingExportError, Result};
#[cfg(test)]
use crate::ffmpeg_util::copy_rgba_into_frame;
use crate::ffmpeg_util::{
    VideoPacketDurations, ensure_ffmpeg_initialized, validate_cpu_video_frame,
};
#[cfg(test)]
use crate::output_scaler::convert_owned_rgba;
use crate::video_quality::smart_quality_bitrate_bps;

pub const DIRECT_STAGING_PREFIX: &str = ".snow-recording-direct-";
const STALE_STAGING_AGE: Duration = Duration::from_secs(24 * 60 * 60);
mod audio_only;
mod conversion;
use conversion::{Conversion, CpuConverter};
mod recovery;
pub(crate) use recovery::remux;
mod staged_output;
pub use audio_only::AudioOnlyEncoder;
pub(crate) use staged_output::ClipStaging;
use staged_output::StagedOutput;

/// Reuse policy for composed RGBA input and prepared offline MP4 frames.
/// Coalescing extends the pending image until the next change or endpoint.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum VideoFrameReuse {
    /// Encode every submitted image.
    #[default]
    Encode,
    /// Keep every PTS while reusing converted pixels for identical adjacent images.
    ReuseConversion,
    /// Hold identical images until a changed image or the recording endpoint.
    Coalesce,
}

/// Failure points available only to tests and the opt-in recording benchmark.
#[cfg(any(test, feature = "bench-experiments"))]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum GpuFailureStage {
    Capture,
    CaptureDisconnected,
    Composition,
    Submission,
    Drain,
    Stop,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct StreamingAudioConfig {
    /// Stable routing identity, unique within the output.
    pub track_id: String,
    pub title: String,
    pub default: bool,
    pub sample_rate_hz: u32,
    pub channels: u16,
    pub bitrate_kbps: u16,
}

impl Default for StreamingAudioConfig {
    fn default() -> Self {
        Self {
            track_id: "mixed".into(),
            title: "Audio".into(),
            default: true,
            sample_rate_hz: 48_000,
            channels: 2,
            bitrate_kbps: 192,
        }
    }
}

impl StreamingAudioConfig {
    fn validate(&self) -> std::result::Result<(), String> {
        if self.sample_rate_hz == 0 {
            return Err("streaming audio sample rate must be greater than zero".to_string());
        }
        if self.channels == 0 {
            return Err("streaming audio channel count must be greater than zero".to_string());
        }
        Ok(())
    }
}

#[derive(Clone, Debug)]
pub struct StreamingEncoderConfig {
    /// Whether animated image outputs repeat indefinitely.
    pub loop_animated_images: bool,
    pub output_path: PathBuf,
    pub format: ExportFormat,
    pub width: u32,
    pub height: u32,
    pub fps: u32,
    pub codec: VideoCodec,
    pub execution_mode: ExportExecutionMode,
    pub video: VideoEncodeConfig,
    pub encode_threads: u8,
    /// Ordered output tracks; an empty collection produces video only.
    pub audio: Vec<StreamingAudioConfig>,
}

/// Give a first pass some headroom for the next lossy encode. Leave invalid
/// values alone so configuration validation can still reject them.
pub fn reencode_source_quality(quality: u8) -> u8 {
    if quality > 100 {
        return quality;
    }
    (quality + 10).min(100)
}

/// Pixel transport and color policy are selected together. The source codec's
/// rate and preset hints are independent of the pixels being submitted.
#[derive(Clone, Copy, PartialEq, Eq)]
enum VideoInput {
    Rgba,
    SrgbRgba,
    #[cfg(target_os = "macos")]
    Native(snow_media::PixelFormat),
}

/// The logical size of an animation captured into an even-sized MP4.
pub(crate) const CANVAS_METADATA: &str = "snow_animation_canvas";

/// Only MP4 intermediates can grow to satisfy the codec. The editor restores
/// the logical size before drawing playback effects or scaling for export.
fn animation_coded_dimensions(
    (width, height): (u32, u32),
    codec: VideoCodec,
    speed: VideoEncodingSpeed,
) -> (u32, u32) {
    // Allow the same-codec software encoder to open if the device rejects
    // this size. libx265 needs a full coding unit on each axis.
    let minimum = match (codec, speed) {
        (VideoCodec::H264, _) => 2,
        (VideoCodec::H265, VideoEncodingSpeed::Placebo) => 32,
        (VideoCodec::H265, _) => 16,
    };
    let align = |side: u32| side.saturating_add(side & 1).max(minimum);
    (align(width), align(height))
}

pub(crate) fn parse_animation_canvas(
    value: &str,
    stream_codec: ffmpeg::codec::Id,
    coded: (u32, u32),
) -> Option<(u32, u32)> {
    let codec = match stream_codec {
        ffmpeg::codec::Id::H264 => VideoCodec::H264,
        ffmpeg::codec::Id::HEVC => VideoCodec::H265,
        _ => return None,
    };
    let (width, height) = value.split_once('x')?;
    let canvas = (width.parse().ok()?, height.parse().ok()?);
    if canvas.0 == 0 || canvas.1 == 0 {
        return None;
    }
    // The opening profile may contain defaults. Only Placebo changes the HEVC
    // minimum, and both axes must match the same capture preset.
    [VideoEncodingSpeed::UltraFast, VideoEncodingSpeed::Placebo]
        .into_iter()
        .any(|speed| animation_coded_dimensions(canvas, codec, speed) == coded)
        .then_some(canvas)
}

/// Startup policies separate from the stable streaming configuration. This
/// builder contains only Rust configuration; create it on any thread and open
/// the encoder on its owning thread with `create`.
#[derive(Clone)]
pub struct StreamingEncoderBuilder {
    config: StreamingEncoderConfig,
    input_canvas: Option<(u32, u32)>,
    software_fallback_threads: Option<u8>,
    force_hardware_failure: bool,
    recoverable: bool,
    playback_source: bool,
    purpose: VideoEncoderPurpose,
    export_preset: Option<VideoEncodingSpeed>,
    source_encoding: Option<SourceVideoEncoding>,
    audio_input_channels: Option<u16>,
    cpu_input_format_hint: Option<ffmpeg::format::Pixel>,
    #[cfg(windows)]
    gpu_input: Option<crate::gpu::GpuInputConfig>,
    input: VideoInput,
}

impl From<StreamingEncoderConfig> for StreamingEncoderBuilder {
    fn from(config: StreamingEncoderConfig) -> Self {
        Self {
            config,
            input_canvas: None,
            software_fallback_threads: None,
            force_hardware_failure: false,
            recoverable: false,
            playback_source: false,
            purpose: VideoEncoderPurpose::LiveOutput,
            export_preset: None,
            source_encoding: None,
            audio_input_channels: None,
            cpu_input_format_hint: None,
            #[cfg(windows)]
            gpu_input: None,
            input: VideoInput::Rgba,
        }
    }
}

impl StreamingEncoderBuilder {
    /// Keep composition in logical pixels. Both CPU and native converters
    /// replicate the outermost samples into the coded picture.
    pub fn pad_animation_canvas(mut self) -> Self {
        let config = &mut self.config;
        let size = (config.width, config.height);
        if config.format == ExportFormat::Mp4 && config.width != 0 && config.height != 0 {
            let coded = animation_coded_dimensions(size, config.codec, config.video.speed);
            if size != coded {
                self.input_canvas = Some(size);
                (config.width, config.height) = coded;
            }
        }
        self
    }

    /// Derive a video-only output for a startup probe or recovery segment.
    /// Keep the complete picture and codec policy, including any padded canvas.
    /// The parent recording owns the audio, publication and recovery lifecycle.
    pub fn video_only(mut self, output_path: PathBuf) -> Self {
        self.config.output_path = output_path;
        self.config.audio.clear();
        self.audio_input_channels = None;
        self.playback_source = false;
        self.recoverable = false;
        self
    }

    pub fn video_codec(&self) -> VideoCodec {
        self.config.codec
    }

    /// Native writers must produce exactly this size, before allocation alignment.
    pub fn coded_dimensions(&self) -> (u32, u32) {
        (self.config.width, self.config.height)
    }

    pub fn supports_native_input(&self) -> bool {
        self.config.hardware_requested()
            && self.purpose == VideoEncoderPurpose::LiveOutput
            && self.config.width != 0
            && self.config.height != 0
            && (self.config.width | self.config.height) & 1 == 0
    }

    /// Prefer a supported decoded CPU format to avoid redundant chroma rearrangement.
    pub fn cpu_input_format_hint(mut self, format: ffmpeg::format::Pixel) -> Self {
        self.cpu_input_format_hint = Some(format);
        self
    }
    /// Encode full-range sRGB desktop pixels as left-sited BT.709 video.
    #[cfg(target_os = "macos")]
    pub fn srgb_input(mut self) -> Self {
        self.input = VideoInput::SrgbRgba;
        self
    }
    /// Accept completed NV12 SDR surfaces for live MP4.
    /// Convert BGRA with the recording compositor before submission.
    #[cfg(target_os = "macos")]
    pub fn native_input(mut self, format: snow_media::PixelFormat) -> Self {
        self.input = VideoInput::Native(format);
        self
    }
    /// Enable buffered compression for rendering after capture has finished.
    /// Live GPU surface pools and segmented recovery cannot use this policy.
    pub fn offline_output(self) -> Self {
        self.offline_output_with_preset(None)
    }
    /// An MP4 export preset can increase compression effort without changing the selected quality.
    pub fn offline_output_with_preset(mut self, preset: Option<VideoEncodingSpeed>) -> Self {
        self.purpose = VideoEncoderPurpose::OfflineOutput;
        self.export_preset = preset;
        self
    }
    pub(crate) fn source_encoding(mut self, encoding: Option<SourceVideoEncoding>) -> Self {
        self.source_encoding = encoding;
        self
    }
    /// Describe supplied PCM channels independently of each encoded track layout.
    /// Input and output use the track's sample rate; clip replay supplies stereo.
    pub(crate) fn audio_input_channels(mut self, channels: u16) -> Self {
        self.audio_input_channels = Some(channels);
        self
    }
    /// Stage independent video segments and continuous audio for live recovery.
    pub fn recoverable(mut self) -> Self {
        self.recoverable = true;
        self
    }
    /// Select the complete CPU fallback after native-surface negotiation fails.
    pub fn software_only(mut self) -> Self {
        self.config.execution_mode = ExportExecutionMode::SoftwareOnly;
        if let Some(threads) = self.software_fallback_threads {
            self.config.encode_threads = threads;
        }
        self.cpu_input()
    }
    /// Release native surface configuration while retaining the codec and
    /// hardware preference. CPU-input hardware encoders can still be tried.
    pub fn cpu_input(mut self) -> Self {
        #[cfg(windows)]
        {
            self.gpu_input = None;
        }
        #[cfg(target_os = "macos")]
        if let VideoInput::Native(format) = self.input {
            self.input = match format {
                snow_media::PixelFormat::P010 => return self,
                snow_media::PixelFormat::Bgra8 | snow_media::PixelFormat::Nv12 => {
                    VideoInput::SrgbRgba
                }
                _ => VideoInput::Rgba,
            };
        }
        // Keep this mutable on platforms with native surfaces only.
        #[cfg(not(any(windows, target_os = "macos")))]
        let _ = &mut self;
        self
    }
    #[cfg(windows)]
    pub fn gpu_input(mut self, config: crate::gpu::GpuInputConfig) -> Self {
        self.gpu_input = Some(config);
        self
    }
    /// Select threads for a software encoder opened under hardware preference,
    /// including software selected when no hardware codec is available. Zero
    /// uses the exporter's physical-core policy. The initial hardware and audio
    /// settings remain those in `StreamingEncoderConfig::encode_threads`.
    pub fn software_fallback_threads(mut self, threads: u8) -> Self {
        self.software_fallback_threads = Some(threads);
        self
    }

    #[cfg(feature = "bench-experiments")]
    pub fn force_hardware_failure(mut self, enabled: bool) -> Self {
        self.force_hardware_failure = enabled;
        self
    }

    /// Publish an intermediate MP4 without replacing an existing file. Keep
    /// the recording recoverable on failure and report its identity on success.
    pub fn playback_source(mut self) -> Self {
        self.playback_source = true;
        self
    }

    pub fn create(self) -> Result<StreamingEncoder> {
        let playback_source = self.playback_source;
        if playback_source && self.config.format != ExportFormat::Mp4 {
            return Err(RecordingExportError::InvalidConfig(
                "a playback source must be an MP4".into(),
            ));
        }
        let mut encoder = self.open()?;
        if playback_source {
            encoder.playback_source = true;
            encoder.retain_failed_output();
        }
        Ok(encoder)
    }

    fn open(self) -> Result<StreamingEncoder> {
        if self.config.format == ExportFormat::M4a {
            return Err(RecordingExportError::InvalidConfig(
                "M4A requires the audio-only encoder".into(),
            ));
        }
        if self.config.format.is_animated_image()
            && self.config.execution_mode == ExportExecutionMode::HardwareOnly
        {
            return Err(RecordingExportError::InvalidConfig(
                "animated images require software encoding".into(),
            ));
        }
        if self.input == VideoInput::SrgbRgba && self.config.format != ExportFormat::Mp4 {
            return Err(RecordingExportError::InvalidConfig(
                "sRGB recording input requires MP4".into(),
            ));
        }
        #[cfg(windows)]
        let native = self.gpu_input.is_some();
        #[cfg(target_os = "macos")]
        let native = matches!(self.input, VideoInput::Native(_));
        #[cfg(any(windows, target_os = "macos"))]
        if native && !self.supports_native_input() {
            let reason = if self.purpose == VideoEncoderPurpose::OfflineOutput {
                "offline output cannot use the bounded live GPU surface pool"
            } else {
                "native input requires hardware MP4 with matching NV12 SDR surfaces"
            };
            return Err(RecordingExportError::InvalidConfig(reason.into()));
        }
        #[cfg(target_os = "macos")]
        if let VideoInput::Native(format) = self.input
            && format != snow_media::PixelFormat::Nv12
        {
            return Err(RecordingExportError::InvalidConfig(
                "native input requires NV12 SDR".into(),
            ));
        }
        if self
            .audio_input_channels
            .is_some_and(|channels| channels == 0)
        {
            return Err(RecordingExportError::InvalidConfig(
                "invalid audio input format".into(),
            ));
        }
        if self.recoverable
            && (self.purpose == VideoEncoderPurpose::OfflineOutput
                || self.audio_input_channels.is_some())
        {
            return Err(RecordingExportError::InvalidConfig(
                "segmented recovery requires capture-time output with matching PCM input".into(),
            ));
        }
        if self.recoverable && !matches!(self.input, VideoInput::Rgba | VideoInput::SrgbRgba) {
            return Err(RecordingExportError::InvalidConfig(
                "native input recovery is not available".into(),
            ));
        }
        self.config
            .validate()
            .map_err(RecordingExportError::InvalidConfig)?;
        ensure_ffmpeg_initialized()?;
        if self.recoverable {
            return recovery::create(self);
        }
        let staging = StagedOutput::create(&self.config.output_path)?;
        StreamingEncoder::create_at_path(self, staging, false)
    }
}

pub fn scaled_output_dimensions(
    source_width: u32,
    source_height: u32,
    maximum_width: Option<u32>,
    maximum_height: Option<u32>,
    format: ExportFormat,
) -> (u32, u32) {
    if format == ExportFormat::M4a {
        return (0, 0);
    }
    output_dimensions(
        source_width,
        source_height,
        maximum_width,
        maximum_height,
        format.requires_even_dimensions(),
    )
}

/// Fit content into the size limit before any encoder-side padding.
pub fn output_dimensions(
    src_w: u32,
    src_h: u32,
    maximum_width: Option<u32>,
    maximum_height: Option<u32>,
    force_even: bool,
) -> (u32, u32) {
    let mut w = src_w.max(1);
    let mut h = src_h.max(1);

    if let (Some(maximum_width), Some(maximum_height)) = (maximum_width, maximum_height) {
        let maximum_width = maximum_width.max(1);
        let maximum_height = maximum_height.max(1);
        if w > maximum_width || h > maximum_height {
            let scale = (maximum_width as f64 / w as f64).min(maximum_height as f64 / h as f64);
            w = ((w as f64 * scale).floor() as u32).max(1);
            h = ((h as f64 * scale).floor() as u32).max(1);
        }
    }

    if force_even {
        if !w.is_multiple_of(2) {
            w = w.saturating_sub(1).max(2);
        }
        if !h.is_multiple_of(2) {
            h = h.saturating_sub(1).max(2);
        }
    }

    (w, h)
}

impl StreamingEncoderConfig {
    pub(crate) fn hardware_requested(&self) -> bool {
        self.format == ExportFormat::Mp4 && self.execution_mode != ExportExecutionMode::SoftwareOnly
    }

    pub fn audio_only(output_path: PathBuf, audio: Vec<StreamingAudioConfig>) -> Self {
        Self {
            audio,
            format: ExportFormat::M4a,
            ..Self::mp4(output_path, 0, 0, 0)
        }
    }

    pub fn mp4(output_path: PathBuf, width: u32, height: u32, fps: u32) -> Self {
        Self {
            output_path,
            audio: Vec::new(),
            format: ExportFormat::Mp4,
            width,
            height,
            fps,
            encode_threads: 0,
            codec: VideoCodec::H264,
            video: Default::default(),
            execution_mode: ExportExecutionMode::SoftwareOnly,
            loop_animated_images: false,
        }
    }

    pub fn validate(&self) -> std::result::Result<(), String> {
        if self.output_path.as_os_str().is_empty() {
            return Err("output_path must not be empty".to_string());
        }
        let extension = self
            .output_path
            .extension()
            .and_then(|value| value.to_str())
            .unwrap_or_default();
        if !extension.eq_ignore_ascii_case(self.format.file_extension()) {
            return Err(format!(
                "streaming output extension must be .{}",
                self.format.file_extension()
            ));
        }
        if self.format == ExportFormat::M4a && self.audio.is_empty() {
            return Err("M4A requires at least one audio track".into());
        }
        if self.format != ExportFormat::M4a && (self.width == 0 || self.height == 0) {
            return Err("streaming output dimensions must be non-zero".to_string());
        }
        if self.format.requires_even_dimensions()
            && (!self.width.is_multiple_of(2) || !self.height.is_multiple_of(2))
        {
            return Err("selected streaming format requires even dimensions".to_string());
        }
        if self.format != ExportFormat::M4a {
            if self.fps == 0 {
                return Err("streaming output fps must be greater than zero".to_string());
            }
            self.video.validate("video")?;
        }
        for audio in &self.audio {
            if self.format.is_animated_image() {
                return Err("animated streaming formats do not support audio".to_string());
            }
            audio.validate()?;
        }
        let mut ids = std::collections::HashSet::new();
        for audio in &self.audio {
            if audio.track_id.is_empty() || !ids.insert(&audio.track_id) {
                return Err("streaming audio track IDs must be nonempty and unique".into());
            }
        }
        if self.audio.iter().filter(|track| track.default).count() > 1 {
            return Err("only one streaming audio track may be the default".into());
        }
        Ok(())
    }
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct VideoStartupReport {
    pub adapter: Option<String>,
    pub encoder_attempts: Vec<String>,
    pub fallback_stage: Option<String>,
    pub fallback_reason: Option<String>,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct PublishedCapture {
    pub path: PathBuf,
    pub original: CaptureFile,
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct StreamingEncoderReport {
    /// Identity taken before publishing a playback source. Later attempts must
    /// never adopt a different file at the same name.
    pub playback_source: Option<PublishedCapture>,
    pub startup: VideoStartupReport,
    pub recovery_count: u32,
    pub video_packets: u64,
    pub abandoned_frames: u64,
    pub recovery_reason: Option<String>,
    pub requested_video_encoder: String,
    pub queued_video_replacements: u64,
    pub conversion_threads: u8,
    /// Backend selection is separate from the worker count reported by FFmpeg.
    pub conversion_backend: String,
    pub effective_conversion_threads: Option<usize>,
    pub pixel_format: String,
    pub effective_encode_threads: usize,
    pub hardware_fallback: bool,
    #[cfg(feature = "bench-timing")]
    pub timings: crate::bench_timing::EncoderTimings,
    pub encoded_frames: u64,
    pub coalesced_frames: u64,
    pub video_encoder: String,
    pub used_hardware_video_encoder: bool,
    pub audio_encoder: Option<String>,
    pub encoded_audio_frames: u64,
    pub inserted_silence_frames: u64,
    pub dropped_audio_frames: u64,
}

struct PendingFrame {
    pts: i64,
    last_observed_pts: i64,
    pixels: PendingPixels,
}

/// Only packed input can reuse the converter's output. Prepared frames own
/// their storage through an AVFrame, including native hardware surfaces.
enum PendingPixels {
    Packed { rgba: RasterBuffer, converted: bool },
    Prepared(ffmpeg::frame::Video),
}

#[derive(Clone, Copy, Debug)]
struct VideoPacketTiming {
    pts: Option<i64>,
    dts: Option<i64>,
    duration: i64,
}

impl From<&ffmpeg::Packet> for VideoPacketTiming {
    fn from(packet: &ffmpeg::Packet) -> Self {
        Self {
            pts: packet.pts(),
            dts: packet.dts(),
            duration: packet.duration(),
        }
    }
}

struct StreamingAudioState {
    track_id: String,
    encoder: ffmpeg::encoder::audio::Encoder,
    stream_index: usize,
    stream_time_base: ffmpeg::Rational,
    input_rate: u32,
    input_channels: usize,
    input_layout: ffmpeg::ChannelLayout,
    resampler: Option<ffmpeg::software::resampling::Context>,
    frame_samples: usize,
    variable_frame_size: bool,
    pending_samples: VecDeque<i16>,
    next_input_frame: u64,
    next_encoder_pts: i64,
    final_duration_us: Option<u64>,
}

enum StreamingVideoEncoder {
    Ffmpeg(ffmpeg::encoder::video::Encoder),
    Gif(crate::gif_encoder::GifEncoder),
    Apng(crate::apng_encoder::ApngEncoder),
}

impl StreamingVideoEncoder {
    fn encode_image(&mut self, frame: &RgbaFrame<'_>) -> Result<ffmpeg::Packet> {
        match self {
            Self::Gif(encoder) => encoder.encode(frame),
            Self::Apng(encoder) => encoder.encode(frame),
            Self::Ffmpeg(_) => unreachable!("direct RGBA requires an image encoder"),
        }
    }

    fn ffmpeg(&self) -> Option<&ffmpeg::encoder::video::Encoder> {
        match self {
            Self::Ffmpeg(encoder) => Some(encoder),
            Self::Gif(_) | Self::Apng(_) => None,
        }
    }

    fn tag_frame(&self, frame: &mut ffmpeg::frame::Video) {
        use ffmpeg::color::TransferCharacteristic::{BT709, IEC61966_2_1};
        let transfer = match self
            .ffmpeg()
            .map(|encoder| encoder.color_transfer_characteristic())
        {
            Some(BT709) => BT709,
            _ => IEC61966_2_1,
        };
        crate::color::frame(frame, transfer);
    }

    fn ffmpeg_mut(&mut self) -> Option<&mut ffmpeg::encoder::video::Encoder> {
        match self {
            Self::Ffmpeg(encoder) => Some(encoder),
            Self::Gif(_) | Self::Apng(_) => None,
        }
    }
}

// Retain the frame storage independently of the caller's reusable frame shell.
fn retain_video_frame(frame: &ffmpeg::frame::Video) -> Result<ffmpeg::frame::Video> {
    let mut retained = ffmpeg::frame::Video::empty();
    // SAFETY: The source owns validated or encoder-managed reference-counted storage.
    let status = unsafe { ffmpeg::ffi::av_frame_ref(retained.as_mut_ptr(), frame.as_ptr()) };
    if status < 0 {
        return Err(RecordingExportError::Encode(
            ffmpeg::Error::from(status).to_string(),
        ));
    }
    Ok(retained)
}

/// Video timestamps must be nondecreasing across all input types, including
/// observations of unchanged frames. Submitting a new image at the latest
/// timestamp corrects that image while preserving any preceding hold.
pub struct StreamingEncoder {
    pub(crate) applied_preset: Option<AppliedPreset>,
    offline_mp4: bool,
    format: ExportFormat,
    loop_images: bool,
    #[cfg(any(test, feature = "bench-experiments"))]
    injected_failure: Option<GpuFailureStage>,
    recovery: Option<recovery::RecoveryState>,
    audio_output: Option<ffmpeg::format::context::Output>,
    output: Option<ffmpeg::format::context::Output>,
    // GIF and APNG supply packets directly to the muxer.
    encoder: StreamingVideoEncoder,
    video_time_base: ffmpeg::Rational,
    image_packet: Option<ffmpeg::Packet>,
    stream_index: usize,
    stream_time_base: ffmpeg::Rational,
    last_video_mux_dts: Option<i64>,
    first_packet: Option<Box<dyn FnOnce(Option<i64>) + Send>>,
    conversion: Conversion,
    #[cfg(target_os = "macos")]
    input: VideoInput,
    #[cfg(windows)]
    hardware_frames: Option<crate::gpu::HardwareFrames>,
    width: u32,
    height: u32,
    fps: u32,
    pending: Option<PendingFrame>,
    frame_reuse: VideoFrameReuse,
    admitted_frames: u64,
    spare_rgba: RasterBuffer,
    input_canvas: Option<(u32, u32)>,
    pending_timed_durations: VideoPacketDurations,
    audio: Vec<StreamingAudioState>,
    staging: Option<StagedOutput>,
    playback_source: bool,
    report: StreamingEncoderReport,
    finished: bool,
    final_duration_us: Option<u64>,
}

impl StreamingEncoder {
    #[cfg(target_os = "macos")]
    pub fn poll_native_packets(&mut self) -> Result<()> {
        if matches!(self.input, VideoInput::Native(_)) {
            self.drain_available_packets()?;
        }
        Ok(())
    }
    /// Integer frame rate defining the PTS and finalization timeline.
    pub fn fps(&self) -> u32 {
        self.fps
    }

    #[cfg(any(test, feature = "bench-experiments"))]
    pub fn inject_gpu_failure(&mut self, stage: GpuFailureStage) {
        self.injected_failure = Some(stage);
    }

    #[cfg(any(test, feature = "bench-experiments"))]
    fn check_injected_failure(&mut self, stage: GpuFailureStage) -> Result<()> {
        if self.injected_failure == Some(stage) {
            self.injected_failure = None;
            return Err(RecordingExportError::Encode(format!(
                "injected GPU {stage:?} failure"
            )));
        }
        Ok(())
    }
    /// Identity of the encoder that actually opened, including hardware fallback.
    /// This is fixed before any frame is admitted.
    pub fn opened_video_encoder(&self) -> (&str, bool) {
        (
            &self.report.video_encoder,
            self.report.used_hardware_video_encoder,
        )
    }

    pub fn create(config: StreamingEncoderConfig) -> Result<Self> {
        Self::builder(config).create()
    }

    pub fn builder(config: StreamingEncoderConfig) -> StreamingEncoderBuilder {
        config.into()
    }

    #[cfg(feature = "bench-experiments")]
    pub fn create_for_benchmark(
        config: StreamingEncoderConfig,
        force_hardware_failure: bool,
    ) -> Result<Self> {
        Self::builder(config)
            .force_hardware_failure(force_hardware_failure)
            .create()
    }

    fn create_at_path(
        builder: StreamingEncoderBuilder,
        staging: StagedOutput,
        fragmented: bool,
    ) -> Result<Self> {
        let StreamingEncoderBuilder {
            config,
            force_hardware_failure,
            software_fallback_threads,
            purpose,
            export_preset,
            source_encoding,
            audio_input_channels,
            cpu_input_format_hint,
            #[cfg(windows)]
            gpu_input,
            input,
            input_canvas,
            ..
        } = builder;
        let source_encoding = source_encoding.as_ref();
        let staging_path = staging.path();
        let mut output = ffmpeg::format::output(&staging_path).map_err(|error| {
            RecordingExportError::Export(format!(
                "failed to create streaming output context {}: {error}",
                staging_path.display()
            ))
        })?;
        let global_header = output
            .format()
            .flags()
            .contains(ffmpeg::format::Flags::GLOBAL_HEADER);
        let fps = config.fps.min(i32::MAX as u32);
        let video_time_base = ffmpeg::Rational(1, fps as i32);
        let video_frame_rate = ffmpeg::Rational(fps as i32, 1);
        #[cfg(windows)]
        let hardware_frames = gpu_input
            .map(|input| {
                crate::gpu::HardwareFrames::new(
                    input,
                    config.codec,
                    (config.width, config.height),
                    input_canvas,
                    crate::gpu::HardwareFrames::LIVE_CAPACITY,
                )
            })
            .transpose()?;
        #[cfg(windows)]
        let gpu_enabled = hardware_frames.is_some();
        #[cfg(target_os = "macos")]
        let gpu_enabled = matches!(input, VideoInput::Native(_));
        #[cfg(not(any(windows, target_os = "macos")))]
        let gpu_enabled = false;
        let export_preset = export_preset.filter(|_| {
            config.format == ExportFormat::Mp4 && purpose == VideoEncoderPurpose::OfflineOutput
        });
        let request = PresetRequest {
            base: config.video.speed,
            export: export_preset,
        };
        let target_rate = source_encoding.and_then(|source| source.target_rate);
        let direct_image = matches!(config.format, ExportFormat::Gif | ExportFormat::Apng);
        let (opened, requested_video_encoder, video_encoder, pixel_format) = if direct_image {
            if gpu_enabled {
                return Err(RecordingExportError::InvalidConfig(
                    "animation requires CPU SDR input".into(),
                ));
            }
            let name = config.format.file_extension();
            (None, name.into(), name.into(), ffmpeg::format::Pixel::RGBA)
        } else {
            #[cfg(windows)]
            let native = hardware_frames.as_ref().map(|frames| frames.codec_name());
            #[cfg(target_os = "macos")]
            let native = gpu_enabled.then_some(match config.codec {
                VideoCodec::H264 => "h264_videotoolbox",
                VideoCodec::H265 => "hevc_videotoolbox",
            });
            #[cfg(not(any(windows, target_os = "macos")))]
            let native = None;
            let candidates = video_encoder_candidates(
                config.format,
                config.codec,
                config.execution_mode,
                purpose,
                source_encoding
                    .and_then(|video| video.preferred_encoder.as_ref())
                    .map(AppliedPreset::encoder_name),
                native,
            )?;
            let requested_video_encoder = candidates[0].name().to_owned();
            // Quality and the bitrate budget stay fixed across codec and profile retries.
            let bit_rate = target_rate.or_else(|| {
                if config.format.is_animated_image() {
                    return None;
                }
                Some(smart_quality_bitrate_bps(
                    config.width,
                    config.height,
                    config.fps,
                    &config.video,
                    false,
                ))
            });
            let open_encoder = |codec: ffmpeg::Codec,
                                pixel: ffmpeg::format::Pixel,
                                purpose: VideoEncoderPurpose,
                                preset: Option<VideoEncodingSpeed>|
             -> crate::codec::EncoderOpenResult<
                ffmpeg::encoder::video::Encoder,
            > {
                let mut encoder = ffmpeg::codec::context::Context::new_with_codec(codec)
                    .encoder()
                    .video()
                    .map_err(|error| {
                        RecordingExportError::Encode(format!(
                            "failed to create streaming video encoder: {error}"
                        ))
                    })?;
                // hvc1 keeps HEVC MP4 playable in Apple players as well as FFmpeg.
                // GLOBAL_HEADER below stores parameter sets in the sample entry.
                if config.format == ExportFormat::Mp4 && config.codec == VideoCodec::H265 {
                    unsafe {
                        (*encoder.as_mut_ptr()).codec_tag = u32::from_le_bytes(*b"hvc1");
                    }
                }
                encoder.set_width(config.width);
                encoder.set_height(config.height);
                encoder.set_format(pixel);
                encoder.set_time_base(video_time_base);
                encoder.set_frame_rate(Some(video_frame_rate));
                if let Some(level) =
                    crate::animation::compression_level(config.format, config.video.speed, purpose)
                {
                    encoder.set_compression(Some(level));
                }
                match input {
                    VideoInput::Rgba if !config.format.is_animated_image() => {
                        let transfer = if source_encoding.is_some_and(|video| video.srgb) {
                            ffmpeg::color::TransferCharacteristic::IEC61966_2_1
                        } else {
                            ffmpeg::color::TransferCharacteristic::BT709
                        };
                        crate::color::context(&mut encoder, transfer);
                    }
                    VideoInput::Rgba => {}
                    VideoInput::SrgbRgba => crate::color::context(
                        &mut encoder,
                        ffmpeg::color::TransferCharacteristic::IEC61966_2_1,
                    ),
                    #[cfg(target_os = "macos")]
                    VideoInput::Native(_) => crate::videotoolbox::configure(&mut encoder),
                }
                // Resolve against the codec being opened, never an already-opened
                // hardware context's effective thread count. The fallback may also
                // have been selected during codec discovery, before an open fails.
                let encode_threads =
                    if config.hardware_requested() && !is_hardware_video_encoder(&codec) {
                        software_fallback_threads.unwrap_or(config.encode_threads)
                    } else {
                        config.encode_threads
                    };
                configure_codec_threads(
                    &mut encoder,
                    encode_threads,
                    ffmpeg::codec::threading::Type::Frame,
                );
                if let Some(rate) = bit_rate {
                    encoder.set_bit_rate(rate);
                }
                if global_header {
                    encoder.set_flags(ffmpeg::codec::Flags::GLOBAL_HEADER);
                }
                #[cfg(windows)]
                if let Some(frames) = &hardware_frames {
                    frames.configure(&mut encoder)?;
                }
                #[cfg(not(windows))]
                let surface_capacity = None;
                #[cfg(windows)]
                let surface_capacity = hardware_frames
                    .as_ref()
                    .map(|_| crate::gpu::HardwareFrames::LIVE_CAPACITY);
                open_video_encoder(
                    encoder,
                    &codec,
                    &config.video,
                    purpose,
                    crate::codec::VideoRateControl {
                        fps: config.fps,
                        compact: request.compact(),
                        target_rate,
                    },
                    surface_capacity,
                    preset,
                )
            };

            // Resolve the converter and codec together on every attempt. An incompatible
            // hardware layout must still allow another encoder or the software fallback.
            let select_pixel = |codec: ffmpeg::Codec, mode| -> Result<ffmpeg::format::Pixel> {
                #[cfg(windows)]
                if let Some(frames) = &hardware_frames {
                    return Ok(frames.pixel_format());
                }
                #[cfg(target_os = "macos")]
                if gpu_enabled {
                    return Ok(ffmpeg::format::Pixel::VIDEOTOOLBOX);
                }
                let video = codec.video().map_err(|error| {
                    RecordingExportError::Encode(format!(
                        "invalid video encoder {}: {error}",
                        codec.name()
                    ))
                })?;
                if input == VideoInput::SrgbRgba {
                    return crate::frame_converter::srgb_pixel_format(
                        video,
                        cpu_input_format_hint,
                        mode,
                    );
                }
                Ok(choose_video_pixel_format(
                    config.format,
                    video,
                    cpu_input_format_hint,
                    mode,
                ))
            };
            let make_encoder = |codec: ffmpeg::Codec| -> crate::codec::EncoderOpenResult<_> {
                let hardware = is_hardware_video_encoder(&codec);
                if hardware && force_hardware_failure {
                    return Err(RecordingExportError::Encode(
                        "benchmark forced hardware initialization failure".into(),
                    )
                    .into());
                }
                let pixel = select_pixel(codec, config.format.encoder_mode(hardware))?;
                crate::codec::open_with_hardware_compatibility(purpose, hardware, |profile| {
                    let open = |preset| {
                        let encoder = open_encoder(codec, pixel, profile, preset)?;
                        let applied = (config.format == ExportFormat::Mp4)
                            .then(|| {
                                AppliedPreset::opened(&encoder, config.video.speed, preset, profile)
                            })
                            .flatten();
                        Ok((encoder, applied))
                    };
                    crate::presets::open_encoder(codec.name(), profile, request, open)
                })
                .map(|(encoder, applied)| (encoder, applied, pixel))
            };

            let mut candidates = candidates.into_iter();
            let (video_encoder, (encoder, applied, pixel_format)) = loop {
                let codec = candidates.next().expect("non-empty encoder candidates");
                let attempt = make_encoder(codec);
                if !gpu_enabled && !force_hardware_failure && is_hardware_video_encoder(&codec) {
                    crate::codec::record_cpu_encoder_probe(
                        codec.name(),
                        purpose,
                        attempt.as_ref().err(),
                    );
                }
                match attempt {
                    Ok(opened) => break (codec.name().to_owned(), opened),
                    Err(error) if candidates.len() == 0 => return Err(error.into_error()),
                    Err(_) => continue,
                }
            };
            (
                Some((encoder, applied)),
                requested_video_encoder,
                video_encoder,
                pixel_format,
            )
        };

        let (encoder, applied_preset) = opened.unzip();
        let applied_preset = applied_preset.flatten();
        let stream_index = {
            let mut stream = output
                .add_stream(encoder.as_ref().and_then(|encoder| encoder.codec()))
                .map_err(|error| {
                    RecordingExportError::Encode(format!(
                        "failed to add streaming video track: {error}"
                    ))
                })?;
            stream.set_time_base(video_time_base);
            stream.set_rate(video_frame_rate);
            stream.set_avg_frame_rate(video_frame_rate);
            if let Some(encoder) = &encoder {
                stream.set_parameters(encoder);
                if let Some(matrix) =
                    source_encoding.and_then(|video| video.display_matrix.as_ref())
                {
                    // The muxer owns the stream's codec parameters and their side-data allocation.
                    unsafe {
                        let params = &mut *stream.parameters().as_mut_ptr();
                        let side = ffmpeg::ffi::av_packet_side_data_new(
                            &mut params.coded_side_data,
                            &mut params.nb_coded_side_data,
                            ffmpeg::codec::packet::side_data::Type::DisplayMatrix.into(),
                            matrix.len(),
                            0,
                        );
                        if side.is_null() {
                            return Err(RecordingExportError::Export(
                                "failed to allocate video display matrix".into(),
                            ));
                        }
                        std::ptr::copy_nonoverlapping(matrix.as_ptr(), (*side).data, matrix.len());
                    }
                }
            } else if config.format == ExportFormat::Apng {
                stream.set_parameters(crate::apng_encoder::muxer_parameters(
                    config.width,
                    config.height,
                )?);
            } else {
                stream.set_parameters(crate::gif_encoder::muxer_parameters(
                    config.width,
                    config.height,
                )?);
            }
            stream.index()
        };
        let mut audio = create_audio_states(
            &mut output,
            staging_path,
            config.format,
            global_header,
            &config.audio,
            config.encode_threads,
            audio_input_channels,
        )?;
        let mut options = ffmpeg::Dictionary::new();
        match config.format {
            ExportFormat::Gif => options.set(
                "loop",
                if config.loop_animated_images {
                    "0"
                } else {
                    "-1"
                },
            ),
            ExportFormat::Apng => options.set(
                "plays",
                if config.loop_animated_images {
                    "0"
                } else {
                    "1"
                },
            ),
            ExportFormat::Webp => options.set(
                "loop",
                if config.loop_animated_images {
                    "0"
                } else {
                    "1"
                },
            ),
            ExportFormat::Mp4 | ExportFormat::M4a => {}
        }
        if fragmented {
            options.set("movflags", "frag_every_frame+empty_moov+default_base_moof");
        }
        if config.format == ExportFormat::Mp4
            && (input_canvas.is_some()
                || export_preset.is_some()
                || applied_preset.is_some()
                || !config.audio.is_empty())
        {
            let mut metadata = output.metadata().to_owned();
            if let Some((width, height)) = input_canvas {
                metadata.set(CANVAS_METADATA, &format!("{width}x{height}"));
            }
            if let Some(speed) = export_preset {
                metadata.set(
                    crate::presets::EXPORT_PRESET_KEY,
                    &(speed as u8).to_string(),
                );
                if request.base > speed {
                    metadata.set(
                        crate::presets::EXPORT_BASE_KEY,
                        &(request.base as u8).to_string(),
                    );
                }
            }
            if let Some(preset) = &applied_preset {
                metadata.set(crate::presets::METADATA_KEY, &preset.encode());
            }
            output.set_metadata(metadata);
            if !config.audio.is_empty() {
                crate::codec::write_audio_bitrate_metadata(&mut output, &config.audio);
            }
            options.set(
                "movflags",
                if fragmented {
                    "frag_every_frame+empty_moov+default_base_moof+use_metadata_tags"
                } else {
                    "use_metadata_tags"
                },
            );
        }
        output.write_header_with(options).map_err(|error| {
            RecordingExportError::Export(format!(
                "failed to write streaming output header: {error}"
            ))
        })?;
        let stream_time_base = output
            .stream(stream_index)
            .map(|stream| stream.time_base())
            .ok_or_else(|| {
                RecordingExportError::Encode(
                    "streaming video track disappeared after header write".to_string(),
                )
            })?;
        for audio in &mut audio {
            audio.stream_time_base = output
                .stream(audio.stream_index)
                .map(|stream| stream.time_base())
                .ok_or_else(|| {
                    RecordingExportError::Encode(
                        "streaming audio track disappeared after header write".to_string(),
                    )
                })?;
        }
        let conversion = if gpu_enabled {
            Conversion::Surface
        } else if direct_image {
            Conversion::DirectRgba
        } else {
            Conversion::Cpu {
                converter: CpuConverter::new(
                    config.format,
                    config.width,
                    config.height,
                    pixel_format,
                    0,
                )?,
                frame: ffmpeg::frame::Video::new(pixel_format, config.width, config.height),
            }
        };
        let (backend, effective_conversion_threads) = conversion.details();
        let report = StreamingEncoderReport::default();
        #[cfg(feature = "bench-timing")]
        let report = {
            let mut report = report;
            report.timings.begin();
            report
        };
        let used_hardware_video_encoder = encoder
            .as_ref()
            .is_some_and(opened_video_encoder_uses_hardware);
        let video_time_base = encoder
            .as_ref()
            .map_or(video_time_base, |encoder| encoder.time_base());
        let effective_encode_threads = encoder.as_ref().map_or(0, |encoder| {
            // SAFETY: the encoder owns this live codec context.
            unsafe { (*encoder.as_ptr()).thread_count.max(0) as usize }
        });
        let mut result = Self {
            applied_preset,
            offline_mp4: config.format == ExportFormat::Mp4
                && purpose == VideoEncoderPurpose::OfflineOutput,
            format: config.format,
            loop_images: config.loop_animated_images,
            #[cfg(any(test, feature = "bench-experiments"))]
            injected_failure: None,
            recovery: None,
            audio_output: None,
            output: Some(output),
            encoder: match config.format {
                ExportFormat::Gif => StreamingVideoEncoder::Gif(
                    crate::gif_encoder::GifEncoder::new(config.video.quality),
                ),
                ExportFormat::Apng => {
                    StreamingVideoEncoder::Apng(crate::apng_encoder::ApngEncoder::new(
                        crate::animation::compression_level(
                            config.format,
                            config.video.speed,
                            purpose,
                        )
                        .expect("APNG compression level"),
                    ))
                }
                _ => StreamingVideoEncoder::Ffmpeg(encoder.expect("opened codec")),
            },
            video_time_base,
            image_packet: None,
            stream_index,
            stream_time_base,
            last_video_mux_dts: None,
            first_packet: None,
            conversion,
            #[cfg(target_os = "macos")]
            input,
            #[cfg(windows)]
            hardware_frames,
            width: config.width,
            height: config.height,
            fps,
            pending: None,
            frame_reuse: VideoFrameReuse::Encode,
            admitted_frames: 0,
            spare_rgba: RasterBuffer::new(),
            input_canvas,
            pending_timed_durations: VideoPacketDurations::default(),
            audio,
            staging: Some(staging),
            playback_source: false,
            report: StreamingEncoderReport {
                requested_video_encoder,
                video_encoder,
                pixel_format: format!("{pixel_format:?}"),
                conversion_threads: 0,
                conversion_backend: backend.into(),
                effective_conversion_threads,
                effective_encode_threads,
                hardware_fallback: config.hardware_requested() && !used_hardware_video_encoder,
                used_hardware_video_encoder,
                audio_encoder: config
                    .audio
                    .first()
                    .and_then(|_| choose_audio_codec(config.format))
                    .map(|codec| codec.name().to_string()),
                ..report
            },
            finished: false,
            final_duration_us: None,
        };
        if input == VideoInput::SrgbRgba
            && purpose == VideoEncoderPurpose::LiveOutput
            && !used_hardware_video_encoder
        {
            let threads = crate::frame_converter::live_srgb_conversion_threads(
                &config,
                crate::codec::auto_thread_count_from_physical_cores(),
            );
            // Additional workers are optional. Keep the initialized single-threaded
            // converter if the system cannot provide them.
            let _ = result.configure_conversion_threads(threads);
        }
        Ok(result)
    }

    /// Choose CPU color conversion workers before the first video submission.
    /// Direct RGBA input needs no workers. If the requested converter cannot
    /// be created, the original stays usable.
    pub fn set_conversion_threads(&mut self, threads: u8) -> Result<()> {
        self.configure_conversion_threads(threads)
    }

    pub(crate) fn configure_conversion_threads(&mut self, threads: u8) -> Result<()> {
        if matches!(self.conversion, Conversion::Surface) {
            return if threads == 0 {
                Ok(())
            } else {
                Err(RecordingExportError::InvalidConfig(
                    "CPU conversion workers do not apply to GPU input".into(),
                ))
            };
        }
        if self.pending.is_some() || self.report.encoded_frames != 0 || threads > 4 {
            return Err(RecordingExportError::InvalidConfig(
                "conversion workers require an unstarted encoder and at most four threads".into(),
            ));
        }
        if self.report.conversion_threads == threads {
            return Ok(());
        }
        let Conversion::Cpu { converter, frame } = &mut self.conversion else {
            return Ok(());
        };
        *converter = CpuConverter::new(
            self.format,
            self.width,
            self.height,
            frame.format(),
            threads,
        )?;
        let (backend, effective) = self.conversion.details();
        self.report.conversion_threads = threads;
        self.report.conversion_backend = backend.into();
        self.report.effective_conversion_threads = effective;
        Ok(())
    }

    #[cfg(feature = "bench-timing")]
    pub fn record_worker_queue_time(&mut self, duration: std::time::Duration) {
        self.report
            .timings
            .stages
            .entry("pipeline.encoder_queue")
            .or_default()
            .push(duration);
    }

    /// A held picture can start earlier than its latest observation.
    fn checked_video_pts(&self, pts: u64) -> Result<i64> {
        let pts = i64::try_from(pts)
            .map_err(|_| RecordingExportError::InvalidConfig("video PTS overflow".into()))?;
        if self
            .pending
            .as_ref()
            .is_some_and(|pending| pts < pending.last_observed_pts)
        {
            return Err(RecordingExportError::InvalidConfig(
                "video PTS moved backward".into(),
            ));
        }
        Ok(pts)
    }

    pub fn push_rgba_frame(&mut self, timestamp_ms: u64, rgba: &[u8]) -> Result<()> {
        let pts = ((u128::from(timestamp_ms) * u128::from(self.fps) + 500) / 1_000)
            .min(i64::MAX as u128) as i64;
        self.push_rgba_frame_at_pts(pts as u64, rgba)
    }

    /// Submit using the encoder's integer frame time base without millisecond rounding.
    pub fn push_rgba_frame_at_pts(&mut self, pts: u64, rgba: &[u8]) -> Result<()> {
        let (width, height) = self.input_canvas.unwrap_or((self.width, self.height));
        let expected = width as usize * height as usize * 4;
        if rgba.len() != expected {
            return Err(RecordingExportError::InvalidConfig(format!(
                "streaming RGBA frame has {} bytes; expected {expected}",
                rgba.len()
            )));
        }
        self.push_copied_frame(pts, |owned, coded| {
            if (width, height) == (coded.width, coded.height) {
                owned.copy_from_slice(rgba);
                return Ok(());
            }
            snow_media::convert::copy_packed_to_canvas(
                rgba,
                width as usize * 4,
                snow_media::geometry::PixelSize { width, height },
                owned,
                coded,
                false,
            )
            .map_err(|e| RecordingExportError::InvalidConfig(e.to_string()))
        })
    }

    /// Map the compositor image only during readback. Swizzle and extend its
    /// edges directly into the reusable pending buffer, before submitting it.
    #[cfg(target_os = "macos")]
    pub fn push_packed_frame_at_pts(
        &mut self,
        pts: u64,
        image: &snow_media::macos::PixelBuffer,
    ) -> Result<()> {
        let size = image.size();
        if (size.width, size.height) != self.input_canvas.unwrap_or((self.width, self.height)) {
            return Err(RecordingExportError::InvalidConfig(
                "packed image does not match recording canvas".into(),
            ));
        }
        self.push_copied_frame(pts, |owned, coded| {
            image
                .copy_packed_to_canvas(
                    owned,
                    coded,
                    image.format() == snow_media::PixelFormat::Bgra8,
                )
                .map_err(|e| RecordingExportError::Encode(e.to_string()))
        })
    }

    fn push_copied_frame(
        &mut self,
        pts: u64,
        copy: impl FnOnce(&mut [u8], snow_media::geometry::PixelSize) -> Result<()>,
    ) -> Result<()> {
        let coded = snow_media::geometry::PixelSize {
            width: self.width,
            height: self.height,
        };
        self.spare_rgba.resize(
            coded
                .byte_len(4)
                .map_err(|e| RecordingExportError::InvalidConfig(e.to_string()))?,
            0,
        );
        #[cfg(feature = "bench-timing")]
        let copy_started = std::time::Instant::now();
        copy(&mut self.spare_rgba, coded)?;
        let owned = std::mem::take(&mut self.spare_rgba);
        #[cfg(feature = "bench-timing")]
        {
            self.report.timings.copied_bytes += owned.len() as u64;
            self.report
                .timings
                .record("encode.pending_copy", copy_started);
        }
        self.spare_rgba = self.push_coded_rgba_frame_at_pts(pts, owned)?;
        Ok(())
    }

    /// Transfer mapped raster ownership. If padding or coalescing leaves the
    /// submitted allocation free, return it intact. Otherwise return the prior
    /// pending raster, or an empty buffer on the first submission.
    pub fn push_raster_rgba_frame_at_pts(
        &mut self,
        pts: u64,
        rgba: RasterBuffer,
    ) -> Result<RasterBuffer> {
        if self.input_canvas.is_some() {
            self.push_rgba_frame_at_pts(pts, &rgba)?;
            return Ok(rgba);
        }
        self.push_coded_rgba_frame_at_pts(pts, rgba)
    }

    fn push_coded_rgba_frame_at_pts(
        &mut self,
        pts: u64,
        rgba: RasterBuffer,
    ) -> Result<RasterBuffer> {
        if matches!(self.conversion, Conversion::Surface) {
            return Err(RecordingExportError::InvalidConfig(
                "GPU encoder requires a GPU surface".into(),
            ));
        }
        let pts = self.checked_video_pts(pts)?;
        let expected = self.width as usize * self.height as usize * 4;
        if rgba.len() != expected {
            return Err(RecordingExportError::InvalidConfig(format!(
                "streaming RGBA frame has {} bytes; expected {expected}",
                rgba.len()
            )));
        }
        #[cfg(feature = "bench-timing")]
        {
            self.report.timings.submitted_pts.push(pts);
            self.report
                .timings
                .admissions
                .push((pts, std::time::Instant::now()));
        }
        let max_hold_ticks = self.max_hold_ticks();
        let mut converted = false;
        if let Some(pending) = self.pending.as_mut() {
            // Compare complete visible pixels, including every overlay. A held
            // frame can span many slots; its start PTS must remain unchanged.
            let cpu_conversion = matches!(self.conversion, Conversion::Cpu { .. });
            let compare = match self.frame_reuse {
                VideoFrameReuse::Encode => false,
                VideoFrameReuse::ReuseConversion => cpu_conversion && pts - pending.pts == 1,
                VideoFrameReuse::Coalesce => pts > pending.pts,
            };
            if compare && let PendingPixels::Packed { rgba: previous, .. } = &pending.pixels {
                #[cfg(feature = "bench-timing")]
                {
                    self.report.timings.cpu_reuse_checks += 1;
                }
                if *previous == rgba {
                    if self.frame_reuse == VideoFrameReuse::Coalesce
                        && ((pts - pending.pts) as u128) < max_hold_ticks
                    {
                        pending.last_observed_pts = pts;
                        self.report.coalesced_frames =
                            self.report.coalesced_frames.saturating_add(1);
                        return Ok(rgba);
                    }
                    converted = cpu_conversion;
                }
            }
        }
        self.admit_video_frame(pts, PendingPixels::Packed { rgba, converted })?;
        Ok(std::mem::take(&mut self.spare_rgba))
    }

    /// Only a correction at the pending picture's start can replace it in full.
    /// A correction later in a hold must first encode the preceding interval.
    fn admit_video_frame(&mut self, pts: i64, pixels: PendingPixels) -> Result<()> {
        if let Some(pending) = &mut self.pending {
            debug_assert!(pts >= pending.last_observed_pts);
            if pts == pending.pts {
                if let PendingPixels::Packed { rgba, .. } =
                    std::mem::replace(&mut pending.pixels, pixels)
                {
                    self.spare_rgba = rgba;
                }
                self.report.coalesced_frames = self.report.coalesced_frames.saturating_add(1);
                return Ok(());
            }
            let duration = pts - pending.pts;
            if let Err(error) = self.encode_pending(duration) {
                self.admitted_frames += 1; // The new image could not be queued either.
                return Err(error);
            }
        }
        if let Some(state) = self.recovery.as_mut() {
            state.current_start.get_or_insert(pts);
        }
        self.admitted_frames += 1;
        self.pending = Some(PendingFrame {
            pts,
            last_observed_pts: pts,
            pixels,
        });
        Ok(())
    }

    pub fn set_frame_reuse(&mut self, policy: VideoFrameReuse) {
        self.frame_reuse = policy;
    }

    fn max_hold_ticks(&self) -> u128 {
        // Reserve the exclusive next tick in bounded animation delays. libwebp
        // also rejects input timestamp gaps beyond its 24-bit duration.
        match self.format {
            ExportFormat::Gif => u128::from(u16::MAX) * u128::from(self.fps) / 100,
            ExportFormat::Apng => u128::from(u16::MAX) * u128::from(self.fps),
            ExportFormat::Webp => 0xff_ffff * u128::from(self.fps) / 1000,
            _ => u128::MAX,
        }
    }

    /// Advance a known unchanged image without composing or copying its pixels.
    /// The encoder owns its presentation hold, including format delay limits.
    pub fn observe_unchanged_video_frame_at_pts(&mut self, pts: u64) -> Result<()> {
        self.repeat_video_frame_at_pts(pts, false)
    }

    /// Repeat the pending image when replay has already proved pixel identity.
    /// Retain the existing delay limits and, when requested, every output PTS,
    /// without copying or comparing the canvas again.
    pub(crate) fn repeat_video_frame_at_pts(&mut self, pts: u64, keep_pts: bool) -> Result<()> {
        let pts = self.checked_video_pts(pts)?;
        self.repeat_pending_frame(pts, keep_pts)
    }

    fn repeat_pending_frame(&mut self, pts: i64, keep_pts: bool) -> Result<()> {
        let max_hold_ticks = self.max_hold_ticks();
        let pending = self.pending.as_mut().ok_or_else(|| {
            RecordingExportError::InvalidConfig("no pending video frame to repeat".into())
        })?;
        if pts <= pending.last_observed_pts {
            return Err(RecordingExportError::InvalidConfig(
                "repeated video PTS must advance".into(),
            ));
        }
        #[cfg(feature = "bench-timing")]
        {
            self.report.timings.submitted_pts.push(pts);
            self.report
                .timings
                .admissions
                .push((pts, std::time::Instant::now()));
        }
        if !keep_pts && ((pts - pending.pts) as u128) < max_hold_ticks {
            pending.last_observed_pts = pts;
            self.report.coalesced_frames = self.report.coalesced_frames.saturating_add(1);
            return Ok(());
        }
        // Flush only complete bounded holds. A late observation can span many
        // limits; its remaining tail still belongs to the pending image.
        let duration = if keep_pts {
            pts - pending.pts
        } else {
            let limit = max_hold_ticks.min(i64::MAX as u128) as i64;
            (pts - pending.pts) / limit * limit
        };
        let next_pts = pending.pts + duration;
        // Keep the same raster or AVFrame across the hold, without taking
        // an extra buffer reference or cycling it through the spare pool.
        let mut pending = self.pending.take().expect("validated pending frame");
        self.write_pending(&mut pending, duration)?;
        self.admitted_frames += 1;
        pending.pts = next_pts;
        pending.last_observed_pts = pts;
        self.pending = Some(pending);
        Ok(())
    }

    /// Submit PCM to a single-track output. Multi-track outputs require explicit routing.
    pub fn push_audio_pcm_i16(&mut self, timestamp_ms: u64, samples: &[i16]) -> Result<()> {
        if self.audio.len() != 1 {
            return Err(RecordingExportError::InvalidConfig(
                "unaddressed PCM requires exactly one audio track".into(),
            ));
        }
        let id = self.audio[0].track_id.clone();
        self.push_audio_track_pcm_i16(&id, timestamp_ms, samples)
    }

    /// Submit interleaved PCM on the shared active recording timeline to one track.
    pub fn push_audio_track_pcm_i16(
        &mut self,
        track_id: &str,
        timestamp_ms: u64,
        samples: &[i16],
    ) -> Result<()> {
        let audio = self
            .audio
            .iter_mut()
            .find(|audio| audio.track_id == track_id)
            .ok_or_else(|| {
                RecordingExportError::InvalidConfig(format!(
                    "unknown streaming audio track: {track_id}"
                ))
            })?;
        let output = self
            .audio_output
            .as_mut()
            .or(self.output.as_mut())
            .ok_or_else(|| {
                RecordingExportError::Encode("streaming output is already closed".to_string())
            })?;
        audio.push_pcm(timestamp_ms, samples, output, &mut self.report)
    }

    pub fn has_audio_track(&self, track_id: &str) -> bool {
        self.audio.iter().any(|audio| audio.track_id == track_id)
    }
    /// Exact PCM admission in the track's input sample-rate time base.
    pub fn push_audio_track_pcm_i16_at_frame(
        &mut self,
        track_id: &str,
        frame: u64,
        samples: &[i16],
    ) -> Result<()> {
        let audio = self
            .audio
            .iter_mut()
            .find(|audio| audio.track_id == track_id)
            .ok_or_else(|| {
                RecordingExportError::InvalidConfig(format!(
                    "unknown streaming audio track: {track_id}"
                ))
            })?;
        let output = self
            .audio_output
            .as_mut()
            .or(self.output.as_mut())
            .ok_or_else(|| {
                RecordingExportError::Encode("streaming output is already closed".into())
            })?;
        audio.push_pcm_at_frame(frame, samples, output, &mut self.report)
    }

    pub fn has_audio(&self) -> bool {
        !self.audio.is_empty()
    }

    /// Poll asynchronous native encoders even when the desktop has not changed.
    /// This also releases referenced surfaces when the bounded pool is full.
    #[cfg(windows)]
    pub fn poll_gpu_packets(&mut self) -> Result<()> {
        if self.hardware_frames.is_some() {
            self.drain_available_packets()?;
        }
        Ok(())
    }

    /// Submit changed images, and establish a durable image before coalescing
    /// static slots. Pending frames alone cannot survive a failed segment.
    pub fn needs_video_frame(&self, changed: bool) -> bool {
        changed || (self.recovery.is_some() && self.report.video_packets == 0)
    }

    #[cfg(windows)]
    pub fn allocate_gpu_frame(&self) -> Result<Option<crate::gpu::GpuEncoderFrame>> {
        self.hardware_frames
            .as_ref()
            .ok_or_else(|| RecordingExportError::InvalidConfig("encoder has no GPU input".into()))?
            .allocate()
    }

    #[cfg(target_os = "macos")]
    pub fn push_native_frame_at_pts(
        &mut self,
        pts: u64,
        image: snow_media::macos::PixelBuffer,
    ) -> Result<()> {
        if self.finished || self.output.is_none() {
            return Err(RecordingExportError::InvalidConfig(
                "encoder is closed".into(),
            ));
        }
        if self.input != VideoInput::Native(image.format())
            || image.size().width != self.width
            || image.size().height != self.height
        {
            return Err(RecordingExportError::InvalidConfig(
                "native frame does not match encoder layout".into(),
            ));
        }
        let pts = self.checked_video_pts(pts)?;
        let frame = crate::videotoolbox::frame(image)?;
        self.admit_video_frame(pts, PendingPixels::Prepared(frame))
    }

    /// The exact CPU transport pixel format accepted by this encoding backend.
    pub fn input_pixel_format(&self) -> ffmpeg::format::Pixel {
        match &self.encoder {
            StreamingVideoEncoder::Gif(_) | StreamingVideoEncoder::Apng(_) => {
                ffmpeg::format::Pixel::RGBA
            }
            StreamingVideoEncoder::Ffmpeg(encoder) => encoder.format(),
        }
    }

    /// Convert a borrowed RGBA image through the normal encoder color pipeline.
    /// Retimed recordings can retain this immutable result across repeated FPS slots
    /// without allocating or comparing additional full-resolution RGBA canvases.
    pub(crate) fn prepare_rgba_video_frame(
        &mut self,
        frame: &ffmpeg::frame::Video,
    ) -> Result<ffmpeg::frame::Video> {
        if self.finished
            || self.output.is_none()
            || frame.format() != ffmpeg::format::Pixel::RGBA
            || frame.width() != self.width
            || frame.height() != self.height
        {
            return Err(RecordingExportError::InvalidConfig(
                "RGBA frame does not match encoder input".into(),
            ));
        }
        let mut retained = match &mut self.conversion {
            Conversion::DirectRgba => {
                validate_cpu_video_frame(frame)?;
                retain_video_frame(frame)?
            }
            Conversion::Cpu {
                converter,
                frame: output,
            } => {
                // This conversion overwrites the scratch frame. A pending
                // repeat must regenerate its pixels if it is sent next.
                if let Some(pending) = &mut self.pending
                    && let PendingPixels::Packed { converted, .. } = &mut pending.pixels
                {
                    *converted = false;
                }
                ensure_video_frame_writable(output)?;
                converter.run(frame, output)?;
                retain_video_frame(output)?
            }
            Conversion::Surface => {
                return Err(RecordingExportError::InvalidConfig(
                    "GPU encoder requires a GPU surface".into(),
                ));
            }
        };
        self.encoder.tag_frame(&mut retained);
        Ok(retained)
    }

    /// Admit a converted CPU frame without a second color conversion or pixel copy.
    /// The caller transfers immutable storage; FFmpeg retains it until packet drain.
    /// Every plane must be contained in a reference-counted allocation; invalid
    /// dimensions, strides or missing storage return an error before admission.
    pub fn push_prepared_video_frame_at_pts(
        &mut self,
        pts: u64,
        frame: ffmpeg::frame::Video,
    ) -> Result<()> {
        let pts = self.checked_video_pts(pts)?;
        if self.coalesce_prepared_frame(pts, &frame)? {
            return Ok(());
        }
        self.submit_prepared_frame(pts, frame)
    }

    fn coalesce_prepared_frame(&mut self, pts: i64, frame: &ffmpeg::frame::Video) -> Result<bool> {
        if self.finished
            || self.output.is_none()
            || frame.width() != self.width
            || frame.height() != self.height
            || frame.format() != self.input_pixel_format()
        {
            return Err(RecordingExportError::InvalidConfig(
                "prepared frame does not match encoder".into(),
            ));
        }
        // Validate before av_frame_ref can copy unowned storage. Identical decoded
        // pictures can extend a normal trim's hold without taking another lease.
        let pixels = validate_cpu_video_frame(frame)?;
        if self.offline_mp4
            && self.frame_reuse == VideoFrameReuse::Coalesce
            && let Some(pending) = &self.pending
            && pts > pending.last_observed_pts
            && let PendingPixels::Prepared(previous) = &pending.pixels
            && pixels.matches(previous)
        {
            self.repeat_pending_frame(pts, false)?;
            return Ok(true);
        }
        Ok(false)
    }

    fn submit_prepared_frame(&mut self, pts: i64, mut frame: ffmpeg::frame::Video) -> Result<()> {
        if self.offline_mp4 {
            // A trim may start mid-GOP. AMF and the software encoders treat
            // decoded picture types as commands, even on a different timeline.
            frame.set_kind(ffmpeg::picture::Type::None);
            unsafe { (*frame.as_mut_ptr()).flags &= !ffmpeg::ffi::AV_FRAME_FLAG_KEY };
        }
        self.encoder.tag_frame(&mut frame);
        self.admit_video_frame(pts, PendingPixels::Prepared(frame))
    }

    /// Retain immutable prepared pixels while the caller reuses its frame shell.
    /// Callers must make retained storage writable before composing into it again.
    pub fn push_prepared_video_frame_ref_at_pts(
        &mut self,
        pts: u64,
        frame: &ffmpeg::frame::Video,
    ) -> Result<()> {
        let pts = self.checked_video_pts(pts)?;
        if self.coalesce_prepared_frame(pts, frame)? {
            return Ok(());
        }
        self.submit_prepared_frame(pts, retain_video_frame(frame)?)
    }

    #[cfg(windows)]
    pub fn push_gpu_frame_at_pts(
        &mut self,
        pts: u64,
        frame: crate::gpu::GpuEncoderFrame,
    ) -> Result<()> {
        let pts = self.checked_video_pts(pts)?;
        let native = self
            .hardware_frames
            .as_ref()
            .ok_or_else(|| RecordingExportError::InvalidConfig("encoder has no GPU input".into()))?
            .encode_frame(frame)?;
        self.admit_video_frame(pts, PendingPixels::Prepared(native))
    }

    fn send_prepared_frame(
        &mut self,
        frame: &mut ffmpeg::frame::Video,
        pts: i64,
        duration: i64,
    ) -> Result<()> {
        #[cfg(any(test, feature = "bench-experiments"))]
        self.check_injected_failure(GpuFailureStage::Submission)?;
        set_video_frame_timing(frame, pts, duration);
        #[cfg(windows)]
        if self.hardware_frames.is_some() {
            unsafe {
                (*frame.as_mut_ptr()).chroma_location =
                    ffmpeg::ffi::AVChromaLocation::AVCHROMA_LOC_LEFT;
                (*frame.as_mut_ptr()).color_range = ffmpeg::ffi::AVColorRange::AVCOL_RANGE_MPEG;
                (*frame.as_mut_ptr()).colorspace = ffmpeg::ffi::AVColorSpace::AVCOL_SPC_BT709;
                (*frame.as_mut_ptr()).color_primaries =
                    ffmpeg::ffi::AVColorPrimaries::AVCOL_PRI_BT709;
                (*frame.as_mut_ptr()).color_trc =
                    ffmpeg::ffi::AVColorTransferCharacteristic::AVCOL_TRC_BT709;
            }
        }
        #[cfg(windows)]
        if let Some(frames) = &self.hardware_frames {
            let device = frames.device.clone();
            let _lock = device.lock();
            unsafe { device.context().Flush() };
        }
        retry_send(
            self,
            |state| {
                state
                    .encoder
                    .ffmpeg_mut()
                    .expect("opened codec")
                    .send_frame(frame)
            },
            |state| state.drain_available_packets(),
        )
    }

    fn queue_image_packet(&mut self, mut packet: ffmpeg::Packet, pts: i64) {
        packet.set_pts(Some(pts));
        packet.set_dts(Some(pts));
        self.image_packet = Some(packet);
    }

    fn track_video_duration(&mut self, pts: i64, duration: i64) {
        // libwebp_anim emits a single assembled packet at EOF. Its internal
        // frame delays come from input PTS, so only the first PTS can match.
        if self.format != ExportFormat::Webp || self.pending_timed_durations.is_empty() {
            self.pending_timed_durations
                .push_back((pts, duration.max(1)));
        }
    }

    fn drain_available_packets(&mut self) -> Result<()> {
        self.drain_packets(false)
    }

    fn drain_packets(&mut self, flushing: bool) -> Result<()> {
        #[cfg(any(test, feature = "bench-experiments"))]
        self.check_injected_failure(GpuFailureStage::Drain)?;
        let output = self
            .output
            .as_mut()
            .ok_or_else(|| RecordingExportError::Encode("streaming output is closed".into()))?;
        loop {
            let mut packet = if self.encoder.ffmpeg().is_none() {
                match self.image_packet.take() {
                    Some(packet) => packet,
                    None => return Ok(()),
                }
            } else {
                let mut packet = ffmpeg::Packet::empty();
                match self
                    .encoder
                    .ffmpeg_mut()
                    .expect("opened codec")
                    .receive_packet(&mut packet)
                {
                    Ok(()) => {}
                    Err(ffmpeg::Error::Eof) => return Ok(()),
                    Err(cause) if crate::ffmpeg_util::is_eagain(&cause) && !flushing => {
                        return Ok(());
                    }
                    // After accepted EOF the codec must progress to EOF. Never spin
                    // indefinitely on a broken driver during asynchronous stop.
                    Err(cause) => {
                        return Err(RecordingExportError::Encode(format!(
                            "video packet drain: {cause}"
                        )));
                    }
                }
                packet
            };
            let native_timing = VideoPacketTiming::from(&packet);
            if flushing && self.report.encoded_frames <= 2 && self.report.video_encoder == "libx265"
            {
                // x265's B-pyramid delay is initialized by the third input.
                // Shorter clips cannot contain a reordered B-frame, but older
                // x265 versions still subtract that uninitialized delay. Their
                // decode order equals presentation order, including held frames.
                packet.set_dts(packet.pts());
            }
            let matched = self.pending_timed_durations.apply(&mut packet, flushing);
            if self.offline_mp4 && !matched {
                return Err(RecordingExportError::Encode(
                    "MP4 encoder returned an unexpected picture timestamp".into(),
                ));
            }
            #[cfg(feature = "bench-timing")]
            self.report.timings.packet(packet.pts());
            packet.set_stream(self.stream_index);
            packet.rescale_ts(self.video_time_base, self.stream_time_base);
            if let Some(duration_us) = self.final_duration_us {
                use ffmpeg::Rescale;
                let end = (duration_us.min(i64::MAX as u64) as i64)
                    .rescale(ffmpeg::Rational(1, 1_000_000), self.stream_time_base);
                if let Some(pts) = packet.pts() {
                    packet.set_duration(packet.duration().min(end.saturating_sub(pts).max(1)));
                }
            }
            // av_interleaved_write_frame consumes/unrefs the packet even on failure.
            // Snapshot the actual submitted values before crossing that boundary.
            let mux_timing = VideoPacketTiming::from(&packet);
            if let Err(cause) = packet.write_interleaved(output) {
                let message = video_mux_failure_message(
                    &self.report,
                    self.format,
                    (self.width, self.height),
                    self.fps,
                    self.video_time_base,
                    self.stream_time_base,
                    native_timing,
                    mux_timing,
                    self.last_video_mux_dts,
                    flushing,
                    cause,
                );
                // Route through FFmpeg's diagnostic callback, which the application
                // connects to its file logger. Keep the user-facing error concise.
                if let Ok(message) = std::ffi::CString::new(message) {
                    // SAFETY: Both format and message are live NUL-terminated strings.
                    unsafe {
                        ffmpeg::ffi::av_log(
                            std::ptr::null_mut(),
                            ffmpeg::ffi::AV_LOG_ERROR,
                            c"%s\n".as_ptr(),
                            message.as_ptr(),
                        );
                    }
                }
                let message = format!("video packet mux: {cause}");
                // Distinguish invalid packet timing from an output write failure.
                return Err(match cause {
                    ffmpeg::Error::Other {
                        errno: ffmpeg::error::EINVAL,
                    }
                    | ffmpeg::Error::InvalidData => RecordingExportError::Encode(message),
                    _ => RecordingExportError::Export(message),
                });
            }
            if let Some(notify) = self.first_packet.take() {
                use ffmpeg::Rescale;
                notify(
                    mux_timing
                        .pts
                        .map(|pts| pts.rescale(self.stream_time_base, (1, 1000))),
                );
            }
            self.last_video_mux_dts = mux_timing.dts;
            self.report.video_packets += 1;
        }
    }

    /// Observe the first video PTS in milliseconds after the muxer accepts it,
    /// including encoders that delay the first packet until finalization.
    pub fn on_first_video_packet(&mut self, notify: impl FnOnce(Option<i64>) + Send + 'static) {
        self.first_packet = Some(Box::new(notify));
    }

    /// Preserve a native recording's staging media if final muxing fails.
    /// Explicit cancellation still removes staging files.
    pub fn retain_failed_output(&mut self) {
        if let Some(staging) = &mut self.staging {
            staging.retain_on_failure = true;
        }
    }

    /// Preserve failed capture media according to the storage layout that owns it.
    /// Explicit cancellation must bypass this operation and drop session staging.
    pub fn preserve_failure(&mut self, cause: &str) -> Option<RecordingExportError> {
        if self.recovery.is_some() {
            self.preserve_recovery_failure(cause)
        } else {
            self.preserve_staging_failure(cause)
        }
    }

    /// Capture's active clock owns this boundary, even when no new pixels were
    /// submitted. Supply it before teardown can advance wall time.
    pub fn preserve_failure_at_duration(
        &mut self,
        cause: &str,
        duration: std::time::Duration,
    ) -> Option<RecordingExportError> {
        self.final_duration_us = Some(
            duration
                .as_nanos()
                .div_ceil(1000)
                .max(1)
                .min(u128::from(u64::MAX)) as u64,
        );
        self.preserve_failure(cause)
    }

    fn preserve_staging_failure(&mut self, cause: &str) -> Option<RecordingExportError> {
        if !self.staging.as_ref()?.retain_on_failure
            || (self.report.encoded_frames == 0 && self.pending.is_none())
        {
            return None;
        }
        // A static recording may have only a pending image. Seal its complete
        // observed interval before dropping the staging lease, even if no frame
        // has reached the codec yet.
        let duration = self.pending.as_ref().map_or(1, |frame| {
            let endpoint = self.final_duration_us.map_or_else(
                || frame.last_observed_pts.saturating_add(1),
                |duration_us| {
                    (u128::from(duration_us) * u128::from(self.fps))
                        .div_ceil(1_000_000)
                        .min(i64::MAX as u128) as i64
                },
            );
            endpoint.saturating_sub(frame.pts).max(1)
        });
        let _ = self.encode_pending(duration);
        if let Some(output) = self.output.as_mut() {
            for audio in &mut self.audio {
                let _ = audio.finish(output, &mut self.report, self.final_duration_us);
            }
        }
        if let Some(encoder) = self.encoder.ffmpeg_mut() {
            let _ = encoder.send_eof();
        }
        let _ = self.drain_packets(true);
        if let Some(output) = self.output.as_mut() {
            let _ = output.write_trailer();
        }
        self.output.take();
        let timeline = format!(
            "fps={}\nframes={}\n",
            self.fps(),
            self.report.encoded_frames
        );
        Some(self.staging.take()?.retain(cause, &timeline))
    }

    pub fn finish(self) -> Result<StreamingEncoderReport> {
        self.finish_inner(None, None)
    }

    /// End the last pending image at an exclusive output-frame boundary.
    pub fn finish_at_pts(self, end_pts: u64) -> Result<StreamingEncoderReport> {
        self.finish_at_pts_inner(end_pts, None)
    }

    /// Keep rational frame PTS while ending the final packet at the accepted Stop time.
    /// The muxer's time base determines the representable endpoint precision.
    pub fn finish_at_duration_ms(self, duration_ms: u64) -> Result<StreamingEncoderReport> {
        self.finish_at_duration_us_inner(
            duration_ms.checked_mul(1000).ok_or_else(|| {
                RecordingExportError::InvalidConfig("video duration overflow".into())
            })?,
            None,
        )
    }
    pub fn finish_at_duration_ms_cancelable(
        self,
        duration_ms: u64,
        cancellation: &snow_core::cancellation::CancellationToken,
    ) -> Result<StreamingEncoderReport> {
        self.finish_at_duration_us_inner(
            duration_ms.checked_mul(1000).ok_or_else(|| {
                RecordingExportError::InvalidConfig("video duration overflow".into())
            })?,
            Some(cancellation),
        )
    }
    /// Exact clip endpoint, including sub-millisecond presentation-frame cuts.
    pub fn finish_at_duration_us_cancelable(
        self,
        duration_us: u64,
        cancellation: &snow_core::cancellation::CancellationToken,
    ) -> Result<StreamingEncoderReport> {
        self.finish_at_duration_us_inner(duration_us, Some(cancellation))
    }

    /// Keep the audio/microsecond endpoint independent of an exact rational video grid.
    pub fn finish_at_duration_us_with_end_pts_cancelable(
        mut self,
        duration_us: u64,
        end_pts: u64,
        cancellation: &snow_core::cancellation::CancellationToken,
    ) -> Result<StreamingEncoderReport> {
        if duration_us == 0 {
            return Err(RecordingExportError::InvalidConfig(
                "video duration must be non-zero".into(),
            ));
        }
        self.final_duration_us = Some(duration_us);
        self.finish_at_pts_inner(end_pts, Some(cancellation))
    }
    fn finish_at_duration_us_inner(
        mut self,
        duration_us: u64,
        cancellation: Option<&snow_core::cancellation::CancellationToken>,
    ) -> Result<StreamingEncoderReport> {
        if duration_us == 0 {
            return Err(RecordingExportError::InvalidConfig(
                "video duration must be non-zero".into(),
            ));
        }
        self.final_duration_us = Some(duration_us);
        let end = (u128::from(duration_us) * u128::from(self.fps)).div_ceil(1_000_000);
        self.finish_at_pts_inner(
            u64::try_from(end).map_err(|_| {
                RecordingExportError::InvalidConfig("video duration overflow".into())
            })?,
            cancellation,
        )
    }

    /// Cancellation may interrupt finalization before publication. The final
    /// rename is serialized with cancel; codec calls themselves may still block.
    pub fn finish_at_pts_cancelable(
        self,
        end_pts: u64,
        cancellation: &snow_core::cancellation::CancellationToken,
    ) -> Result<StreamingEncoderReport> {
        self.finish_at_pts_inner(end_pts, Some(cancellation))
    }

    fn finish_at_pts_inner(
        self,
        end_pts: u64,
        cancellation: Option<&snow_core::cancellation::CancellationToken>,
    ) -> Result<StreamingEncoderReport> {
        let endpoint = i64::try_from(end_pts)
            .map_err(|_| RecordingExportError::InvalidConfig("video endpoint overflow".into()))?;
        if self
            .pending
            .as_ref()
            .is_some_and(|frame| endpoint <= frame.last_observed_pts)
        {
            return Err(RecordingExportError::InvalidConfig(
                "video endpoint must follow the last submitted PTS".into(),
            ));
        }
        self.finish_inner(Some(endpoint), cancellation)
    }

    fn finish_inner(
        mut self,
        end_pts: Option<i64>,
        cancellation: Option<&snow_core::cancellation::CancellationToken>,
    ) -> Result<StreamingEncoderReport> {
        if cancellation.is_some_and(|token| token.is_canceled()) {
            return Err(RecordingExportError::ExportCanceled);
        }
        if self.recovery.is_some() {
            let endpoint = end_pts.unwrap_or_else(|| {
                self.pending
                    .as_ref()
                    .map_or(1, |frame| frame.last_observed_pts + 1)
            });
            return self.finish_recoverable(endpoint, cancellation);
        }
        let result = self.finish_stream(end_pts, cancellation);
        match result {
            Err(error) if !cancellation.is_some_and(|token| token.is_canceled()) => {
                Err(self.preserve_failure(&error.to_string()).unwrap_or(error))
            }
            result => result,
        }
    }

    fn finish_stream(
        &mut self,
        end_pts: Option<i64>,
        cancellation: Option<&snow_core::cancellation::CancellationToken>,
    ) -> Result<StreamingEncoderReport> {
        #[cfg(feature = "bench-timing")]
        let finish_started = std::time::Instant::now();
        let endpoint = end_pts.unwrap_or_else(|| {
            self.pending
                .as_ref()
                .map_or(1, |frame| frame.last_observed_pts + 1)
        });
        let duration = self
            .pending
            .as_ref()
            .map_or(1, |frame| endpoint.saturating_sub(frame.pts).max(1));
        if self.format == ExportFormat::Apng {
            let limit = self.max_hold_ticks().min(i64::MAX as u128) as i64;
            let hold = if self.report.encoded_frames == 0 {
                endpoint.max(1)
            } else {
                duration
            };
            let final_duration = (hold - 1) % limit + 1;
            let final_pts = endpoint.saturating_sub(final_duration);
            let last_us = self.final_duration_us.map_or_else(
                || (final_duration as u64).saturating_mul(1_000_000) / u64::from(self.fps),
                |end| end.saturating_sub(final_pts.max(0) as u64 * 1_000_000 / u64::from(self.fps)),
            );
            let mut numerator = 0;
            let mut denominator = 0;
            unsafe {
                ffmpeg::ffi::av_reduce(
                    &mut numerator,
                    &mut denominator,
                    last_us.max(1).min(i64::MAX as u64) as i64,
                    1_000_000,
                    65535,
                );
                let output = self.output.as_mut().expect("streaming output");
                let status = ffmpeg::ffi::av_opt_set_q(
                    (*output.as_mut_ptr()).priv_data,
                    c"final_delay".as_ptr(),
                    ffmpeg::ffi::AVRational {
                        num: numerator,
                        den: denominator,
                    },
                    0,
                );
                if status < 0 {
                    return Err(RecordingExportError::Encode(
                        ffmpeg::Error::from(status).to_string(),
                    ));
                }
            }
        }
        self.encode_pending(duration)?;
        for audio in &mut self.audio {
            let output = self.output.as_mut().ok_or_else(|| {
                RecordingExportError::Encode("streaming output is already closed".to_string())
            })?;
            audio.finish(output, &mut self.report, self.final_duration_us)?;
        }
        if self.encoder.ffmpeg().is_some() {
            retry_send(
                self,
                |state| state.encoder.ffmpeg_mut().expect("opened codec").send_eof(),
                |state| state.drain_available_packets(),
            )?;
        }
        self.drain_packets(true)?;
        if self.offline_mp4 && !self.pending_timed_durations.is_empty() {
            return Err(RecordingExportError::Encode(
                "MP4 encoder did not return every submitted picture".into(),
            ));
        }
        {
            let output = self.output.as_mut().ok_or_else(|| {
                RecordingExportError::Encode("streaming output is already closed".to_string())
            })?;
            output.write_trailer().map_err(|error| {
                RecordingExportError::Export(format!(
                    "failed to write streaming output trailer: {error}"
                ))
            })?;
        }
        self.output.take();
        crate::animation::preserve_timing(
            self.staging
                .as_ref()
                .map(StagedOutput::path)
                .ok_or_else(|| RecordingExportError::Encode("missing staging path".into()))?,
            self.format,
            (self.width, self.height),
            self.final_duration_us
                .unwrap_or_else(|| endpoint.max(1) as u64 * 1_000_000 / u64::from(self.fps)),
            self.loop_images,
        )?;
        self.report.playback_source = self
            .staging
            .take()
            .expect("open streaming output")
            .publish(cancellation, self.playback_source, || {
                format!(
                    "fps={}\nframes={}\n",
                    self.fps(),
                    self.report.encoded_frames
                )
            })?;
        self.finished = true;
        #[cfg(feature = "bench-timing")]
        self.report
            .timings
            .record("encode.finalize", finish_started);
        Ok(self.report.clone())
    }

    fn encode_pending(&mut self, duration: i64) -> Result<()> {
        let Some(mut pending) = self.pending.take() else {
            return Ok(());
        };
        self.write_pending(&mut pending, duration)?;
        if let PendingPixels::Packed { rgba, .. } = pending.pixels {
            self.spare_rgba = rgba;
        }
        Ok(())
    }

    fn write_pending(&mut self, pending: &mut PendingFrame, duration: i64) -> Result<()> {
        let limit = self.max_hold_ticks().min(i64::MAX as u128) as i64;
        let mut remaining = duration.max(1);
        // Image containers start at the first picture and cannot represent
        // an empty edit. Cover capture startup with that picture while keeping
        // every later boundary on the active clock. Wait until submission so
        // replacement at the same observed PTS still works.
        if self.format.is_animated_image() && self.report.encoded_frames == 0 {
            remaining = remaining.saturating_add(pending.pts);
            pending.pts = 0;
        }
        loop {
            let hold = remaining.min(limit);
            self.encode_pending_image(pending, hold)?;
            remaining -= hold;
            if remaining == 0 {
                break;
            }
            // Reuse the converted pixels or native buffer without rasterizing
            // another image. Only the frame shell's presentation time changes.
            pending.pts += hold;
            self.admitted_frames += 1;
        }
        Ok(())
    }

    fn convert_pending_pixels(&mut self, pixels: &mut PendingPixels) -> Result<()> {
        if let PendingPixels::Packed { rgba, converted } = pixels
            && !*converted
            && let Conversion::Cpu { converter, frame } = &mut self.conversion
        {
            #[cfg(feature = "bench-timing")]
            let prepare_started = std::time::Instant::now();
            #[cfg(feature = "bench-timing")]
            let original_storage = (rgba.as_ptr(), rgba.len(), rgba.capacity());
            pad_owned_rgba(rgba);
            #[cfg(feature = "bench-timing")]
            {
                if rgba.as_ptr() != original_storage.0 {
                    self.report.timings.copied_bytes += original_storage.1 as u64;
                }
                if rgba.capacity() != original_storage.2 {
                    self.report
                        .timings
                        .record("encode.rgba_storage_growth", prepare_started);
                }
                self.report
                    .timings
                    .record("encode.rgba_prepare", prepare_started);
            }
            #[cfg(feature = "bench-timing")]
            let convert_started = std::time::Instant::now();
            ensure_video_frame_writable(frame)?;
            #[cfg(feature = "bench-timing")]
            self.report
                .timings
                .record("encode.writable", convert_started);
            #[cfg(feature = "bench-timing")]
            let color_started = std::time::Instant::now();
            converter.run_owned(rgba, frame)?;
            rgba.truncate(self.width as usize * self.height as usize * 4);
            *converted = true;
            if self.format == ExportFormat::Mp4 {
                self.encoder.tag_frame(frame);
            }
            #[cfg(feature = "bench-timing")]
            self.report
                .timings
                .record("encode.convert", convert_started);
            #[cfg(feature = "bench-timing")]
            self.report
                .timings
                .record("encode.color_convert", color_started);
            #[cfg(feature = "bench-timing")]
            {
                self.report.timings.cpu_conversions += 1;
            }
        }
        Ok(())
    }

    fn encode_pending_image(&mut self, pending: &mut PendingFrame, duration: i64) -> Result<()> {
        let pts = pending.pts;
        self.convert_pending_pixels(&mut pending.pixels)?;
        #[cfg(feature = "bench-timing")]
        let send_started = std::time::Instant::now();
        #[cfg(feature = "bench-timing")]
        {
            self.report.timings.encoded_pts.push(pts);
            self.report.timings.submissions.push((pts, send_started));
        }
        match (&mut pending.pixels, &mut self.conversion) {
            (pixels, Conversion::DirectRgba) => {
                let input = match pixels {
                    PendingPixels::Packed { rgba, .. } => RgbaFrame::Packed {
                        pixels: rgba,
                        width: self.width as usize,
                        height: self.height as usize,
                    },
                    PendingPixels::Prepared(frame) => {
                        RgbaFrame::Prepared(validate_cpu_video_frame(frame)?)
                    }
                };
                let packet = self.encoder.encode_image(&input)?;
                self.queue_image_packet(packet, pts);
            }
            (PendingPixels::Prepared(frame), _) => {
                self.send_prepared_frame(frame, pts, duration)?
            }
            (PendingPixels::Packed { .. }, Conversion::Cpu { frame, .. }) => {
                set_video_frame_timing(frame, pts, duration);
                self.encoder
                    .ffmpeg_mut()
                    .expect("opened codec")
                    .send_frame(frame)
                    .map_err(|error| {
                        RecordingExportError::Encode(format!(
                            "failed to send streaming video frame: {error}"
                        ))
                    })?;
            }
            (PendingPixels::Packed { .. }, Conversion::Surface) => {
                unreachable!("surface input required")
            }
        }
        #[cfg(feature = "bench-timing")]
        if matches!(self.conversion, Conversion::Surface) {
            self.report.timings.record("encode.gpu_send", send_started);
            self.report.timings.gpu_surface_submissions += 1;
        } else {
            self.report.timings.record("encode.send", send_started);
        }
        #[cfg(feature = "bench-timing")]
        let drain_started = std::time::Instant::now();
        self.track_video_duration(pts, duration);
        self.drain_available_packets()?;
        #[cfg(feature = "bench-timing")]
        self.report
            .timings
            .record("encode.receive_mux", drain_started);
        self.report.encoded_frames = self.report.encoded_frames.saturating_add(1);
        Ok(())
    }
}

fn set_video_frame_timing(frame: &mut ffmpeg::frame::Video, pts: i64, duration: i64) {
    frame.set_pts(Some(pts));
    // SAFETY: We own the frame header. Both values are in encoder time-base ticks.
    unsafe { (*frame.as_mut_ptr()).duration = duration };
}

fn video_mux_failure_message(
    report: &StreamingEncoderReport,
    format: ExportFormat,
    size: (u32, u32),
    fps: u32,
    encoder_time_base: ffmpeg::Rational,
    stream_time_base: ffmpeg::Rational,
    native: VideoPacketTiming,
    mux: VideoPacketTiming,
    previous_dts: Option<i64>,
    flushing: bool,
    cause: ffmpeg::Error,
) -> String {
    format!(
        "recording.video_packet_mux_failed: error={cause}; code={}; \
         encoder={}; requested_encoder={}; hardware={}; hardware_fallback={}; \
         format={format:?}; width={}; height={}; fps={fps}; pixel_format={}; \
         encoder_time_base={}/{}; stream_time_base={}/{}; \
         native_pts={:?}; native_dts={:?}; native_duration={}; \
         pts={:?}; dts={:?}; duration={}; previous_dts={previous_dts:?}; \
         flushing={flushing}; encoded_frames={}; video_packets={}; coalesced_frames={}",
        i32::from(cause),
        report.video_encoder,
        report.requested_video_encoder,
        report.used_hardware_video_encoder,
        report.hardware_fallback,
        size.0,
        size.1,
        report.pixel_format,
        encoder_time_base.numerator(),
        encoder_time_base.denominator(),
        stream_time_base.numerator(),
        stream_time_base.denominator(),
        native.pts,
        native.dts,
        native.duration,
        mux.pts,
        mux.dts,
        mux.duration,
        report.encoded_frames,
        report.video_packets,
        report.coalesced_frames,
    )
}

fn pad_owned_rgba(rgba: &mut RasterBuffer) {
    // swscale permits SIMD reads past the last plane. Reserve initialized tail
    // padding without doubling a full-size image's capacity on its first use.
    let padding = ffmpeg::ffi::AV_INPUT_BUFFER_PADDING_SIZE as usize;
    rgba.try_reserve(padding)
        .expect("RGBA padding allocation failed");
    rgba.resize(rgba.len() + padding, 0);
}

// FFmpeg promises progress after receive when send returns EAGAIN. Keep the
// exact input alive across the drain and retry; a second EAGAIN is an error,
// not permission to drop or replace the scheduled image.
fn retry_send<S>(
    state: &mut S,
    mut send: impl FnMut(&mut S) -> std::result::Result<(), ffmpeg::Error>,
    drain: impl FnOnce(&mut S) -> Result<()>,
) -> Result<()> {
    match send(state) {
        Err(cause) if crate::ffmpeg_util::is_eagain(&cause) => {
            drain(state)?;
            send(state).map_err(|cause| {
                RecordingExportError::Encode(format!("video submission retry: {cause}"))
            })
        }
        result => result
            .map_err(|cause| RecordingExportError::Encode(format!("video submission: {cause}"))),
    }
}

#[cfg(test)]
mod submission_tests {
    use super::*;
    #[test]
    fn eagain_drains_then_retries_the_same_input_and_preserves_failures() {
        for drain_fails in [false, true] {
            let frame = [17u8; 8];
            let identity = frame.as_ptr();
            let mut events = Vec::new();
            let result = retry_send(
                &mut events,
                |events| {
                    assert_eq!(frame.as_ptr(), identity);
                    let first = events.is_empty();
                    events.push("send");
                    if first {
                        Err(ffmpeg::Error::Other {
                            errno: ffmpeg::error::EAGAIN,
                        })
                    } else {
                        Ok(())
                    }
                },
                |events| {
                    events.push("drain");
                    if drain_fails {
                        Err(RecordingExportError::Encode("drain failed".into()))
                    } else {
                        Ok(())
                    }
                },
            );
            assert_eq!(result.is_err(), drain_fails);
            assert_eq!(
                events,
                if drain_fails {
                    vec!["send", "drain"]
                } else {
                    vec!["send", "drain", "send"]
                }
            );
        }
    }
}

fn create_audio_states(
    output: &mut ffmpeg::format::context::Output,
    output_path: &Path,
    format: ExportFormat,
    global_header: bool,
    configs: &[StreamingAudioConfig],
    encode_threads: u8,
    input_channels: Option<u16>,
) -> Result<Vec<StreamingAudioState>> {
    configs
        .iter()
        .map(|config| {
            create_audio_state(
                output,
                output_path,
                format,
                global_header,
                config,
                encode_threads,
                input_channels,
            )
        })
        .collect()
}

fn create_audio_state(
    output: &mut ffmpeg::format::context::Output,
    output_path: &Path,
    format: ExportFormat,
    global_header: bool,
    config: &StreamingAudioConfig,
    encode_threads: u8,
    input_channels: Option<u16>,
) -> Result<StreamingAudioState> {
    let input_rate = config.sample_rate_hz;
    let input_channels = input_channels.unwrap_or(config.channels);
    let container_codec = output
        .format()
        .codec(output_path, ffmpeg::media::Type::Audio);
    let codec = choose_audio_codec(format)
        .or_else(|| ffmpeg::encoder::find(container_codec))
        .ok_or_else(|| {
            RecordingExportError::Encode(format!("no audio encoder is available for {format:?}"))
        })?;
    let codec_info = codec.audio().map_err(|error| {
        RecordingExportError::Encode(format!(
            "selected streaming audio codec is not usable: {error}"
        ))
    })?;
    let output_rate = choose_audio_sample_rate(codec_info, config.sample_rate_hz);
    let output_layout = choose_audio_channel_layout(codec_info, config.channels);
    let output_format = choose_audio_sample_format(codec_info);
    let mut encoder = ffmpeg::codec::context::Context::new_with_codec(codec)
        .encoder()
        .audio()
        .map_err(|error| {
            RecordingExportError::Encode(format!(
                "failed to create streaming audio encoder: {error}"
            ))
        })?;
    encoder.set_rate(output_rate as i32);
    encoder.set_channel_layout(output_layout);
    encoder.set_format(output_format);
    encoder.set_bit_rate(usize::from(effective_audio_bitrate_kbps(config.bitrate_kbps)) * 1_000);
    encoder.set_time_base((1, output_rate as i32));
    configure_codec_threads(
        &mut encoder,
        encode_threads,
        ffmpeg::codec::threading::Type::Frame,
    );
    if global_header {
        encoder.set_flags(ffmpeg::codec::Flags::GLOBAL_HEADER);
    }
    let encoder = open_audio_encoder(encoder, codec)?;
    let stream_index = {
        let mut stream = output.add_stream(codec).map_err(|error| {
            RecordingExportError::Encode(format!("failed to add streaming audio track: {error}"))
        })?;
        stream.set_time_base(ffmpeg::Rational(1, output_rate as i32));
        stream.set_rate(ffmpeg::Rational(output_rate as i32, 1));
        stream.set_parameters(&encoder);
        let mut metadata = ffmpeg::Dictionary::new();
        metadata.set("title", &config.title);
        metadata.set("handler_name", &config.title);
        stream.set_metadata(metadata);
        unsafe {
            (*stream.as_mut_ptr()).disposition = if config.default {
                ffmpeg::ffi::AV_DISPOSITION_DEFAULT
            } else {
                0
            };
        }
        stream.index()
    };
    let input_layout = ffmpeg::ChannelLayout::default(i32::from(input_channels));
    let input_format = ffmpeg::format::Sample::I16(ffmpeg::format::sample::Type::Packed);
    let resampler = if encoder.rate() == input_rate
        && encoder.channel_layout() == input_layout
        && encoder.format() == input_format
    {
        None
    } else {
        Some(
            ffmpeg::software::resampling::Context::get(
                input_format,
                input_layout,
                input_rate,
                encoder.format(),
                encoder.channel_layout(),
                encoder.rate(),
            )
            .map_err(|error| {
                RecordingExportError::Encode(format!(
                    "failed to create streaming audio resampler: {error}"
                ))
            })?,
        )
    };
    let variable_frame_size = encoder.frame_size() == 0;
    let frame_samples = if variable_frame_size {
        (input_rate as usize / 100).max(1)
    } else {
        encoder.frame_size() as usize
    };
    Ok(StreamingAudioState {
        track_id: config.track_id.clone(),
        encoder,
        stream_index,
        stream_time_base: ffmpeg::Rational(1, output_rate as i32),
        input_rate,
        input_channels: usize::from(input_channels),
        input_layout,
        resampler,
        frame_samples,
        variable_frame_size,
        pending_samples: VecDeque::with_capacity(frame_samples * usize::from(input_channels) * 2),
        next_input_frame: 0,
        next_encoder_pts: 0,
        final_duration_us: None,
    })
}

impl StreamingAudioState {
    fn push_pcm(
        &mut self,
        timestamp_ms: u64,
        samples: &[i16],
        output: &mut ffmpeg::format::context::Output,
        report: &mut StreamingEncoderReport,
    ) -> Result<()> {
        let timestamp_frame = ((u128::from(timestamp_ms) * u128::from(self.input_rate) + 500)
            / 1_000)
            .min(u128::from(u64::MAX)) as u64;
        self.push_pcm_at_frame(timestamp_frame, samples, output, report)
    }
    fn push_pcm_at_frame(
        &mut self,
        timestamp_frame: u64,
        samples: &[i16],
        output: &mut ffmpeg::format::context::Output,
        report: &mut StreamingEncoderReport,
    ) -> Result<()> {
        if !samples.len().is_multiple_of(self.input_channels) {
            return Err(RecordingExportError::InvalidConfig(format!(
                "streaming PCM contains {} samples for {} channels",
                samples.len(),
                self.input_channels
            )));
        }
        if timestamp_frame > self.next_input_frame {
            let gap = timestamp_frame - self.next_input_frame;
            self.append_silence(gap, output, report)?;
            report.inserted_silence_frames = report.inserted_silence_frames.saturating_add(gap);
        }

        let packet_frames = samples.len() / self.input_channels;
        let overlap = self.next_input_frame.saturating_sub(timestamp_frame);
        let dropped = overlap.min(packet_frames as u64) as usize;
        if dropped > 0 {
            report.dropped_audio_frames =
                report.dropped_audio_frames.saturating_add(dropped as u64);
        }
        let remaining = &samples[dropped * self.input_channels..];
        self.pending_samples.extend(remaining.iter().copied());
        self.next_input_frame = self
            .next_input_frame
            .saturating_add((remaining.len() / self.input_channels) as u64);
        self.encode_ready_frames(output, report)
    }

    fn append_silence(
        &mut self,
        mut frames: u64,
        output: &mut ffmpeg::format::context::Output,
        report: &mut StreamingEncoderReport,
    ) -> Result<()> {
        while frames > 0 {
            let take = frames.min(self.frame_samples as u64) as usize;
            self.pending_samples
                .extend(std::iter::repeat_n(0, take * self.input_channels));
            self.next_input_frame = self.next_input_frame.saturating_add(take as u64);
            frames -= take as u64;
            self.encode_ready_frames(output, report)?;
        }
        Ok(())
    }

    fn encode_ready_frames(
        &mut self,
        output: &mut ffmpeg::format::context::Output,
        report: &mut StreamingEncoderReport,
    ) -> Result<()> {
        let samples_per_frame = self.frame_samples * self.input_channels;
        while self.pending_samples.len() >= samples_per_frame {
            let samples: Vec<i16> = self.pending_samples.drain(..samples_per_frame).collect();
            self.encode_chunk(&samples, self.frame_samples, output)?;
            report.encoded_audio_frames = report
                .encoded_audio_frames
                .saturating_add(self.frame_samples as u64);
        }
        Ok(())
    }

    fn encode_chunk(
        &mut self,
        samples: &[i16],
        frames: usize,
        output: &mut ffmpeg::format::context::Output,
    ) -> Result<()> {
        let input_format = ffmpeg::format::Sample::I16(ffmpeg::format::sample::Type::Packed);
        let mut source = ffmpeg::frame::Audio::new(input_format, frames, self.input_layout);
        source.set_rate(self.input_rate);
        source.set_samples(frames);
        let required_bytes = std::mem::size_of_val(samples);
        let destination = source.data_mut(0);
        if destination.len() < required_bytes {
            return Err(RecordingExportError::Encode(
                "allocated streaming audio frame is too small".to_string(),
            ));
        }
        for (destination, sample) in destination[..required_bytes]
            .chunks_exact_mut(2)
            .zip(samples.iter())
        {
            destination.copy_from_slice(&sample.to_ne_bytes());
        }

        if let Some(resampler) = self.resampler.as_mut() {
            let mut converted = ffmpeg::frame::Audio::empty();
            resampler.run(&source, &mut converted).map_err(|error| {
                RecordingExportError::Encode(format!("failed to resample streaming audio: {error}"))
            })?;
            if converted.samples() > 0 {
                send_audio_frame(
                    &mut self.encoder,
                    &mut converted,
                    &mut self.next_encoder_pts,
                    output,
                    self.stream_index,
                    self.stream_time_base,
                    self.final_duration_us,
                )?;
            }
        } else {
            send_audio_frame(
                &mut self.encoder,
                &mut source,
                &mut self.next_encoder_pts,
                output,
                self.stream_index,
                self.stream_time_base,
                self.final_duration_us,
            )?;
        }
        Ok(())
    }

    fn finish(
        &mut self,
        output: &mut ffmpeg::format::context::Output,
        report: &mut StreamingEncoderReport,
        duration_us: Option<u64>,
    ) -> Result<()> {
        self.final_duration_us = duration_us;
        if !self.pending_samples.is_empty() {
            let pending_frames = self.pending_samples.len() / self.input_channels;
            let encoded_frames = if self.variable_frame_size {
                pending_frames
            } else {
                self.frame_samples
            };
            self.pending_samples
                .resize(encoded_frames * self.input_channels, 0);
            let samples: Vec<i16> = self.pending_samples.drain(..).collect();
            self.encode_chunk(&samples, encoded_frames, output)?;
            report.encoded_audio_frames = report
                .encoded_audio_frames
                .saturating_add(pending_frames as u64);
        }
        if let Some(resampler) = self.resampler.as_mut() {
            loop {
                let mut converted = ffmpeg::frame::Audio::new(
                    self.encoder.format(),
                    self.frame_samples,
                    self.encoder.channel_layout(),
                );
                converted.set_rate(self.encoder.rate());
                let delay = resampler.flush(&mut converted).map_err(|error| {
                    RecordingExportError::Encode(format!(
                        "failed to flush streaming audio resampler: {error}"
                    ))
                })?;
                if converted.samples() > 0 {
                    let samples = converted.samples() as u64;
                    send_audio_frame(
                        &mut self.encoder,
                        &mut converted,
                        &mut self.next_encoder_pts,
                        output,
                        self.stream_index,
                        self.stream_time_base,
                        self.final_duration_us,
                    )?;
                    report.encoded_audio_frames =
                        report.encoded_audio_frames.saturating_add(samples);
                }
                if delay.is_none() {
                    break;
                }
            }
        }
        self.encoder.send_eof().map_err(|error| {
            RecordingExportError::Encode(format!(
                "failed to flush streaming audio encoder: {error}"
            ))
        })?;
        drain_streaming_audio_packets(
            &mut self.encoder,
            true,
            output,
            self.stream_index,
            self.stream_time_base,
            self.final_duration_us,
        )
    }
}

fn send_audio_frame(
    encoder: &mut ffmpeg::encoder::audio::Encoder,
    frame: &mut ffmpeg::frame::Audio,
    next_pts: &mut i64,
    output: &mut ffmpeg::format::context::Output,
    stream_index: usize,
    stream_time_base: ffmpeg::Rational,
    duration_us: Option<u64>,
) -> Result<()> {
    let samples = frame.samples() as i64;
    frame.set_pts(Some(*next_pts));
    *next_pts = next_pts.saturating_add(samples);
    encoder.send_frame(frame).map_err(|error| {
        RecordingExportError::Encode(format!("failed to send streaming audio frame: {error}"))
    })?;
    drain_streaming_audio_packets(
        encoder,
        false,
        output,
        stream_index,
        stream_time_base,
        duration_us,
    )
}

fn drain_streaming_audio_packets(
    encoder: &mut ffmpeg::encoder::audio::Encoder,
    draining: bool,
    output: &mut ffmpeg::format::context::Output,
    stream_index: usize,
    stream_time_base: ffmpeg::Rational,
    duration_us: Option<u64>,
) -> Result<()> {
    let encoder_time_base = encoder.time_base();
    drain_audio_packets_with_callback(encoder, draining, |mut packet| {
        packet.set_stream(stream_index);
        packet.rescale_ts(encoder_time_base, stream_time_base);
        if let Some(duration_us) = duration_us {
            use ffmpeg::Rescale;
            let end =
                (duration_us.min(i64::MAX as u64) as i64).rescale((1, 1_000_000), stream_time_base);
            if let Some(pts) = packet.pts() {
                if pts >= end {
                    return Ok(());
                }
                packet.set_duration(packet.duration().min(end.saturating_sub(pts).max(1)));
            }
        }
        packet.write_interleaved(output).map_err(|error| {
            RecordingExportError::Encode(format!("failed to write streaming audio packet: {error}"))
        })
    })
}

impl Drop for StreamingEncoder {
    fn drop(&mut self) {
        if !self.finished {
            self.output.take();
            self.audio_output.take();
        }
    }
}

/// Remove abandoned clip directories and empty capture stages.
/// Capture stages containing media may be the only recovery copy.
pub fn cleanup_stale_staging_files(directory: &Path) -> std::io::Result<usize> {
    let now = SystemTime::now();
    let mut removed = 0usize;
    for entry in fs::read_dir(directory)? {
        let entry = entry?;
        let file_name = entry.file_name();
        let Some(file_name) = file_name.to_str() else {
            continue;
        };
        if !is_direct_staging_name(file_name) {
            removed = removed.saturating_add(usize::from(staged_output::remove_abandoned_clip(
                &entry, file_name,
            )));
            continue;
        }
        let metadata = entry.metadata()?;
        if !metadata.is_file() || metadata.len() != 0 {
            continue;
        }
        let modified = metadata.modified().unwrap_or(SystemTime::UNIX_EPOCH);
        if now.duration_since(modified).unwrap_or_default() < STALE_STAGING_AGE {
            continue;
        }
        if fs::remove_file(entry.path()).is_ok() {
            removed = removed.saturating_add(1);
        }
    }
    Ok(removed)
}

fn create_staging_path(final_path: &Path) -> std::io::Result<PathBuf> {
    let directory = final_path
        .parent()
        .filter(|path| !path.as_os_str().is_empty())
        .unwrap_or_else(|| Path::new("."));
    let extension = final_path
        .extension()
        .and_then(|value| value.to_str())
        .unwrap_or("mp4");
    for _ in 0..16 {
        let name = format!(
            "{DIRECT_STAGING_PREFIX}{}.{}",
            Uuid::new_v4().simple(),
            extension
        );
        let path = directory.join(name);
        match OpenOptions::new().write(true).create_new(true).open(&path) {
            Ok(_) => return Ok(path),
            Err(error) if error.kind() == std::io::ErrorKind::AlreadyExists => continue,
            Err(error) => return Err(error),
        }
    }
    Err(std::io::Error::new(
        std::io::ErrorKind::AlreadyExists,
        "could not allocate a unique direct-recording staging file",
    ))
}

fn publish_unless_canceled(
    staging: &Path,
    destination: &Path,
    cancellation: Option<&snow_core::cancellation::CancellationToken>,
    playback_source: bool,
) -> Result<Option<PublishedCapture>> {
    let publish = || -> std::io::Result<Option<PublishedCapture>> {
        // The encoder owns staging cleanup and recovery if publication fails.
        let mut staged = tempfile::TempPath::try_from_path(staging.to_owned())?;
        staged.disable_cleanup(true);
        if !playback_source {
            staged
                .persist(destination)
                .map_err(|failure| failure.error)?;
            return Ok(None);
        }
        // Only the closed staging file is trusted. Never adopt a file found at
        // the intermediate path, even on the first export attempt.
        let original = CaptureFile::read(staging)?;
        staged
            .persist_noclobber(destination)
            .map_err(|failure| failure.error)?;
        Ok(Some(PublishedCapture {
            path: destination.to_owned(),
            original,
        }))
    };
    Ok(match cancellation {
        Some(token) => token
            .commit(publish)
            .map_err(|_| RecordingExportError::ExportCanceled)??,
        None => publish()?,
    })
}

fn is_direct_staging_name(name: &str) -> bool {
    let Some(rest) = name.strip_prefix(DIRECT_STAGING_PREFIX) else {
        return false;
    };
    let Some((uuid, extension)) = rest.split_once('.') else {
        return false;
    };
    uuid.len() == 32
        && uuid.bytes().all(|byte| byte.is_ascii_hexdigit())
        && matches!(
            extension.to_ascii_lowercase().as_str(),
            "mp4" | "m4a" | "gif" | "apng" | "webp"
        )
}

#[cfg(test)]
mod tests {
    use super::*;

    use ffmpeg::Rescale;
    use ffmpeg::codec::packet::Mut;
    use std::sync::Arc;
    use std::sync::atomic::{AtomicUsize, Ordering};

    unsafe extern "C" fn release_tracked_gif_packet(opaque: *mut std::ffi::c_void, bytes: *mut u8) {
        unsafe {
            ffmpeg::ffi::av_free(bytes.cast());
            let releases = Arc::<AtomicUsize>::from_raw(opaque.cast());
            releases.fetch_add(1, Ordering::SeqCst);
        }
    }

    fn gif_encoder_with_tracked_packet(
        destination: PathBuf,
        releases: &Arc<AtomicUsize>,
    ) -> StreamingEncoder {
        let mut encoder =
            StreamingEncoder::create(encoder_config(destination, ExportFormat::Gif)).unwrap();
        let mut packet = ffmpeg::Packet::empty();
        unsafe {
            let allocation_size = 1 + ffmpeg::ffi::AV_INPUT_BUFFER_PADDING_SIZE as usize;
            let bytes = ffmpeg::ffi::av_mallocz(allocation_size).cast::<u8>();
            assert!(!bytes.is_null());
            let opaque = Arc::into_raw(releases.clone()).cast_mut().cast();
            let buffer = ffmpeg::ffi::av_buffer_create(
                bytes,
                allocation_size,
                Some(release_tracked_gif_packet),
                opaque,
                0,
            );
            if buffer.is_null() {
                release_tracked_gif_packet(opaque, bytes);
            }
            assert!(!buffer.is_null());
            let raw = packet.as_mut_ptr();
            (*raw).buf = buffer;
            (*raw).data = bytes;
            (*raw).size = 1;
        }
        packet.set_stream(0);
        packet.set_pts(Some(0));
        packet.set_dts(Some(0));
        packet.set_duration(1);
        // The GIF muxer retains its first packet until another packet or trailer
        // determines its delay. A malformed first packet also exercises aborts
        // without requiring a hardware encoder or allocator instrumentation.
        packet
            .write_interleaved(encoder.output.as_mut().unwrap())
            .unwrap();
        drop(packet);
        assert_eq!(releases.load(Ordering::SeqCst), 0);
        encoder
    }

    #[test]
    fn output_dimensions_preserve_aspect_ratio_and_do_not_upscale() {
        assert_eq!(
            output_dimensions(3840, 2160, Some(1920), Some(1080), true),
            (1920, 1080)
        );
        assert_eq!(
            output_dimensions(1920, 1080, Some(3840), Some(2160), true),
            (1920, 1080)
        );
        assert_eq!(
            output_dimensions(1080, 1920, Some(1080), Some(1920), true),
            (1080, 1920)
        );
        assert_eq!(
            output_dimensions(3000, 2000, Some(1920), Some(1080), true),
            (1620, 1080)
        );
        assert_eq!(output_dimensions(1001, 777, None, None, true), (1000, 776));
    }

    #[test]
    fn gif_rejects_dimensions_outside_the_header_range_before_publication() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("invalid.gif");
        for (width, height) in [(65536, 1), (1, 65536)] {
            let mut config = encoder_config(path.clone(), ExportFormat::Gif);
            (config.width, config.height) = (width, height);
            assert!(matches!(
                StreamingEncoder::create(config),
                Err(RecordingExportError::InvalidConfig(_))
            ));
            assert!(!path.exists());
        }
    }

    #[test]
    fn gif_streaming_encodes_without_opening_an_ffmpeg_codec() {
        for looping in [false, true] {
            let directory = tempfile::tempdir().unwrap();
            let path = directory.path().join("direct.gif");
            let mut config = encoder_config(path.clone(), ExportFormat::Gif);
            config.loop_animated_images = looping;
            let mut encoder = StreamingEncoder::create(config).unwrap();
            assert!(matches!(encoder.encoder, StreamingVideoEncoder::Gif(_)));
            assert_eq!(encoder.input_pixel_format(), ffmpeg::format::Pixel::RGBA);
            assert_eq!(encoder.report.effective_encode_threads, 0);
            let parameters = encoder
                .output
                .as_ref()
                .unwrap()
                .stream(0)
                .unwrap()
                .parameters();
            assert_eq!(parameters.id(), ffmpeg::codec::Id::GIF);
            assert_eq!(parameters.medium(), ffmpeg::media::Type::Video);
            // Stream parameters keep the muxer's file open, blocking publication on Windows.
            drop(parameters);
            write_test_frames(&mut encoder);
            let report = encoder.finish_at_pts(5).unwrap();
            assert_eq!(report.encoded_frames, 3);
            assert_eq!(report.video_packets, 3);
            assert_eq!(report.video_encoder, "gif");
            let mut decoder = gif::DecodeOptions::new()
                .read_info(std::fs::File::open(&path).unwrap())
                .unwrap();
            assert_eq!((decoder.width(), decoder.height()), (16, 16));
            assert_eq!(
                decoder.repeat(),
                if looping {
                    gif::Repeat::Infinite
                } else {
                    gif::Repeat::Finite(0)
                }
            );
            let mut delays = Vec::new();
            while let Some(frame) = decoder.read_next_frame().unwrap() {
                delays.push(frame.delay);
            }
            // The configured 10 Hz timeline retains its held final frame.
            assert_eq!(delays, [10, 10, 30]);
        }
    }

    #[test]
    fn aborted_gif_encoder_releases_the_muxer_packet_without_publication() {
        for cancel in [false, true] {
            let directory = tempfile::tempdir().unwrap();
            let destination = directory.path().join("recording.gif");
            let releases = Arc::new(AtomicUsize::new(0));
            let encoder = gif_encoder_with_tracked_packet(destination.clone(), &releases);
            if cancel {
                let cancellation = snow_core::cancellation::CancellationToken::default();
                cancellation.cancel();
                assert!(matches!(
                    encoder.finish_at_pts_cancelable(1, &cancellation),
                    Err(RecordingExportError::ExportCanceled)
                ));
            } else {
                drop(encoder);
            }
            assert_eq!(releases.load(Ordering::SeqCst), 1);
            assert_eq!(Arc::strong_count(&releases), 1);
            assert!(!destination.exists());
            assert_eq!(fs::read_dir(directory.path()).unwrap().count(), 0);
        }
    }

    #[test]
    fn failed_gif_muxing_releases_the_retained_packet() {
        let directory = tempfile::tempdir().unwrap();
        let destination = directory.path().join("recording.gif");
        let releases = Arc::new(AtomicUsize::new(0));
        let mut encoder = gif_encoder_with_tracked_packet(destination.clone(), &releases);
        let mut packet = ffmpeg::Packet::new(1);
        packet.set_stream(0);
        packet.set_pts(Some(1));
        packet.set_dts(Some(1));
        assert!(
            packet
                .write_interleaved(encoder.output.as_mut().unwrap())
                .is_err()
        );
        assert_eq!(releases.load(Ordering::SeqCst), 0);
        drop(encoder);
        assert_eq!(releases.load(Ordering::SeqCst), 1);
        assert!(!destination.exists());
        assert_eq!(fs::read_dir(directory.path()).unwrap().count(), 0);
    }

    #[test]
    fn playback_source_publication_protects_late_files_and_recovers_media() {
        for segmented in [false, true] {
            for conflict in [false, true] {
                let directory = tempfile::tempdir().unwrap();
                let path = directory.path().join("recording-source.mp4");
                let config = StreamingEncoderConfig::mp4(path.clone(), 32, 32, 10);
                let builder = StreamingEncoder::builder(config.clone())
                    .playback_source()
                    .software_only();
                let mut encoder = if segmented {
                    builder.recoverable()
                } else {
                    builder
                }
                .create()
                .unwrap();
                for pts in 0..5 {
                    encoder
                        .push_rgba_frame_at_pts(pts, &[150; 32 * 32 * 4])
                        .unwrap();
                }
                assert!(!path.exists());
                if conflict {
                    fs::write(&path, b"another recording").unwrap();
                }
                let result = encoder.finish_at_duration_ms(500);
                if conflict {
                    assert_eq!(fs::read(&path).unwrap(), b"another recording");
                    let message = result.unwrap_err().to_string();
                    let (_, retained) = message
                        .split_once("recoverable media is retained in ")
                        .unwrap_or_else(|| panic!("{message}"));
                    let media = Path::new(retained).join(if segmented {
                        "assembled.mp4"
                    } else {
                        "recording-source.mp4"
                    });
                    assert_eq!(
                        crate::clip::ClipSource::open(&media, config)
                            .unwrap()
                            .duration_us,
                        500_000
                    );
                } else {
                    let capture = result.unwrap().playback_source.unwrap();
                    assert_eq!(capture.path, path);
                    capture.original.open_verified(&path).unwrap();
                }
            }
        }
    }

    #[test]
    fn successful_publication_atomically_replaces_an_existing_destination() {
        let directory = tempfile::tempdir().unwrap();
        let staging = directory.path().join("staged.mp4");
        let destination = directory.path().join("recording.mp4");
        fs::write(&staging, b"new recording").unwrap();
        fs::write(&destination, b"existing recording").unwrap();
        publish_unless_canceled(&staging, &destination, None, false).unwrap();
        assert_eq!(fs::read(&destination).unwrap(), b"new recording");
        assert!(!staging.exists());
    }

    #[test]
    fn concurrent_publication_keeps_a_complete_candidate() {
        let directory = tempfile::tempdir().unwrap();
        let destination = directory.path().join("recording.mp4");
        let barrier = std::sync::Barrier::new(8);
        std::thread::scope(|scope| {
            let attempts: Vec<_> = (0_u8..8)
                .map(|index| {
                    let staging = directory.path().join(format!("staged-{index}.mp4"));
                    fs::write(&staging, [index]).unwrap();
                    let destination = &destination;
                    let barrier = &barrier;
                    scope.spawn(move || {
                        barrier.wait();
                        (
                            index,
                            publish_unless_canceled(&staging, destination, None, false).is_ok(),
                        )
                    })
                })
                .collect();
            let winners: Vec<_> = attempts
                .into_iter()
                .map(|attempt| attempt.join().unwrap())
                .filter_map(|(index, published)| published.then_some(index))
                .collect();
            // Windows can reject overlapping replacements with a sharing
            // violation. Every successful replacement must still be complete.
            assert!(!winners.is_empty());
            let published = fs::read(&destination).unwrap();
            assert_eq!(published.len(), 1);
            assert!(winners.contains(&published[0]));
        });
    }
    use std::io::Write;

    use snow_recording_model::VideoEncodingSpeed;

    #[test]
    fn cancellation_during_finalization_prevents_publication() {
        let directory = tempfile::tempdir().unwrap();
        let staging = directory.path().join("staging.mp4");
        let destination = directory.path().join("output.mp4");
        fs::write(&staging, b"finalized-video").unwrap();
        let cancellation = snow_core::cancellation::CancellationToken::default();
        cancellation.cancel();
        assert!(matches!(
            publish_unless_canceled(&staging, &destination, Some(&cancellation), false),
            Err(RecordingExportError::ExportCanceled)
        ));
        assert!(!destination.exists());
        assert!(staging.exists());
        publish_unless_canceled(&staging, &destination, None, false).unwrap();
        assert_eq!(fs::read(&destination).unwrap(), b"finalized-video");
    }

    #[test]
    fn canceled_encoder_drops_its_staging_file() {
        let directory = tempfile::tempdir().unwrap();
        let destination = directory.path().join("output.mp4");
        let mut encoder =
            StreamingEncoder::builder(encoder_config(destination.clone(), ExportFormat::Mp4))
                .software_only()
                .create()
                .unwrap();
        encoder
            .push_rgba_frame_at_pts(0, &[255; 16 * 16 * 4])
            .unwrap();
        let cancellation = snow_core::cancellation::CancellationToken::default();
        cancellation.cancel();
        assert!(matches!(
            encoder.finish_at_pts_cancelable(1, &cancellation),
            Err(RecordingExportError::ExportCanceled)
        ));
        assert!(!destination.exists());
        assert_eq!(fs::read_dir(directory.path()).unwrap().count(), 0);
    }

    fn encoder_config(output_path: PathBuf, format: ExportFormat) -> StreamingEncoderConfig {
        StreamingEncoderConfig {
            loop_animated_images: true,
            output_path,
            format,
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

    #[cfg(target_os = "macos")]
    #[test]
    fn native_builder_rejects_unsupported_transport_before_opening_a_file() {
        use snow_media::PixelFormat;
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("invalid.mp4");
        let mut config = encoder_config(path.clone(), ExportFormat::Mp4);
        config.execution_mode = ExportExecutionMode::HardwareOnly;
        let builder = StreamingEncoder::builder(config);
        for format in [PixelFormat::Nv12, PixelFormat::P010, PixelFormat::Bgra8] {
            let native = builder.clone().native_input(format);
            assert!(
                matches!(native.clone().offline_output().create(), Err(RecordingExportError::InvalidConfig(message)) if message.contains("offline"))
            );
            assert!(matches!(
                native.recoverable().create(),
                Err(RecordingExportError::InvalidConfig(_))
            ));
        }
        for format in [PixelFormat::Bgra8, PixelFormat::P010, PixelFormat::Rgba8] {
            assert!(matches!(
                builder.clone().native_input(format).create(),
                Err(RecordingExportError::InvalidConfig(_))
            ));
        }
        assert_eq!(dir.path().read_dir().unwrap().count(), 0);
    }

    #[cfg(target_os = "macos")]
    #[test]
    fn srgb_software_fallback_only_accepts_compatible_pixel_hints() {
        use ffmpeg::format::Pixel::{NV12, YUV420P, YUV422P, YUV444P};
        let directory = tempfile::tempdir().unwrap();
        for (hint, expected) in [(YUV422P, YUV420P), (YUV444P, YUV420P), (NV12, NV12)] {
            let path = directory.path().join(format!("{hint:?}.mp4"));
            let mut encoder = StreamingEncoder::builder(encoder_config(path, ExportFormat::Mp4))
                .native_input(snow_media::PixelFormat::Nv12)
                .cpu_input_format_hint(hint)
                .software_only()
                .create()
                .unwrap();
            assert_eq!(encoder.input_pixel_format(), expected);
            encoder
                .push_rgba_frame_at_pts(0, &[128; 16 * 16 * 4])
                .unwrap();
            assert_eq!(encoder.finish_at_pts(1).unwrap().encoded_frames, 1);
        }
        let mut config = encoder_config(directory.path().join("retry.mp4"), ExportFormat::Mp4);
        config.execution_mode = ExportExecutionMode::HardwarePreferred;
        let mut builder = StreamingEncoder::builder(config)
            .srgb_input()
            .cpu_input_format_hint(YUV444P);
        builder.force_hardware_failure = true;
        let mut encoder = builder.create().unwrap();
        assert_eq!(encoder.input_pixel_format(), YUV420P);
        encoder
            .push_rgba_frame_at_pts(0, &[128; 16 * 16 * 4])
            .unwrap();
        assert_eq!(encoder.finish_at_pts(1).unwrap().encoded_frames, 1);

        let config = encoder_config(directory.path().join("regular.mp4"), ExportFormat::Mp4);
        let encoder = StreamingEncoder::builder(config)
            .cpu_input_format_hint(YUV444P)
            .create()
            .unwrap();
        assert_eq!(encoder.input_pixel_format(), YUV444P);
    }

    #[cfg(target_os = "macos")]
    #[test]
    fn live_srgb_fallback_uses_one_conversion_thread_at_1080p24() {
        let directory = tempfile::tempdir().unwrap();
        let mut config = encoder_config(directory.path().join("fallback.mp4"), ExportFormat::Mp4);
        (config.width, config.height, config.fps) = (1920, 1080, 24);
        config.execution_mode = ExportExecutionMode::HardwarePreferred;
        let mut builder = StreamingEncoder::builder(config).srgb_input();
        builder.force_hardware_failure = true;
        let encoder = builder.create().unwrap();
        assert!(encoder.report.hardware_fallback);
        assert_eq!(encoder.report.effective_conversion_threads, Some(1));
    }

    #[cfg(target_os = "macos")]
    #[test]
    fn software_policy_after_native_negotiation_accepts_cpu_frames() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("software.mp4");
        let mut encoder =
            StreamingEncoder::builder(encoder_config(path.clone(), ExportFormat::Mp4))
                .native_input(snow_media::PixelFormat::Nv12)
                .software_only()
                .create()
                .unwrap();
        for workers in [2, 0] {
            encoder.configure_conversion_threads(workers).unwrap();
            assert_eq!(encoder.report.conversion_backend, "owned_sws_scale_frame");
            assert_eq!(
                encoder.report.effective_conversion_threads,
                Some(workers.max(1) as usize)
            );
        }
        encoder
            .push_rgba_frame_at_pts(0, &[128; 16 * 16 * 4])
            .unwrap();
        let report = encoder.finish_at_pts(1).unwrap();
        assert!(!report.used_hardware_video_encoder);
        assert_eq!(report.encoded_frames, 1);
        let input = ffmpeg::format::input(&path).unwrap();
        let stream = input.streams().best(ffmpeg::media::Type::Video).unwrap();
        assert_eq!(
            unsafe { (*stream.parameters().as_ptr()).color_trc },
            ffmpeg::ffi::AVColorTransferCharacteristic::AVCOL_TRC_IEC61966_2_1
        );
    }
    #[test]
    fn mp4_conversion_keeps_left_siting_when_returning_to_default_workers() {
        let directory = tempfile::tempdir().unwrap();
        let mut encoder = StreamingEncoder::create(encoder_config(
            directory.path().join("workers.mp4"),
            ExportFormat::Mp4,
        ))
        .unwrap();
        for count in [0, 1, 2, 4, 0] {
            encoder.set_conversion_threads(count).unwrap();
            assert_eq!(encoder.report.conversion_backend, "owned_sws_scale_frame");
            assert_eq!(
                encoder.report.effective_conversion_threads,
                Some(usize::from(count.max(1)))
            );
            assert_eq!(encoder.report.conversion_threads, count);
            let mut rgba = ffmpeg::frame::Video::new(ffmpeg::format::Pixel::RGBA, 16, 16);
            let stride = rgba.stride(0);
            for row in rgba.data_mut(0).chunks_exact_mut(stride) {
                row.fill(0);
                row[3 * 4 + 2] = 255;
            }
            let frame = encoder.prepare_rgba_video_frame(&rgba).unwrap();
            assert_eq!(frame.chroma_location(), ffmpeg::chroma::Location::Left);
            assert_eq!(
                frame.color_transfer_characteristic(),
                ffmpeg::color::TransferCharacteristic::BT709
            );
            // An odd blue stem contributes equally to the two neighboring Cb samples.
            assert_eq!(&frame.data(1)[..4], &[128, 156, 156, 128]);
        }
    }

    #[test]
    fn owned_threaded_conversion_preserves_bt709_and_reused_frame_output() {
        let directory = tempfile::tempdir().unwrap();
        let mut outputs = Vec::new();
        for threads in [0, 1, 2, 4] {
            let path = directory.path().join(format!("workers-{threads}.mp4"));
            let mut config = encoder_config(path.clone(), ExportFormat::Mp4);
            config.width = 128;
            config.height = 96;
            config.encode_threads = 1;
            let mut encoder = StreamingEncoder::builder(config)
                .offline_output()
                .create()
                .unwrap();
            encoder.configure_conversion_threads(threads).unwrap();
            encoder.set_frame_reuse(VideoFrameReuse::ReuseConversion);
            let mut raster = RasterBuffer::new();
            for pts in 0..8 {
                raster.resize(128 * 96 * 4, 0);
                for (index, pixel) in raster.chunks_exact_mut(4).enumerate() {
                    pixel.copy_from_slice(&[(index % 251) as u8, (index / 128) as u8, 210, 255]);
                }
                // Exercise repeated content, changing content, and encoder-held
                // destination frames while the input storage is recycled.
                raster[0] = if pts < 4 { 0 } else { 255 };
                raster = encoder.push_raster_rgba_frame_at_pts(pts, raster).unwrap();
            }
            let report = encoder.finish_at_pts(8).unwrap();
            assert_eq!(report.encoded_frames, 8);
            assert_eq!(decoded_video_frame_count(&path), (8, 128, 96));
            outputs.push(std::fs::read(path).unwrap());
        }
        for candidate in &outputs[1..] {
            assert!(
                candidate == &outputs[0],
                "threaded conversion changed encoded BT.709 output"
            );
        }
    }

    #[test]
    fn preparing_another_frame_does_not_overwrite_a_pending_converted_repeat() {
        let directory = tempfile::tempdir().unwrap();
        let mut outputs = Vec::new();
        for reuse in [false, true] {
            let path = directory.path().join(format!("repeat-{reuse}.mp4"));
            let mut encoder =
                StreamingEncoder::create(encoder_config(path.clone(), ExportFormat::Mp4)).unwrap();
            let pixels = [20, 90, 170, 255].repeat(16 * 16);
            encoder.push_rgba_frame_at_pts(0, &pixels).unwrap();
            if reuse {
                encoder.repeat_video_frame_at_pts(1, true).unwrap();
            } else {
                encoder.push_rgba_frame_at_pts(1, &pixels).unwrap();
            }
            let mut other = ffmpeg::frame::Video::new(ffmpeg::format::Pixel::RGBA, 16, 16);
            copy_rgba_into_frame(&mut other, &[220, 30, 40, 255].repeat(16 * 16)).unwrap();
            let prepared = encoder.prepare_rgba_video_frame(&other).unwrap();
            encoder
                .push_prepared_video_frame_at_pts(2, prepared)
                .unwrap();
            assert_eq!(encoder.finish_at_pts(3).unwrap().encoded_frames, 3);
            outputs.push(fs::read(path).unwrap());
        }
        assert_eq!(outputs[0], outputs[1]);
    }

    #[test]
    fn threaded_prepared_conversion_preserves_pictures_and_repeat_timestamps() {
        let directory = tempfile::tempdir().unwrap();
        let mut outputs = Vec::new();
        for workers in [0, 2] {
            let path = directory.path().join(format!("prepared-{workers}.mp4"));
            let mut config = encoder_config(path.clone(), ExportFormat::Mp4);
            (config.width, config.height) = (128, 96);
            config.encode_threads = 1;
            let mut encoder = StreamingEncoder::builder(config)
                .offline_output()
                .create()
                .unwrap();
            encoder.configure_conversion_threads(workers).unwrap();
            let mut source = ffmpeg::frame::Video::new(ffmpeg::format::Pixel::RGBA, 128, 96);
            let stride = source.stride(0);
            for pts in 0..8 {
                if pts % 2 != 0 {
                    encoder.repeat_video_frame_at_pts(pts, true).unwrap();
                    continue;
                }
                for (y, row) in source
                    .data_mut(0)
                    .chunks_exact_mut(stride)
                    .take(96)
                    .enumerate()
                {
                    for (x, pixel) in row[..128 * 4].chunks_exact_mut(4).enumerate() {
                        pixel.copy_from_slice(&[
                            (x * 2) as u8,
                            (y * 2) as u8,
                            (pts * 30) as u8,
                            255,
                        ]);
                    }
                }
                let converted = encoder.prepare_rgba_video_frame(&source).unwrap();
                encoder
                    .push_prepared_video_frame_at_pts(pts, converted)
                    .unwrap();
            }
            let report = encoder.finish_at_pts(8).unwrap();
            assert_eq!(report.encoded_frames, 8);
            assert_eq!(decoded_video_frame_count(&path), (8, 128, 96));
            outputs.push(std::fs::read(path).unwrap());
        }
        assert_eq!(outputs[0], outputs[1]);
    }

    #[test]
    #[ignore = "Release performance benchmark; requires SNOW_CONVERSION_BENCH_OUTPUT"]
    fn benchmark_owned_rgba_conversion() {
        use std::hint::black_box;
        use std::io::Write;
        use std::time::Instant;
        if cfg!(debug_assertions) {
            panic!("use windows-msvc-performance Release");
        }
        ensure_ffmpeg_initialized().unwrap();
        let mut csv =
            fs::File::create(std::env::var("SNOW_CONVERSION_BENCH_OUTPUT").unwrap()).unwrap();
        writeln!(csv, "pair,variant,iterations,nanoseconds_per_frame").unwrap();
        let (width, height) = (1920, 1080);
        let pixels: Vec<u8> = (0..width * height * 4)
            .map(|index| (index % 251) as u8)
            .collect();
        let visible = pixels.len();
        let mut pixels: RasterBuffer = pixels.into();
        pad_owned_rgba(&mut pixels);
        let mut rgba_frame = ffmpeg::frame::Video::new(ffmpeg::format::Pixel::RGBA, width, height);
        let mut output = ffmpeg::frame::Video::new(ffmpeg::format::Pixel::YUV420P, width, height);
        let mut scaler = ffmpeg::software::scaling::Context::get(
            ffmpeg::format::Pixel::RGBA,
            width,
            height,
            ffmpeg::format::Pixel::YUV420P,
            width,
            height,
            ffmpeg::software::scaling::flag::Flags::BICUBIC,
        )
        .unwrap();
        let mut run = |owned| {
            if owned {
                convert_owned_rgba(&mut scaler, black_box(&pixels), black_box(&mut output))
                    .unwrap();
            } else {
                copy_rgba_into_frame(&mut rgba_frame, black_box(&pixels[..visible])).unwrap();
                scaler.run(&rgba_frame, black_box(&mut output)).unwrap();
            }
            black_box(&output);
        };
        let warmup = Instant::now();
        while warmup.elapsed() < Duration::from_secs(5) {
            run(false);
            run(true);
        }
        for pair in 1..=5 {
            for owned in if pair % 2 == 1 {
                [false, true]
            } else {
                [true, false]
            } {
                let started = Instant::now();
                let mut iterations = 0;
                while started.elapsed() < Duration::from_secs(2) {
                    run(owned);
                    iterations += 1;
                }
                writeln!(
                    csv,
                    "{pair},{},{iterations},{}",
                    if owned { "owned" } else { "avframe-copy" },
                    started.elapsed().as_nanos() / iterations
                )
                .unwrap();
            }
        }
    }

    #[test]
    fn owned_rgba_conversion_matches_avframe_copy_for_all_streaming_pixel_layouts() {
        ensure_ffmpeg_initialized().unwrap();
        for (width, height) in [(1, 1), (17, 19), (63, 127), (128, 64), (1920, 1080)] {
            let pixels: Vec<u8> = (0..width * height * 4)
                .map(|index| (index % 251) as u8)
                .collect();
            let mut source = ffmpeg::frame::Video::new(ffmpeg::format::Pixel::RGBA, width, height);
            copy_rgba_into_frame(&mut source, &pixels).unwrap();
            let mut padded: RasterBuffer = pixels.clone().into();
            pad_owned_rgba(&mut padded);
            for format in [
                ffmpeg::format::Pixel::YUV420P,
                ffmpeg::format::Pixel::NV12,
                ffmpeg::format::Pixel::YUV422P,
                ffmpeg::format::Pixel::YUVA420P,
                ffmpeg::format::Pixel::RGB8,
                ffmpeg::format::Pixel::RGB24,
                ffmpeg::format::Pixel::RGBA,
                ffmpeg::format::Pixel::BGRA,
            ] {
                let make_scaler = || {
                    ffmpeg::software::scaling::Context::get(
                        ffmpeg::format::Pixel::RGBA,
                        width,
                        height,
                        format,
                        width,
                        height,
                        ffmpeg::software::scaling::flag::Flags::BICUBIC,
                    )
                    .unwrap()
                };
                let mut baseline = ffmpeg::frame::Video::new(format, width, height);
                let mut candidate = ffmpeg::frame::Video::new(format, width, height);
                make_scaler().run(&source, &mut baseline).unwrap();
                convert_owned_rgba(&mut make_scaler(), &padded, &mut candidate).unwrap();
                let packed = |frame: &ffmpeg::frame::Video| {
                    // SAFETY: both frames are allocated for this exact format and
                    // geometry. FFmpeg computes and fills the packed image size;
                    // row padding is excluded from the pixel comparison.
                    unsafe {
                        let size = ffmpeg::ffi::av_image_get_buffer_size(
                            format.into(),
                            width as i32,
                            height as i32,
                            1,
                        );
                        assert!(size > 0);
                        let mut bytes = vec![0; size as usize];
                        let copied = ffmpeg::ffi::av_image_copy_to_buffer(
                            bytes.as_mut_ptr(),
                            size,
                            (*frame.as_ptr()).data.as_ptr() as *const *const u8,
                            (*frame.as_ptr()).linesize.as_ptr(),
                            format.into(),
                            width as i32,
                            height as i32,
                            1,
                        );
                        assert_eq!(copied, size);
                        bytes
                    }
                };
                assert_eq!(
                    packed(&baseline),
                    packed(&candidate),
                    "{width}x{height} {format:?}"
                );
                for threads in [1, 2, 4] {
                    let mut converter =
                        crate::frame_converter::FrameConverter::new(width, height, format, threads)
                            .unwrap();
                    let input = padded.clone();
                    let address = input.as_ptr();
                    let recycled = converter.convert(input, &mut candidate).unwrap();
                    assert_eq!(recycled.as_ptr(), address);
                    assert_eq!(recycled.as_slice(), padded.as_slice());
                    assert_eq!(
                        packed(&baseline),
                        packed(&candidate),
                        "frame API {width}x{height} {format:?} threads={threads}"
                    );
                }
                assert!(convert_owned_rgba(&mut make_scaler(), &pixels, &mut candidate).is_err());
            }
            assert_eq!(&padded[..pixels.len()], pixels);
            assert!(padded[pixels.len()..].iter().all(|byte| *byte == 0));
        }
    }

    fn write_test_frames(encoder: &mut StreamingEncoder) {
        for index in 0..3u8 {
            let mut rgba = vec![0u8; 16 * 16 * 4];
            for pixel in rgba.chunks_exact_mut(4) {
                pixel.copy_from_slice(&[index.saturating_mul(80), 40, 180, 255]);
            }
            encoder
                .push_rgba_frame(u64::from(index) * 100, &rgba)
                .unwrap();
        }
    }

    pub(super) fn decoded_video_frame_count(path: &Path) -> (usize, u32, u32) {
        if path.extension().is_some_and(|ext| ext == "gif") {
            // Count complete image records independently of FFmpeg packet boundaries.
            let mut decoder = gif::DecodeOptions::new()
                .read_info(std::fs::File::open(path).unwrap())
                .unwrap();
            let dimensions = (u32::from(decoder.width()), u32::from(decoder.height()));
            let mut count = 0;
            while decoder.read_next_frame().unwrap().is_some() {
                count += 1;
            }
            return (count, dimensions.0, dimensions.1);
        }
        let mut input = ffmpeg::format::input(path).unwrap_or_else(|error| {
            panic!("failed to open generated video {}: {error}", path.display())
        });
        let stream = input.streams().best(ffmpeg::media::Type::Video).unwrap();
        let stream_index = stream.index();
        let mut decoder = ffmpeg::codec::context::Context::from_parameters(stream.parameters())
            .unwrap()
            .decoder()
            .video()
            .unwrap();
        let dimensions = (decoder.width(), decoder.height());
        let mut decoded = ffmpeg::frame::Video::empty();
        let mut count = 0usize;
        for (stream, packet) in input.packets() {
            if stream.index() != stream_index {
                continue;
            }
            decoder.send_packet(&packet).unwrap();
            while decoder.receive_frame(&mut decoded).is_ok() {
                count += 1;
            }
        }
        decoder.send_eof().unwrap();
        while decoder.receive_frame(&mut decoded).is_ok() {
            count += 1;
        }
        (count, dimensions.0, dimensions.1)
    }

    #[test]
    fn staging_name_match_is_exact() {
        assert!(is_direct_staging_name(
            ".snow-recording-direct-0123456789abcdef0123456789abcdef.mp4"
        ));
        assert!(!is_direct_staging_name("holiday.mp4"));
        assert!(!is_direct_staging_name(
            ".snow-recording-direct-not-a-uuid.mp4"
        ));
        assert!(!is_direct_staging_name(
            ".snow-recording-direct-0123456789abcdef0123456789abcdef.tmp"
        ));
    }

    #[test]
    fn cleanup_never_removes_ordinary_media() {
        let directory = tempfile::tempdir().unwrap();
        let ordinary = directory.path().join("recording.mp4");
        std::fs::File::create(&ordinary)
            .unwrap()
            .write_all(b"media")
            .unwrap();
        assert_eq!(cleanup_stale_staging_files(directory.path()).unwrap(), 0);
        assert!(ordinary.exists());
    }

    #[test]
    fn animated_outputs_use_their_own_encoders_and_applicable_profile_settings() {
        let directory = tempfile::tempdir().unwrap();
        for (format, name, offline, level) in [
            (ExportFormat::Gif, "gif", false, None),
            (ExportFormat::Apng, "apng", false, Some(6)),
            (ExportFormat::Apng, "apng", true, Some(9)),
            (ExportFormat::Webp, "libwebp_anim", false, Some(5)),
            (ExportFormat::Webp, "libwebp_anim", true, Some(6)),
        ] {
            let path = directory
                .path()
                .join(format!("image-{offline}.{}", format.file_extension()));
            let mut config = encoder_config(path, format);
            config.codec = VideoCodec::H265;
            config.video.quality = 43;
            config.video.speed = VideoEncodingSpeed::Placebo;
            config.execution_mode = ExportExecutionMode::HardwareOnly;
            assert!(StreamingEncoder::create(config.clone()).is_err());
            config.execution_mode = ExportExecutionMode::HardwarePreferred;
            let builder = StreamingEncoder::builder(config);
            let mut encoder = if offline {
                builder.offline_output()
            } else {
                builder
            }
            .create()
            .unwrap();
            assert_eq!(encoder.opened_video_encoder(), (name, false));
            if let StreamingVideoEncoder::Apng(apng) = &encoder.encoder {
                assert_eq!(Some(apng.level as i32), level);
            }
            if let Some(context) = encoder.encoder.ffmpeg() {
                // SAFETY: the live FFmpeg encoder owns both option contexts.
                unsafe {
                    assert_eq!(Some((*context.as_ptr()).compression_level), level);
                    if format == ExportFormat::Webp {
                        let mut quality = 0.0;
                        assert_eq!(
                            ffmpeg::ffi::av_opt_get_double(
                                (*context.as_ptr()).priv_data,
                                c"quality".as_ptr(),
                                0,
                                &mut quality,
                            ),
                            0
                        );
                        assert_eq!(quality, 43.0);
                    }
                }
            }
            write_test_frames(&mut encoder);
            let report = encoder.finish().unwrap();
            assert_eq!(report.requested_video_encoder, name);
            assert!(!report.hardware_fallback);
        }
    }

    #[test]
    fn animation_canvas_rejects_padding_the_stream_cannot_produce() {
        use ffmpeg::codec::Id;

        for (tag, codec, coded) in [
            ("11x9", Id::H264, (16, 16)),
            ("11x9", Id::HEVC, (16, 32)),
            ("11x9", Id::HEVC, (10, 8)),
            ("0x9", Id::HEVC, (16, 16)),
            ("11x9", Id::VP9, (12, 10)),
        ] {
            assert_eq!(parse_animation_canvas(tag, codec, coded), None);
        }
    }

    #[test]
    fn padded_animation_capture_retries_only_the_selected_codec() {
        for (codec, software, coded) in [
            (VideoCodec::H264, "libx264", (14, 12)),
            (VideoCodec::H265, "libx265", (16, 16)),
        ] {
            let directory = tempfile::tempdir().unwrap();
            let path = directory.path().join("animation.mp4");
            let mut config = encoder_config(path.clone(), ExportFormat::Mp4);
            (config.width, config.height) = (13, 11);
            config.codec = codec;
            for mode in [
                ExportExecutionMode::HardwareOnly,
                ExportExecutionMode::HardwarePreferred,
            ] {
                config.execution_mode = mode;
                let mut builder = StreamingEncoder::builder(config.clone()).pad_animation_canvas();
                assert!(builder.supports_native_input());
                assert_eq!(builder.config.execution_mode, mode);
                assert_eq!((builder.config.width, builder.config.height), coded);
                builder.force_hardware_failure = true;
                if mode == ExportExecutionMode::HardwareOnly {
                    assert!(builder.create().is_err());
                    assert!(!path.exists());
                    continue;
                }
                let mut encoder = builder.create().unwrap();
                assert_eq!(encoder.opened_video_encoder(), (software, false));
                encoder
                    .push_rgba_frame_at_pts(0, &[120; 13 * 11 * 4])
                    .unwrap();
                let report = encoder.finish_at_pts(3).unwrap();
                assert!(report.hardware_fallback);
                assert_eq!(
                    crate::clip::ClipSource::open(&path, config.clone())
                        .unwrap()
                        .canvas(),
                    (13, 11)
                );
            }
        }
    }

    #[test]
    fn animated_image_loop_metadata_matches_preference() {
        let directory = tempfile::tempdir().unwrap();
        for format in [ExportFormat::Gif, ExportFormat::Apng, ExportFormat::Webp] {
            let mut normalized_files = Vec::new();
            for enabled in [false, true] {
                let path = directory
                    .path()
                    .join(format!("loop-{enabled}.{}", format.file_extension()));
                let mut config = encoder_config(path.clone(), format);
                config.loop_animated_images = enabled;
                let mut encoder = StreamingEncoder::create(config).unwrap();
                write_test_frames(&mut encoder);
                assert_eq!(encoder.finish().unwrap().encoded_frames, 3);
                let mut bytes = fs::read(&path).unwrap();
                match format {
                    ExportFormat::Gif => {
                        let extension = bytes.windows(11).position(|v| v == b"NETSCAPE2.0");
                        if enabled {
                            let offset =
                                extension.expect("looping GIF needs a Netscape extension") + 11;
                            assert_eq!(&bytes[offset..offset + 5], &[3, 1, 0, 0, 0]);
                            bytes.drain(offset - 14..offset + 5);
                        } else {
                            assert!(
                                extension.is_none(),
                                "play-once GIF must omit the loop extension"
                            );
                        }
                    }
                    ExportFormat::Apng => {
                        let mut offset = 8;
                        let mut plays = None;
                        while offset + 12 <= bytes.len() {
                            let size =
                                u32::from_be_bytes(bytes[offset..offset + 4].try_into().unwrap())
                                    as usize;
                            if &bytes[offset + 4..offset + 8] == b"acTL" {
                                assert_eq!(
                                    u32::from_be_bytes(
                                        bytes[offset + 8..offset + 12].try_into().unwrap()
                                    ),
                                    3
                                );
                                plays = Some(u32::from_be_bytes(
                                    bytes[offset + 12..offset + 16].try_into().unwrap(),
                                ));
                                // Normalize only play count and its dependent acTL CRC.
                                bytes[offset + 12..offset + 20].fill(0);
                            }
                            offset += 12 + size;
                        }
                        assert_eq!(plays, Some(u32::from(!enabled)));
                    }
                    ExportFormat::Webp => {
                        let mut offset = 12;
                        let mut loops = None;
                        let mut frames = 0;
                        while offset + 8 <= bytes.len() {
                            let size = u32::from_le_bytes(
                                bytes[offset + 4..offset + 8].try_into().unwrap(),
                            ) as usize;
                            match &bytes[offset..offset + 4] {
                                b"ANIM" => {
                                    loops = Some(u16::from_le_bytes(
                                        bytes[offset + 12..offset + 14].try_into().unwrap(),
                                    ));
                                    bytes[offset + 12..offset + 14].fill(0);
                                }
                                b"ANMF" => frames += 1,
                                _ => {}
                            }
                            offset += 8 + size + (size & 1);
                        }
                        assert_eq!(loops, Some(u16::from(!enabled)));
                        assert_eq!(frames, 3);
                    }
                    ExportFormat::Mp4 | ExportFormat::M4a => unreachable!(),
                }
                normalized_files.push(bytes);
            }
            // Encoded frames, timing and final-frame content must be identical
            // after normalizing only the container looping metadata.
            assert_eq!(normalized_files[0], normalized_files[1], "{format:?}");
        }
    }

    #[test]
    fn direct_formats_publish_decodable_video_without_audio() {
        let directory = tempfile::tempdir().unwrap();
        for format in [
            ExportFormat::Mp4,
            ExportFormat::Gif,
            ExportFormat::Apng,
            ExportFormat::Webp,
        ] {
            let path = directory
                .path()
                .join(format!("recording.{}", format.file_extension()));
            let mut encoder =
                StreamingEncoder::create(encoder_config(path.clone(), format)).unwrap();
            write_test_frames(&mut encoder);
            let report = encoder.finish().unwrap();
            assert_eq!(report.encoded_frames, 3);
            assert!(path.is_file());
            let (decoded, width, height) = decoded_video_frame_count(&path);
            assert_eq!((width, height), (16, 16));
            assert!(decoded >= 2, "{format:?} should contain changing frames");
            let input = ffmpeg::format::input(&path).unwrap();
            assert!(
                input
                    .streams()
                    .all(|stream| stream.parameters().medium() != ffmpeg::media::Type::Audio),
                "{format:?} should not contain an audio stream"
            );
        }
    }

    #[test]
    fn mp4_streaming_audio_inserts_silence_and_encodes_aac() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("recording.mp4");
        let mut config = encoder_config(path.clone(), ExportFormat::Mp4);
        config.audio = vec![StreamingAudioConfig {
            sample_rate_hz: 48_000,
            channels: 2,
            bitrate_kbps: 160,
            ..Default::default()
        }];
        let mut encoder = StreamingEncoder::create(config).unwrap();
        write_test_frames(&mut encoder);
        let packet = vec![1_000i16; 480 * 2];
        encoder.push_audio_pcm_i16(0, &packet).unwrap();
        encoder.push_audio_pcm_i16(20, &packet).unwrap();
        let report = encoder.finish().unwrap();
        assert_eq!(report.audio_encoder.as_deref(), Some("aac"));
        assert_eq!(report.inserted_silence_frames, 480);
        assert_eq!(report.dropped_audio_frames, 0);
        let input = ffmpeg::format::input(&path).unwrap();
        let audio = input.streams().best(ffmpeg::media::Type::Audio).unwrap();
        assert_eq!(audio.parameters().id(), ffmpeg::codec::Id::AAC);
    }

    // The repository FFmpeg build has no AAC decoder. Use its existing pure-Rust
    // test decoder to verify samples, not merely the presence of MP4 streams.
    fn decode_aac_track(path: &Path, order: usize) -> Vec<f32> {
        use symphonia::core::{
            audio::SampleBuffer, codecs::CODEC_TYPE_AAC, io::MediaSourceStream, probe::Hint,
        };
        let source =
            MediaSourceStream::new(Box::new(fs::File::open(path).unwrap()), Default::default());
        let mut hint = Hint::new();
        hint.with_extension("mp4");
        let mut format = symphonia::default::get_probe()
            .format(&hint, source, &Default::default(), &Default::default())
            .unwrap()
            .format;
        let track = format
            .tracks()
            .iter()
            .filter(|track| track.codec_params.codec == CODEC_TYPE_AAC)
            .nth(order)
            .unwrap();
        let id = track.id;
        let mut decoder = symphonia::default::get_codecs()
            .make(&track.codec_params, &Default::default())
            .unwrap();
        let mut samples = Vec::new();
        loop {
            let packet = match format.next_packet() {
                Ok(packet) => packet,
                Err(symphonia::core::errors::Error::IoError(error))
                    if error.kind() == std::io::ErrorKind::UnexpectedEof =>
                {
                    break;
                }
                Err(error) => panic!("MP4 decode failed: {error}"),
            };
            if packet.track_id() != id {
                continue;
            }
            let decoded = decoder.decode(&packet).unwrap();
            assert_eq!(decoded.spec().rate, 48_000);
            let channels = decoded.spec().channels.count();
            let mut buffer = SampleBuffer::<f32>::new(decoded.capacity() as u64, *decoded.spec());
            buffer.copy_interleaved_ref(decoded);
            samples.extend(
                buffer
                    .samples()
                    .chunks_exact(channels)
                    .map(|frame| frame[0]),
            );
        }
        samples
    }

    #[test]
    fn separate_audio_tracks_round_trip_and_survive_recovery() {
        use ffmpeg::Rescale;
        // Normal mux, staged mux without failure, and staged mux after device loss.
        for recovery in 0..3 {
            for sources in [
                vec!["system", "microphone"],
                vec!["system"],
                vec!["microphone"],
            ] {
                let directory = tempfile::tempdir().unwrap();
                let path = directory.path().join("separate.mp4");
                let mut config = encoder_config(path.clone(), ExportFormat::Mp4);
                config.video.speed = VideoEncodingSpeed::UltraFast;
                config.audio = sources
                    .iter()
                    .enumerate()
                    .map(|(index, id)| StreamingAudioConfig {
                        track_id: (*id).into(),
                        bitrate_kbps: if *id == "system" { 160 } else { 96 },
                        title: if *id == "system" {
                            "Speaker audio"
                        } else {
                            "Microphone"
                        }
                        .into(),
                        default: index == 0,
                        ..Default::default()
                    })
                    .collect();
                let builder = StreamingEncoder::builder(config);
                let mut encoder = if recovery == 0 {
                    builder
                } else {
                    builder.recoverable()
                }
                .create()
                .unwrap();
                assert!(
                    encoder
                        .push_audio_track_pcm_i16("missing", 0, &[0; 960])
                        .is_err()
                );
                if sources.len() == 2 {
                    assert!(encoder.push_audio_pcm_i16(0, &[0; 960]).is_err());
                }
                for half in 0..2 {
                    for pts in (half * 5)..(half * 5 + 5) {
                        encoder
                            .push_rgba_frame_at_pts(pts, &[128; 16 * 16 * 4])
                            .unwrap();
                    }
                    for id in &sources {
                        let frequency = if *id == "system" { 440.0 } else { 880.0 };
                        let samples: Vec<i16> = (0..24_000)
                            .flat_map(|frame| {
                                let sample = (8_000.0
                                    * (std::f64::consts::TAU
                                        * frequency
                                        * (half * 24_000 + frame) as f64
                                        / 48_000.0)
                                        .sin()) as i16;
                                [sample, sample]
                            })
                            .collect();
                        encoder
                            .push_audio_track_pcm_i16(id, half * 500, &samples)
                            .unwrap();
                    }
                    if half == 0 && recovery == 2 {
                        encoder
                            .recover_to_software("injected audio isolation test failure")
                            .unwrap();
                    }
                }
                let report = encoder.finish_at_pts(10).unwrap();
                assert_eq!(report.recovery_count, u32::from(recovery == 2));
                assert_eq!(report.encoded_audio_frames, 48_000 * sources.len() as u64);
                let input = ffmpeg::format::input(&path).unwrap();
                assert_eq!(input.nb_streams(), 1 + sources.len() as u32);
                let expected_rates = sources
                    .iter()
                    .map(|id| if *id == "system" { "160" } else { "96" })
                    .collect::<Vec<_>>()
                    .join(",");
                assert_eq!(
                    input.metadata().get(crate::codec::AUDIO_BITRATES_METADATA),
                    Some(expected_rates.as_str())
                );
                for (order, id) in sources.iter().enumerate() {
                    let mut input = ffmpeg::format::input(&path).unwrap();
                    let stream = input.stream(order + 1).unwrap();
                    assert_eq!(stream.parameters().id(), ffmpeg::codec::Id::AAC);
                    assert_eq!(
                        stream.metadata().get("handler_name"),
                        Some(if *id == "system" {
                            "Speaker audio"
                        } else {
                            "Microphone"
                        })
                    );
                    assert_eq!(
                        stream
                            .disposition()
                            .contains(ffmpeg::format::stream::Disposition::DEFAULT),
                        order == 0
                    );
                    assert!(
                        (stream.duration().rescale(stream.time_base(), (1, 48_000)) - 48_000).abs()
                            <= 1024
                    );
                    let mut timestamps = Vec::new();
                    for (stream, packet) in input.packets() {
                        if stream.index() == order + 1 {
                            timestamps.push(packet.pts().unwrap());
                        }
                    }
                    let decoded = decode_aac_track(&path, order);
                    assert!(timestamps.len() > 40);
                    assert!(timestamps.windows(2).all(|pair| pair[1] - pair[0] == 1024));
                    assert!(decoded.len() >= 48_000);
                    let samples = &decoded[4096..44_000];
                    let energy = |frequency: f64| {
                        let (mut real, mut imaginary) = (0.0, 0.0);
                        for (index, sample) in samples.iter().enumerate() {
                            let phase = std::f64::consts::TAU * frequency * index as f64 / 48_000.0;
                            real += f64::from(*sample) * phase.cos();
                            imaginary += f64::from(*sample) * phase.sin();
                        }
                        real * real + imaginary * imaginary
                    };
                    let (own, other) = if *id == "system" {
                        (440.0, 880.0)
                    } else {
                        (880.0, 440.0)
                    };
                    assert!(
                        energy(own) > 100.0 * energy(other),
                        "{id}: sources must remain independent"
                    );
                }
                assert_eq!(fs::read_dir(directory.path()).unwrap().count(), 1);
            }
        }
    }

    #[test]
    fn audio_track_routing_rejects_duplicate_ids_and_defaults() {
        let mut config = encoder_config(PathBuf::from("recording.mp4"), ExportFormat::Mp4);
        config.audio = vec![StreamingAudioConfig::default(); 2];
        assert!(config.validate().is_err());
        config.audio[1].track_id = "microphone".into();
        assert!(config.validate().is_err());
        config.audio[1].default = false;
        assert!(config.validate().is_ok());
        config.audio[0].track_id.clear();
        assert!(config.validate().is_err());
    }

    #[test]
    fn animated_formats_reject_audio_configuration() {
        let mut config = encoder_config(PathBuf::from("recording.gif"), ExportFormat::Gif);
        config.audio = vec![StreamingAudioConfig {
            sample_rate_hz: 48_000,
            channels: 2,
            bitrate_kbps: 160,
            ..Default::default()
        }];
        assert!(config.validate().is_err());
    }

    #[test]
    fn publication_failure_removes_direct_staging_file() {
        let directory = tempfile::tempdir().unwrap();
        let output = directory.path().join("recording.mp4");
        std::fs::create_dir(&output).unwrap();
        let mut encoder =
            StreamingEncoder::create(encoder_config(output.clone(), ExportFormat::Mp4)).unwrap();
        write_test_frames(&mut encoder);
        assert!(encoder.finish().is_err());
        assert!(output.is_dir());
        assert_eq!(std::fs::read_dir(&output).unwrap().count(), 0);
        assert!(
            std::fs::read_dir(directory.path())
                .unwrap()
                .filter_map(std::result::Result::ok)
                .all(|entry| !entry
                    .file_name()
                    .to_string_lossy()
                    .starts_with(DIRECT_STAGING_PREFIX))
        );
    }
    #[test]
    fn failure_preservation_keeps_only_opted_in_plain_staging_after_drop() {
        for retain in [false, true] {
            let directory = tempfile::tempdir().unwrap();
            let output = directory.path().join("recording.mp4");
            let mut encoder =
                StreamingEncoder::builder(encoder_config(output.clone(), ExportFormat::Mp4))
                    .software_only()
                    .create()
                    .unwrap();
            if retain {
                encoder.retain_failed_output();
            }
            write_test_frames(&mut encoder);
            let failure = encoder.preserve_failure("stop-time input write failed");
            drop(encoder);
            assert!(!output.exists());
            if retain {
                let message = failure.unwrap().to_string();
                let retained = PathBuf::from(
                    message
                        .split("recoverable media is retained in ")
                        .nth(1)
                        .unwrap(),
                );
                assert!(retained.join("timeline.txt").is_file());
                assert_eq!(
                    decoded_video_frame_count(&retained.join("recording.mp4")),
                    (3, 16, 16)
                );
            } else {
                assert!(failure.is_none());
                assert_eq!(fs::read_dir(directory.path()).unwrap().count(), 0);
            }
        }
    }

    #[test]
    fn failure_preservation_seals_pending_static_media_and_observed_duration() {
        use ffmpeg::Rescale;
        for retain in [false, true] {
            for prepared in [false, true] {
                for last_pts in [None, Some(0), Some(100)] {
                    let directory = tempfile::tempdir().unwrap();
                    let output = directory.path().join("recording.mp4");
                    let mut encoder = StreamingEncoder::builder(encoder_config(
                        output.clone(),
                        ExportFormat::Mp4,
                    ))
                    .software_only()
                    .create()
                    .unwrap();
                    if retain {
                        encoder.retain_failed_output();
                    }
                    if let Some(last_pts) = last_pts {
                        if prepared {
                            let mut rgba =
                                ffmpeg::frame::Video::new(ffmpeg::format::Pixel::RGBA, 16, 16);
                            copy_rgba_into_frame(&mut rgba, &[80; 16 * 16 * 4]).unwrap();
                            let frame = encoder.prepare_rgba_video_frame(&rgba).unwrap();
                            encoder.push_prepared_video_frame_at_pts(0, frame).unwrap();
                        } else {
                            encoder
                                .push_rgba_frame_at_pts(0, &[80; 16 * 16 * 4])
                                .unwrap();
                        }
                        if last_pts > 0 {
                            encoder
                                .observe_unchanged_video_frame_at_pts(last_pts)
                                .unwrap();
                        }
                    }
                    let failure = encoder.preserve_failure("capture source lost");
                    drop(encoder);
                    assert!(!output.exists());
                    if retain && let Some(last_pts) = last_pts {
                        let message = failure.expect("pending image must be retained").to_string();
                        let retained = PathBuf::from(
                            message
                                .split("recoverable media is retained in ")
                                .nth(1)
                                .unwrap(),
                        );
                        let media = retained.join("recording.mp4");
                        assert!(retained.join("timeline.txt").is_file());
                        assert_eq!(decoded_video_frame_count(&media), (1, 16, 16));
                        let mut input = ffmpeg::format::input(&media).unwrap();
                        let stream = input.streams().best(ffmpeg::media::Type::Video).unwrap();
                        let index = stream.index();
                        let time_base = stream.time_base();
                        let end = input
                            .packets()
                            .filter(|(stream, _)| stream.index() == index)
                            .map(|(_, packet)| {
                                (packet.pts().unwrap() + packet.duration())
                                    .rescale(time_base, (1, 10))
                            })
                            .max();
                        assert_eq!(end, Some(last_pts as i64 + 1));
                    } else {
                        assert!(failure.is_none());
                        assert_eq!(fs::read_dir(directory.path()).unwrap().count(), 0);
                    }
                }
            }
        }
    }

    #[test]
    fn failure_preservation_keeps_known_stop_boundary_for_pending_static_media() {
        use ffmpeg::Rescale;
        let directory = tempfile::tempdir().unwrap();
        let output = directory.path().join("recording.mp4");
        let mut encoder =
            StreamingEncoder::create(encoder_config(output.clone(), ExportFormat::Mp4)).unwrap();
        encoder.retain_failed_output();
        encoder
            .push_rgba_frame_at_pts(0, &[80; 16 * 16 * 4])
            .unwrap();
        encoder.observe_unchanged_video_frame_at_pts(100).unwrap();
        let message = encoder
            .preserve_failure_at_duration(
                "finalization failed",
                std::time::Duration::from_millis(10_150),
            )
            .expect("pending image must be retained")
            .to_string();
        drop(encoder);
        assert!(!output.exists());
        let retained = PathBuf::from(
            message
                .split("recoverable media is retained in ")
                .nth(1)
                .unwrap(),
        );
        let media = retained.join("recording.mp4");
        assert_eq!(decoded_video_frame_count(&media), (1, 16, 16));
        let mut input = ffmpeg::format::input(&media).unwrap();
        let stream = input.streams().best(ffmpeg::media::Type::Video).unwrap();
        let index = stream.index();
        let time_base = stream.time_base();
        let end = input
            .packets()
            .filter(|(stream, _)| stream.index() == index)
            .map(|(_, packet)| {
                (packet.pts().unwrap() + packet.duration()).rescale(time_base, (1, 1_000_000))
            })
            .max();
        assert_eq!(end, Some(10_150_000));
    }

    #[test]
    fn pending_static_cancellation_removes_opted_in_staging() {
        let directory = tempfile::tempdir().unwrap();
        let output = directory.path().join("recording.mp4");
        let mut encoder =
            StreamingEncoder::create(encoder_config(output.clone(), ExportFormat::Mp4)).unwrap();
        encoder.retain_failed_output();
        encoder
            .push_rgba_frame_at_pts(0, &[80; 16 * 16 * 4])
            .unwrap();
        encoder.observe_unchanged_video_frame_at_pts(100).unwrap();
        let token = snow_core::cancellation::CancellationToken::default();
        token.cancel();
        assert!(matches!(
            encoder.finish_at_pts_cancelable(101, &token),
            Err(RecordingExportError::ExportCanceled)
        ));
        assert!(!output.exists());
        assert_eq!(fs::read_dir(directory.path()).unwrap().count(), 0);
    }

    #[test]
    fn retained_native_style_failure_keeps_playable_media_but_cancellation_does_not() {
        let directory = tempfile::tempdir().unwrap();
        let output = directory.path().join("recording.mp4");
        fs::create_dir(&output).unwrap();
        fs::write(output.join("existing"), b"existing").unwrap();
        let mut encoder =
            StreamingEncoder::create(encoder_config(output.clone(), ExportFormat::Mp4)).unwrap();
        encoder.retain_failed_output();
        write_test_frames(&mut encoder);
        let error = encoder.finish().unwrap_err().to_string();
        let retained = PathBuf::from(
            error
                .split("recoverable media is retained in ")
                .nth(1)
                .unwrap(),
        );
        assert!(retained.join("timeline.txt").is_file());
        assert_eq!(
            decoded_video_frame_count(&retained.join("recording.mp4")).0,
            3
        );
        assert_eq!(fs::read(output.join("existing")).unwrap(), b"existing");
        let canceled = directory.path().join("canceled.mp4");
        let mut encoder =
            StreamingEncoder::create(encoder_config(canceled.clone(), ExportFormat::Mp4)).unwrap();
        encoder.retain_failed_output();
        write_test_frames(&mut encoder);
        let token = snow_core::cancellation::CancellationToken::default();
        token.cancel();
        let count = fs::read_dir(directory.path()).unwrap().count();
        assert!(encoder.finish_at_pts_cancelable(3, &token).is_err());
        assert!(!canceled.exists());
        assert_eq!(fs::read_dir(directory.path()).unwrap().count(), count - 1);
    }

    #[test]
    fn offline_output_rejects_live_recovery_and_preserves_software_fallback() {
        let directory = tempfile::tempdir().unwrap();
        let config = encoder_config(directory.path().join("offline.mp4"), ExportFormat::Mp4);
        let error = StreamingEncoder::builder(config.clone())
            .offline_output()
            .recoverable()
            .create()
            .err()
            .unwrap();
        assert!(matches!(error, RecordingExportError::InvalidConfig(_)));
        assert_eq!(fs::read_dir(directory.path()).unwrap().count(), 0);
        let mut config = config;
        config.execution_mode = ExportExecutionMode::HardwareOnly;
        let mut strict = StreamingEncoder::builder(config.clone()).offline_output();
        strict.force_hardware_failure = true;
        assert!(strict.create().is_err());
        assert!(!config.output_path.exists());

        config.execution_mode = ExportExecutionMode::HardwarePreferred;
        let mut builder = StreamingEncoder::builder(config)
            .offline_output()
            .software_fallback_threads(2);
        builder.force_hardware_failure = true;
        let mut encoder = builder.create().unwrap();
        assert_eq!(encoder.opened_video_encoder(), ("libx264", false));
        assert_eq!(encoder.report.effective_encode_threads, 2);
        write_test_frames(&mut encoder);
        encoder.finish().unwrap();
    }

    fn assert_mp4_timeline(path: &Path, fps: i32, expected: &[i64], end: i64) {
        let mut input = ffmpeg::format::input(&path).unwrap();
        let stream = input.streams().best(ffmpeg::media::Type::Video).unwrap();
        let index = stream.index();
        let base = stream.time_base();
        assert_eq!(stream.duration().rescale(base, (1, fps)), end);
        let mut last_dts = None;
        let mut timestamps = Vec::new();
        for (_, packet) in input.packets().filter(|(s, _)| s.index() == index) {
            let (pts, dts) = (packet.pts().unwrap(), packet.dts().unwrap());
            assert!(dts <= pts && last_dts.is_none_or(|last| last < dts));
            last_dts = Some(dts);
            timestamps.push(pts.rescale(base, (1, fps)));
        }
        timestamps.sort_unstable();
        assert_eq!(timestamps, expected);
    }

    #[test]
    #[ignore = "requires an available native H.264 encoder"]
    fn offline_hardware_sparse_frames_preserve_timestamps_and_endpoint() {
        let directory = tempfile::tempdir().unwrap();
        let timestamps = [0, 7, 30, 45, 90, 91, 92, 93];
        for budgeted in [false, true] {
            let path = directory
                .path()
                .join(format!("offline-hardware-{budgeted}.mp4"));
            let mut config = encoder_config(path.clone(), ExportFormat::Mp4);
            config.width = 640;
            config.height = 360;
            config.fps = 30;
            config.execution_mode = ExportExecutionMode::HardwareOnly;
            let mut encoder = StreamingEncoder::builder(config)
                .offline_output_with_preset(budgeted.then_some(VideoEncodingSpeed::Placebo))
                .source_encoding(budgeted.then_some(SourceVideoEncoding {
                    preferred_encoder: None,
                    target_rate: Some(2_000_000),
                    srgb: false,
                    display_matrix: None,
                }))
                .create()
                .unwrap();
            assert!(encoder.opened_video_encoder().1, "native encoder required");
            for (index, &pts) in timestamps.iter().enumerate() {
                encoder
                    .push_rgba_frame_at_pts(
                        pts as u64,
                        &[40 + index as u8 * 20, 80, 120, 255].repeat(640 * 360),
                    )
                    .unwrap();
            }
            let report = encoder.finish_at_pts(120).unwrap();
            assert_eq!(report.encoded_frames, timestamps.len() as u64);
            assert_eq!(
                decoded_video_frame_count(&path),
                (timestamps.len(), 640, 360)
            );
            assert_mp4_timeline(&path, 30, &timestamps, 120);
        }
    }

    #[test]
    fn software_presets_buffer_reorder_and_flush_variable_duration_frames() {
        use ffmpeg::Rescale;
        let directory = tempfile::tempdir().unwrap();
        for (codec, recoverable, offline, frame_count, initial_hold, final_hold) in [
            (VideoCodec::H264, false, false),
            (VideoCodec::H264, true, false),
            (VideoCodec::H265, false, false),
            (VideoCodec::H265, true, false),
            (VideoCodec::H264, false, true),
            (VideoCodec::H265, false, true),
        ]
        .into_iter()
        .flat_map(|(codec, recoverable, offline)| {
            [(94, 0, 20), (96, 0, 20), (97, 0, 20), (96, 20, 0)].map(
                move |(count, initial, end)| (codec, recoverable, offline, count, initial, end),
            )
        }) {
            let path = directory.path().join(format!(
                "buffered-{codec:?}-{recoverable}-{offline}-{frame_count}-{initial_hold}.mp4"
            ));
            let mut config = encoder_config(path.clone(), ExportFormat::Mp4);
            config.codec = codec;
            config.width = 64;
            config.height = 64;
            config.encode_threads = 2;
            let builder = StreamingEncoder::builder(config);
            let mut encoder = if recoverable {
                builder.recoverable()
            } else if offline {
                builder.offline_output()
            } else {
                builder
            }
            .create()
            .unwrap();
            let mut expected = Vec::new();
            let mut pts = 0;
            // Similar images encourage B-frames; unequal holds expose FIFO duration bugs.
            for index in 0..frame_count {
                let duration = 1 + index % 4 + if index == 0 { initial_hold } else { 0 };
                expected.push((pts, duration));
                let mut pixels = vec![80; 64 * 64 * 4];
                for pixel in pixels.chunks_exact_mut(4).skip(index % 64).take(64) {
                    pixel.copy_from_slice(&[180, 180, 180, 255]);
                }
                encoder.push_rgba_frame_at_pts(pts as u64, &pixels).unwrap();
                // Preset lookahead is a fixed tail, independent of recording length.
                assert!(encoder.pending_timed_durations.len() < 64);
                pts += duration;
            }
            let emitted = encoder.report.video_packets;
            assert!(
                emitted > 0 && emitted < (frame_count - 1) as u64,
                "expected ongoing buffered encoding"
            );
            // A prolonged final still must survive delayed packet emission at stop.
            expected.last_mut().unwrap().1 += final_hold;
            let report = encoder.finish_at_pts((pts + final_hold) as u64).unwrap();
            assert_eq!(report.video_packets, frame_count as u64);
            let mut input = ffmpeg::format::input(&path).unwrap();
            let stream = input.streams().best(ffmpeg::media::Type::Video).unwrap();
            let time_base = stream.time_base();
            // Both MP4 media and movie durations must include the final hold.
            assert_eq!(
                stream.duration().rescale(time_base, (1, 10)),
                (pts + final_hold) as i64
            );
            assert_eq!(
                input.duration().rescale((1, 1_000_000), (1, 10)),
                (pts + final_hold) as i64
            );
            let mut previous_dts = None;
            let mut packets: Vec<_> = input
                .packets()
                .map(|(_, packet)| {
                    let dts = packet.dts().unwrap();
                    assert!(previous_dts.is_none_or(|previous| dts > previous));
                    assert!(dts <= packet.pts().unwrap());
                    previous_dts = Some(dts);
                    (
                        packet.pts().unwrap().rescale(time_base, (1, 10)),
                        packet.duration().rescale(time_base, (1, 10)),
                    )
                })
                .collect();
            assert!(
                packets.windows(2).any(|pair| pair[0].0 > pair[1].0),
                "preset should permit reordered frames: {codec:?}"
            );
            packets.sort_unstable();
            // MP4 sample durations describe decode order (stts). Presentation
            // holds follow consecutive PTS and the track's final endpoint.
            assert_eq!(
                packets.iter().map(|(p, _)| *p).collect::<Vec<_>>(),
                expected
                    .into_iter()
                    .map(|(p, _)| p as i64)
                    .collect::<Vec<_>>()
            );
            if codec == VideoCodec::H264 {
                assert_eq!(decoded_video_frame_count(&path), (frame_count, 64, 64));
            }
        }
    }

    #[test]
    fn explicit_pts_and_endpoint_preserve_variable_duration_and_decode() {
        let directory = tempfile::tempdir().unwrap();
        let output = directory.path().join("timing.mp4");
        let mut encoder =
            StreamingEncoder::create(encoder_config(output.clone(), ExportFormat::Mp4)).unwrap();
        encoder
            .push_rgba_frame_at_pts(0, &[80; 16 * 16 * 4])
            .unwrap();
        encoder
            .push_rgba_frame_at_pts(3, &[160; 16 * 16 * 4])
            .unwrap();
        let report = encoder.finish_at_pts(10).unwrap();
        assert_eq!(report.encoded_frames, 2);
        assert_eq!(decoded_video_frame_count(&output).0, 2);
        let mut input = ffmpeg::format::input(&output).unwrap();
        let stream = input.streams().best(ffmpeg::media::Type::Video).unwrap();
        let index = stream.index();
        let time_base = stream.time_base();
        let packets: Vec<_> = input
            .packets()
            .filter(|(stream, _)| stream.index() == index)
            .map(|(_, packet)| (packet.pts().unwrap(), packet.duration()))
            .collect();
        assert_eq!(packets.len(), 2);
        let seconds = |ticks: i64| {
            ticks as f64 * f64::from(time_base.numerator()) / f64::from(time_base.denominator())
        };
        assert!((seconds(packets[1].0) - 0.3).abs() < 0.001);
        assert!((seconds(packets[1].0 + packets[1].1) - 1.0).abs() < 0.001);
    }

    #[test]
    fn coalesced_images_keep_changed_pts_and_implicit_final_hold() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("coalesced.mp4");
        let mut encoder =
            StreamingEncoder::create(encoder_config(path.clone(), ExportFormat::Mp4)).unwrap();
        encoder.set_frame_reuse(VideoFrameReuse::Coalesce);
        let mut pixels = RasterBuffer::zeroed(16 * 16 * 4);
        for pts in 0..31 {
            let value = if pts < 7 {
                80
            } else if pts < 15 {
                140
            } else {
                200
            };
            pixels.resize(16 * 16 * 4, value);
            pixels.fill(value);
            pixels = encoder.push_raster_rgba_frame_at_pts(pts, pixels).unwrap();
        }
        let report = encoder.finish().unwrap();
        assert_eq!(report.encoded_frames, 3);
        assert_eq!(report.coalesced_frames, 28);
        assert_eq!(decoded_video_frame_count(&path).0, 3);
        let mut input = ffmpeg::format::input(&path).unwrap();
        let stream = input.streams().best(ffmpeg::media::Type::Video).unwrap();
        let index = stream.index();
        let time_base = stream.time_base();
        assert_eq!(stream.duration().rescale(time_base, (1, 10)), 31);
        let mut pts: Vec<_> = input
            .packets()
            .filter(|(stream, _)| stream.index() == index)
            .map(|(_, packet)| packet.pts().unwrap().rescale(time_base, (1, 10)))
            .collect();
        pts.sort_unstable();
        assert_eq!(pts, [0, 7, 15]);
    }

    #[test]
    fn prepared_frame_submission_rejects_missing_or_undersized_storage() {
        let directory = tempfile::tempdir().unwrap();
        for borrowed in [false, true] {
            for allocated in [false, true] {
                let mut config = encoder_config(
                    directory
                        .path()
                        .join(format!("invalid-{borrowed}-{allocated}.mp4")),
                    ExportFormat::Mp4,
                );
                config.height = 128;
                let mut encoder = StreamingEncoder::create(config).unwrap();
                let format = encoder.input_pixel_format();
                let mut frame = if allocated {
                    ffmpeg::frame::Video::new(format, 1, 1)
                } else {
                    ffmpeg::frame::Video::empty()
                };
                frame.set_format(format);
                frame.set_width(16);
                frame.set_height(128);
                let result = if borrowed {
                    encoder.push_prepared_video_frame_ref_at_pts(0, &frame)
                } else {
                    encoder.push_prepared_video_frame_at_pts(0, frame)
                };
                assert!(
                    result.is_err(),
                    "borrowed={borrowed}, allocated={allocated}"
                );
                assert_eq!(encoder.admitted_frames, 0);
                assert!(encoder.pending.is_none());
            }
        }
    }

    #[test]
    fn mp4_submits_the_entire_hold_to_the_codec_before_muxing() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("holds.mp4");
        let mut encoder = StreamingEncoder::builder(encoder_config(path, ExportFormat::Mp4))
            .offline_output()
            .create()
            .unwrap();
        encoder.set_frame_reuse(VideoFrameReuse::Coalesce);
        let pixels = [80; 16 * 16 * 4];
        encoder.push_rgba_frame_at_pts(0, &pixels).unwrap();
        encoder.push_rgba_frame_at_pts(45, &pixels).unwrap();
        encoder
            .push_rgba_frame_at_pts(90, &[100; 16 * 16 * 4])
            .unwrap();
        let Conversion::Cpu { frame, .. } = &encoder.conversion else {
            panic!("expected converted MP4 frame");
        };
        assert_eq!(frame.packet().duration, 90);

        // Inspect the native packet before VideoPacketDurations can restore its
        // duration. The same FFmpeg flag controls Media Foundation sample lengths.
        let codec = encoder.encoder.ffmpeg_mut().unwrap();
        codec.send_eof().unwrap();
        let mut packet = ffmpeg::Packet::empty();
        codec.receive_packet(&mut packet).unwrap();
        assert_eq!((packet.pts(), packet.duration()), (Some(0), 90));
    }

    #[test]
    fn offline_mp4_does_not_force_the_source_picture_order_on_the_encoder() {
        let directory = tempfile::tempdir().unwrap();
        for preset in [None, Some(VideoEncodingSpeed::Medium)] {
            let path = directory.path().join(format!("prepared-{preset:?}.mp4"));
            let mut encoder =
                StreamingEncoder::builder(encoder_config(path.clone(), ExportFormat::Mp4))
                    .offline_output_with_preset(preset)
                    .create()
                    .unwrap();
            let mut frame = ffmpeg::frame::Video::new(encoder.input_pixel_format(), 16, 16);
            for plane in 0..frame.planes() {
                frame.data_mut(plane).fill(128);
            }
            // A trim can begin on a B picture. These fields describe the old GOP.
            use ffmpeg::picture::Type;
            for (pts, kind) in [(0, Type::B), (1, Type::P), (300, Type::B), (301, Type::I)] {
                frame.set_kind(kind);
                if kind == Type::I {
                    unsafe { (*frame.as_mut_ptr()).flags |= ffmpeg::ffi::AV_FRAME_FLAG_KEY };
                }
                encoder
                    .push_prepared_video_frame_ref_at_pts(pts, &frame)
                    .unwrap();
                let PendingPixels::Prepared(retained) = &encoder.pending.as_ref().unwrap().pixels
                else {
                    panic!("expected a prepared frame");
                };
                assert_eq!(retained.kind(), Type::None);
                assert!(!retained.is_key());
                assert_eq!(frame.kind(), kind);
                assert_eq!(frame.is_key(), kind == Type::I);
            }
            encoder.finish_at_pts(330).unwrap();
            assert_eq!(decoded_video_frame_count(&path).0, 4);
            assert_mp4_timeline(&path, 10, &[0, 1, 300, 301], 330);
        }
    }

    #[test]
    fn backward_pts_preserve_the_pending_image_and_its_observed_interval() {
        let directory = tempfile::tempdir().unwrap();
        let first = [20, 80, 40, 255].repeat(16 * 16);
        let second = [160, 10, 30, 255].repeat(16 * 16);
        for format in [ExportFormat::Gif, ExportFormat::Apng] {
            for prepared in [true, false] {
                let path = directory
                    .path()
                    .join(format!("backward-{prepared}.{}", format.file_extension()));
                let config = encoder_config(path.clone(), format);
                let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
                encoder.set_frame_reuse(VideoFrameReuse::Coalesce);
                encoder.push_rgba_frame_at_pts(0, &first).unwrap();
                let mut frame = ffmpeg::frame::Video::new(ffmpeg::format::Pixel::RGBA, 16, 16);
                if prepared {
                    copy_rgba_into_frame(&mut frame, &second).unwrap();
                    encoder
                        .push_prepared_video_frame_ref_at_pts(5, &frame)
                        .unwrap();
                } else {
                    encoder.push_rgba_frame_at_pts(5, &second).unwrap();
                }
                assert!(matches!(
                    encoder.push_rgba_frame_at_pts(4, &first),
                    Err(RecordingExportError::InvalidConfig(_))
                ));
                copy_rgba_into_frame(&mut frame, &first).unwrap();
                assert!(matches!(
                    encoder.push_prepared_video_frame_at_pts(4, frame),
                    Err(RecordingExportError::InvalidConfig(_))
                ));

                encoder.observe_unchanged_video_frame_at_pts(7).unwrap();
                // Even an identical raster must not roll back the latest observation.
                assert!(matches!(
                    encoder.push_raster_rgba_frame_at_pts(6, second.clone().into()),
                    Err(RecordingExportError::InvalidConfig(_))
                ));
                // Correcting the last observation leaves the earlier interval intact.
                encoder.push_rgba_frame_at_pts(7, &first).unwrap();
                let report = encoder.finish_at_pts(8).unwrap();
                assert_eq!(report.encoded_frames, 3);
                assert_eq!(report.coalesced_frames, 1);

                let source = crate::clip::ClipSource::open(&path, config).unwrap();
                assert_eq!(
                    [0, 1, 2, 3].map(|i| source.boundary(i)),
                    [0, 500_000, 700_000, 800_000]
                );
                let mut reader = crate::clip::VideoReader::open(source, false).unwrap();
                let mut actual = Vec::new();
                reader.read(500_000, &Default::default()).unwrap();
                reader.copy_rgba(&mut actual).unwrap();
                assert_eq!(actual, second);
            }
        }
    }

    #[test]
    fn same_pts_replacement_uses_the_last_image_across_input_types() {
        let directory = tempfile::tempdir().unwrap();
        for format in [ExportFormat::Gif, ExportFormat::Apng] {
            let mut outputs = Vec::new();
            for (name, replace_prepared) in [
                ("reference", None),
                ("prepared_first", Some(true)),
                ("packed_first", Some(false)),
            ] {
                let path = directory
                    .path()
                    .join(format!("{name}.{}", format.file_extension()));
                let mut encoder =
                    StreamingEncoder::create(encoder_config(path.clone(), format)).unwrap();
                let old = [200, 10, 40, 255].repeat(16 * 16);
                let new = [40, 20, 200, 255].repeat(16 * 16);
                if let Some(prepared_first) = replace_prepared {
                    let mut frame = ffmpeg::frame::Video::new(ffmpeg::format::Pixel::RGBA, 16, 16);
                    if prepared_first {
                        copy_rgba_into_frame(&mut frame, &old).unwrap();
                        encoder
                            .push_prepared_video_frame_ref_at_pts(0, &frame)
                            .unwrap();
                        encoder.push_rgba_frame_at_pts(0, &new).unwrap();
                    } else {
                        encoder.push_rgba_frame_at_pts(0, &old).unwrap();
                        copy_rgba_into_frame(&mut frame, &new).unwrap();
                        encoder.push_prepared_video_frame_at_pts(0, frame).unwrap();
                    }
                } else {
                    encoder.push_rgba_frame_at_pts(0, &new).unwrap();
                }
                encoder.repeat_video_frame_at_pts(2, true).unwrap();
                encoder.push_rgba_frame_at_pts(4, &old).unwrap();
                let report = encoder.finish_at_pts(5).unwrap();
                assert_eq!(
                    report.coalesced_frames,
                    u64::from(replace_prepared.is_some())
                );
                assert_eq!(report.encoded_frames, 3);
                outputs.push(fs::read(path).unwrap());
            }
            assert_eq!(outputs[0], outputs[1], "{format:?} prepared to packed");
            assert_eq!(outputs[0], outputs[2], "{format:?} packed to prepared");
        }
    }

    #[test]
    fn animations_use_direct_rgba_for_packed_and_prepared_pixels() {
        for format in [ExportFormat::Gif, ExportFormat::Apng] {
            check_direct_rgba(format);
        }
    }

    fn check_direct_rgba(format: ExportFormat) {
        let directory = tempfile::tempdir().unwrap();
        let mut outputs = Vec::new();
        for prepared in [false, true] {
            let path = directory
                .path()
                .join(format!("direct-{prepared}.{}", format.file_extension()));
            let mut config = encoder_config(path.clone(), format);
            config.width = 17;
            let mut encoder = StreamingEncoder::create(config).unwrap();
            encoder.set_conversion_threads(4).unwrap();
            assert!(matches!(encoder.conversion, Conversion::DirectRgba));
            assert!(encoder.encoder.ffmpeg().is_none());

            let first = [20, 40, 80, 255].repeat(17 * 16);
            let second = [85, 70, 55, 127].repeat(17 * 16);
            if prepared {
                let mut rgba = ffmpeg::frame::Video::new(ffmpeg::format::Pixel::RGBA, 17, 16);
                copy_rgba_into_frame(&mut rgba, &first).unwrap();
                let retained = encoder.prepare_rgba_video_frame(&rgba).unwrap();
                assert_eq!(retained.data(0).as_ptr(), rgba.data(0).as_ptr());
                encoder
                    .push_prepared_video_frame_at_pts(0, retained)
                    .unwrap();
                // Reusing the source must leave the pending picture intact.
                copy_rgba_into_frame(&mut rgba, &second).unwrap();
            } else {
                encoder.push_rgba_frame_at_pts(0, &first).unwrap();
            }
            encoder.push_rgba_frame_at_pts(3, &second).unwrap();
            let report = encoder.finish_at_pts(5).unwrap();
            #[cfg(feature = "bench-timing")]
            {
                assert_eq!(report.timings.gpu_surface_submissions, 0);
                assert_eq!(report.timings.cpu_conversions, 0);
            }
            assert_eq!(report.conversion_backend, "direct_rgba");
            assert_eq!(report.conversion_threads, 0);
            assert_eq!(report.effective_conversion_threads, None);
            assert_eq!(report.encoded_frames, 2);
            outputs.push(fs::read(path).unwrap());
        }
        assert_eq!(outputs[0], outputs[1]);
    }

    #[test]
    fn prepared_frame_submission_round_trips_packed_and_planar_formats() {
        let directory = tempfile::tempdir().unwrap();
        for (format, extension) in [
            (ExportFormat::Mp4, "mp4"),
            (ExportFormat::Gif, "gif"),
            (ExportFormat::Apng, "apng"),
        ] {
            let path = directory.path().join(format!("prepared.{extension}"));
            let mut encoder =
                StreamingEncoder::create(encoder_config(path.clone(), format)).unwrap();
            let mut rgba = ffmpeg::frame::Video::new(ffmpeg::format::Pixel::RGBA, 16, 16);
            for pts in 0..3 {
                let pixels = [pts as u8 * 80; 16 * 16 * 4];
                copy_rgba_into_frame(&mut rgba, &pixels).unwrap();
                let prepared = encoder.prepare_rgba_video_frame(&rgba).unwrap();
                if pts % 2 == 0 {
                    encoder
                        .push_prepared_video_frame_ref_at_pts(pts, &prepared)
                        .unwrap();
                } else {
                    encoder
                        .push_prepared_video_frame_at_pts(pts, prepared)
                        .unwrap();
                }
            }
            assert_eq!(encoder.finish().unwrap().encoded_frames, 3);
            assert_eq!(decoded_video_frame_count(&path), (3, 16, 16));
        }
    }

    #[test]
    fn coalesced_observations_still_bound_the_exclusive_endpoint() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("invalid-end.mp4");
        let mut encoder =
            StreamingEncoder::create(encoder_config(path.clone(), ExportFormat::Mp4)).unwrap();
        encoder.set_frame_reuse(VideoFrameReuse::Coalesce);
        encoder
            .push_rgba_frame_at_pts(0, &[80; 16 * 16 * 4])
            .unwrap();
        encoder
            .push_rgba_frame_at_pts(7, &[80; 16 * 16 * 4])
            .unwrap();
        for pts in [0, 5] {
            assert!(matches!(
                encoder.push_rgba_frame_at_pts(pts, &[120; 16 * 16 * 4]),
                Err(RecordingExportError::InvalidConfig(_))
            ));
        }
        let prepared = ffmpeg::frame::Video::new(encoder.input_pixel_format(), 16, 16);
        assert!(matches!(
            encoder.push_prepared_video_frame_at_pts(0, prepared),
            Err(RecordingExportError::InvalidConfig(_))
        ));
        assert!(matches!(
            encoder.finish_at_pts(7),
            Err(RecordingExportError::InvalidConfig(_))
        ));
        assert!(!path.exists());
    }

    #[test]
    fn proven_repeats_match_explicit_images_and_keep_the_requested_timestamps() {
        let directory = tempfile::tempdir().unwrap();
        for format in [
            ExportFormat::Mp4,
            ExportFormat::Gif,
            ExportFormat::Apng,
            ExportFormat::Webp,
        ] {
            for keep_pts in [false, true] {
                for prepared in [false, true] {
                    let mut outputs = Vec::new();
                    for repeat in [false, true] {
                        let path = directory.path().join(format!(
                            "{format:?}-{keep_pts}-{prepared}-{repeat}.{}",
                            format.file_extension()
                        ));
                        let mut encoder =
                            StreamingEncoder::create(encoder_config(path.clone(), format)).unwrap();
                        encoder.set_frame_reuse(if keep_pts {
                            VideoFrameReuse::ReuseConversion
                        } else {
                            VideoFrameReuse::Coalesce
                        });
                        let mut rgba =
                            ffmpeg::frame::Video::new(ffmpeg::format::Pixel::RGBA, 16, 16);
                        for pts in 0..12 {
                            let changed = [0, 3, 7].contains(&pts);
                            if repeat && !changed {
                                encoder.repeat_video_frame_at_pts(pts, keep_pts).unwrap();
                            } else {
                                let color = if pts < 3 {
                                    [80, 20, 40, 255]
                                } else if pts < 7 {
                                    [20, 120, 40, 255]
                                } else {
                                    [20, 40, 160, 255]
                                };
                                let pixels = color.repeat(16 * 16);
                                if prepared {
                                    if changed || keep_pts {
                                        copy_rgba_into_frame(&mut rgba, &pixels).unwrap();
                                        let frame =
                                            encoder.prepare_rgba_video_frame(&rgba).unwrap();
                                        encoder
                                            .push_prepared_video_frame_at_pts(pts, frame)
                                            .unwrap();
                                    }
                                } else {
                                    encoder.push_rgba_frame_at_pts(pts, &pixels).unwrap();
                                }
                            }
                        }
                        let report = encoder.finish_at_pts(12).unwrap();
                        assert_eq!(report.encoded_frames, if keep_pts { 12 } else { 3 });
                        outputs.push(fs::read(path).unwrap());
                    }
                    assert_eq!(
                        outputs[0], outputs[1],
                        "{format:?}, keep_pts={keep_pts}, prepared={prepared}"
                    );
                }
            }
        }
    }

    #[test]
    fn unchanged_observations_validate_order_and_exclusive_endpoint() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("invalid-repeat.mp4");
        let mut encoder =
            StreamingEncoder::create(encoder_config(path.clone(), ExportFormat::Mp4)).unwrap();
        assert!(encoder.observe_unchanged_video_frame_at_pts(0).is_err());
        encoder
            .push_rgba_frame_at_pts(0, &[80; 16 * 16 * 4])
            .unwrap();
        encoder.observe_unchanged_video_frame_at_pts(7).unwrap();
        for pts in [0, 5, 7, u64::MAX] {
            assert!(encoder.observe_unchanged_video_frame_at_pts(pts).is_err());
        }
        assert!(encoder.finish_at_pts(7).is_err());
        assert!(!path.exists());
    }

    #[test]
    fn coalesced_gif_holds_split_before_the_delay_limit() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("long-hold.gif");
        let mut encoder =
            StreamingEncoder::create(encoder_config(path.clone(), ExportFormat::Gif)).unwrap();
        encoder.set_frame_reuse(VideoFrameReuse::Coalesce);
        for pts in 0..6601 {
            if pts % 2 == 0 {
                encoder
                    .push_rgba_frame_at_pts(pts, &[80; 16 * 16 * 4])
                    .unwrap();
            } else {
                encoder.repeat_video_frame_at_pts(pts, false).unwrap();
            }
        }
        let report = encoder.finish().unwrap();
        assert_eq!(report.encoded_frames, 2);
        let mut options = gif::DecodeOptions::new();
        options.set_color_output(gif::ColorOutput::RGBA);
        let mut reader = options
            .read_info(std::fs::File::open(path).unwrap())
            .unwrap();
        let mut delays = Vec::new();
        while let Some(frame) = reader.read_next_frame().unwrap() {
            delays.push(frame.delay);
        }
        assert_eq!(
            delays.iter().map(|&delay| u64::from(delay)).sum::<u64>(),
            66_010
        );
        assert!(delays.iter().all(|&delay| delay > 0));
    }

    #[test]
    fn webp_preparation_preserves_color_and_alpha_in_packed_bgra() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("packed.webp");
        let mut encoder =
            StreamingEncoder::create(encoder_config(path, ExportFormat::Webp)).unwrap();
        assert_eq!(encoder.input_pixel_format(), ffmpeg::format::Pixel::BGRA);
        let mut rgba = ffmpeg::frame::Video::new(ffmpeg::format::Pixel::RGBA, 16, 16);
        let pair = [15, 75, 37, 127, 149, 11, 197, 255];
        copy_rgba_into_frame(&mut rgba, &pair.repeat(16 * 8)).unwrap();
        let prepared = encoder.prepare_rgba_video_frame(&rgba).unwrap();
        let pixels = validate_cpu_video_frame(&prepared).unwrap();
        let expected = [37, 75, 15, 127, 197, 11, 149, 255].repeat(8);
        for y in 0..16 {
            assert_eq!(pixels.row(0, y), expected);
        }
    }

    #[test]
    fn webp_tracks_only_one_packet_through_variable_delays() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("packet.webp");
        let mut config = encoder_config(path.clone(), ExportFormat::Webp);
        config.fps = 10;
        let mut encoder = StreamingEncoder::create(config).unwrap();
        for pts in [0, 1, 5, 7, 10] {
            encoder
                .push_rgba_frame_at_pts(pts, &[20 + pts as u8 * 20, 80, 100, 255].repeat(16 * 16))
                .unwrap();
            assert!(encoder.pending_timed_durations.len() <= 1);
        }
        let report = encoder.finish_at_pts(15).unwrap();
        assert_eq!(report.video_packets, 1);
        let delays: Vec<_> = fs::read(path)
            .unwrap()
            .windows(24)
            .filter(|chunk| &chunk[..4] == b"ANMF")
            .map(|chunk| u32::from_le_bytes([chunk[20], chunk[21], chunk[22], 0]))
            .collect();
        assert_eq!(delays, [100, 400, 200, 300, 500]);
    }

    #[test]
    fn coalesced_webp_holds_split_before_the_timestamp_gap_limit() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("long-hold.webp");
        let mut config = encoder_config(path.clone(), ExportFormat::Webp);
        config.fps = 1;
        let mut encoder = StreamingEncoder::create(config).unwrap();
        encoder.set_frame_reuse(VideoFrameReuse::Coalesce);
        for pts in 0..16_781 {
            if pts % 2 == 0 {
                encoder
                    .push_rgba_frame_at_pts(pts, &[80; 16 * 16 * 4])
                    .unwrap();
            } else {
                encoder.repeat_video_frame_at_pts(pts, false).unwrap();
            }
        }
        let report = encoder.finish().unwrap();
        assert_eq!(report.encoded_frames, 2);
        let bytes = fs::read(path).unwrap();
        let delays: Vec<_> = bytes
            .windows(24)
            .filter(|chunk| &chunk[..4] == b"ANMF")
            .map(|chunk| u32::from_le_bytes([chunk[20], chunk[21], chunk[22], 0]))
            .collect();
        assert!(delays.len() >= 2);
        assert!(delays.iter().all(|&delay| delay > 0));
        assert_eq!(
            delays.iter().map(|&delay| u64::from(delay)).sum::<u64>(),
            16_781_000
        );
    }

    fn animation_duration_seconds(path: &Path, format: ExportFormat) -> f64 {
        match format {
            ExportFormat::Gif => {
                let mut reader = gif::DecodeOptions::new()
                    .read_info(std::fs::File::open(path).unwrap())
                    .unwrap();
                let mut centiseconds = 0u64;
                while let Some(frame) = reader.read_next_frame().unwrap() {
                    assert!(frame.delay > 0);
                    centiseconds += u64::from(frame.delay);
                }
                centiseconds as f64 / 100.0
            }
            ExportFormat::Webp => fs::read(path)
                .unwrap()
                .windows(24)
                .filter(|chunk| &chunk[..4] == b"ANMF")
                .map(|chunk| {
                    let milliseconds = u32::from_le_bytes([chunk[20], chunk[21], chunk[22], 0]);
                    assert!(milliseconds > 0);
                    f64::from(milliseconds) / 1000.0
                })
                .sum(),
            ExportFormat::Apng => fs::read(path)
                .unwrap()
                .windows(34)
                .filter(|chunk| &chunk[4..8] == b"fcTL")
                .map(|chunk| {
                    let numerator = u16::from_be_bytes(chunk[28..30].try_into().unwrap());
                    let denominator = u16::from_be_bytes(chunk[30..32].try_into().unwrap());
                    assert!(numerator > 0);
                    f64::from(numerator)
                        / f64::from(if denominator == 0 { 100 } else { denominator })
                })
                .sum(),
            _ => unreachable!(),
        }
    }

    #[test]
    fn delayed_first_animation_picture_holds_until_the_second_timestamp() {
        let directory = tempfile::tempdir().unwrap();
        for format in [ExportFormat::Gif, ExportFormat::Apng, ExportFormat::Webp] {
            let path = directory
                .path()
                .join(format!("late.{}", format.file_extension()));
            let config = encoder_config(path.clone(), format);
            let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
            // A screen can take two slots to supply its first frame. Replacement
            // at that same timestamp must still be possible before submission.
            for (pts, red) in [(2, 10), (2, 80), (4, 160), (8, 240)] {
                encoder
                    .push_rgba_frame_at_pts(pts, &[red, 32, 32, 255].repeat(16 * 16))
                    .unwrap();
            }
            let report = encoder.finish_at_duration_ms(1100).unwrap();
            assert_eq!(report.encoded_frames, 3);
            let clip = crate::clip::ClipSource::open(&path, config).unwrap();
            assert_eq!(clip.frame_count(), 3);
            assert_eq!(
                [0, 1, 2, 3].map(|i| clip.boundary(i)),
                [0, 400_000, 800_000, 1_100_000],
                "{format:?}"
            );
        }
    }

    #[test]
    fn static_animation_holds_preserve_duration_across_sparse_observations_and_finish() {
        let directory = tempfile::tempdir().unwrap();
        for (format, fps, limit) in [
            (ExportFormat::Gif, 10, 6553),
            (ExportFormat::Gif, 30, 19_660),
            (ExportFormat::Webp, 1, 16_777),
            (ExportFormat::Apng, 10, 655_350),
        ] {
            for prepared in [false, true] {
                for observation in [false, true] {
                    for endpoint in [limit * 2, limit * 2 + 17] {
                        let path = directory.path().join(format!(
                            "static-{format:?}-{fps}-{prepared}-{observation}-{endpoint}.{}",
                            format.file_extension()
                        ));
                        let mut config = encoder_config(path.clone(), format);
                        config.fps = fps;
                        let mut encoder = StreamingEncoder::create(config).unwrap();
                        let pixels = [80, 80, 80, 255].repeat(16 * 16);
                        if prepared {
                            let mut rgba =
                                ffmpeg::frame::Video::new(ffmpeg::format::Pixel::RGBA, 16, 16);
                            copy_rgba_into_frame(&mut rgba, &pixels).unwrap();
                            let frame = encoder.prepare_rgba_video_frame(&rgba).unwrap();
                            encoder.push_prepared_video_frame_at_pts(0, frame).unwrap();
                        } else {
                            encoder.push_rgba_frame_at_pts(0, &pixels).unwrap();
                        }
                        if observation {
                            encoder
                                .observe_unchanged_video_frame_at_pts(endpoint - 1)
                                .unwrap();
                        }
                        let report = encoder.finish_at_pts(endpoint).unwrap();
                        assert_eq!(report.encoded_frames, endpoint.div_ceil(limit));
                        let duration = animation_duration_seconds(&path, format);
                        let expected = endpoint as f64 / f64::from(fps);
                        assert!(
                            (duration - expected).abs() <= 0.011,
                            "{format:?}, prepared={prepared}, observation={observation}: {duration} != {expected}"
                        );
                    }
                }
            }
        }
    }

    #[test]
    fn static_animation_holds_end_at_the_next_changed_image() {
        let directory = tempfile::tempdir().unwrap();
        for (format, fps, limit) in [
            (ExportFormat::Gif, 10, 6553),
            (ExportFormat::Webp, 1, 16_777),
            (ExportFormat::Apng, 10, 655_350),
        ] {
            for prepared in [false, true] {
                let path = directory.path().join(format!(
                    "changed-{format:?}-{prepared}.{}",
                    format.file_extension()
                ));
                let mut config = encoder_config(path.clone(), format);
                config.fps = fps;
                let mut encoder = StreamingEncoder::create(config).unwrap();
                let changed_pts = limit * 2 + 17;
                for (pts, value) in [(0, 80), (changed_pts, 160)] {
                    let pixels = [value, value, value, 255].repeat(16 * 16);
                    if prepared {
                        let mut rgba =
                            ffmpeg::frame::Video::new(ffmpeg::format::Pixel::RGBA, 16, 16);
                        copy_rgba_into_frame(&mut rgba, &pixels).unwrap();
                        let frame = encoder.prepare_rgba_video_frame(&rgba).unwrap();
                        encoder
                            .push_prepared_video_frame_at_pts(pts, frame)
                            .unwrap();
                    } else {
                        encoder.push_rgba_frame_at_pts(pts, &pixels).unwrap();
                    }
                }
                let report = encoder.finish_at_pts(changed_pts + 1).unwrap();
                assert_eq!(report.encoded_frames, 4);
                let duration = animation_duration_seconds(&path, format);
                let expected = (changed_pts + 1) as f64 / f64::from(fps);
                assert!(
                    (duration - expected).abs() <= 0.011,
                    "{format:?}: {duration} != {expected}"
                );
            }
        }
    }

    #[test]
    fn static_animation_holds_keep_the_exact_stop_time_after_splitting() {
        let directory = tempfile::tempdir().unwrap();
        for (format, fps, limit) in [
            (ExportFormat::Gif, 30, 19_660),
            (ExportFormat::Webp, 1, 16_777),
            (ExportFormat::Apng, 10, 655_350),
        ] {
            let path = directory
                .path()
                .join(format!("stop.{}", format.file_extension()));
            let mut config = encoder_config(path.clone(), format);
            config.fps = fps;
            let mut encoder = StreamingEncoder::create(config).unwrap();
            encoder
                .push_rgba_frame_at_pts(0, &[80; 16 * 16 * 4])
                .unwrap();
            let duration_ms = (limit * 2 + 17) * 1000 / u64::from(fps) + 37;
            encoder.finish_at_duration_ms(duration_ms).unwrap();
            let duration = animation_duration_seconds(&path, format);
            let expected = duration_ms as f64 / 1000.0;
            assert!(
                (duration - expected).abs() <= 0.011,
                "{format:?}: {duration} != {expected}"
            );
        }
    }

    #[test]
    fn owned_submission_recycles_only_released_pixels_and_matches_borrowed_packets() {
        let directory = tempfile::tempdir().unwrap();
        let mut packets = Vec::new();
        for owned in [false, true] {
            let path = directory.path().join(format!("owned-{owned}.mp4"));
            let mut encoder =
                StreamingEncoder::create(encoder_config(path.clone(), ExportFormat::Mp4)).unwrap();
            let mut storage = RasterBuffer::zeroed(16 * 16 * 4);
            let mut pointers = Vec::new();
            for index in 0..12 {
                storage.resize(16 * 16 * 4, 0);
                // Reserve SIMD tail room before checking pointer identity. First-use
                // growth is permitted; adequately sized storage must recycle in place.
                storage
                    .try_reserve(ffmpeg::ffi::AV_INPUT_BUFFER_PADDING_SIZE as usize)
                    .unwrap();
                storage.fill((index * 17) as u8);
                if owned {
                    pointers.push(storage.as_ptr());
                    storage = encoder
                        .push_raster_rgba_frame_at_pts(index, storage)
                        .unwrap();
                    if index > 0 {
                        assert_eq!(storage.as_ptr(), pointers[index as usize - 1]);
                        assert_eq!(storage, vec![((index - 1) * 17) as u8; 16 * 16 * 4]);
                    }
                    // Poison the returned allocation while encoded frames remain referenced.
                    storage.fill(255);
                } else {
                    encoder.push_rgba_frame_at_pts(index, &storage).unwrap();
                }
            }
            assert_eq!(encoder.finish_at_pts(15).unwrap().encoded_frames, 12);
            assert_eq!(decoded_video_frame_count(&path).0, 12);
            let mut input = ffmpeg::format::input(&path).unwrap();
            packets.push(
                input
                    .packets()
                    .map(|(_, p)| (p.pts(), p.duration(), p.data().unwrap().to_vec()))
                    .collect::<Vec<_>>(),
            );
        }
        assert_eq!(packets[0], packets[1]);
    }

    #[test]
    fn mapped_submission_recycles_page_storage_after_conversion() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("mapped.mp4");
        let mut config = encoder_config(path.clone(), ExportFormat::Mp4);
        config.width = 1024;
        config.height = 256;
        let mut encoder = StreamingEncoder::create(config).unwrap();
        let mut first = RasterBuffer::zeroed(1024 * 256 * 4);
        first.fill(0x5a);
        let pointer = first.as_ptr();
        assert!(
            encoder
                .push_raster_rgba_frame_at_pts(0, first)
                .unwrap()
                .is_empty()
        );
        let second = RasterBuffer::zeroed(1024 * 256 * 4);
        let returned = encoder.push_raster_rgba_frame_at_pts(1, second).unwrap();
        assert_eq!(
            returned.as_ptr(),
            pointer,
            "SIMD padding must not copy the full raster"
        );
        assert!(returned.iter().all(|&byte| byte == 0x5a));
        #[cfg(any(windows, target_os = "macos", target_os = "linux"))]
        assert!(returned.is_page_backed());
        assert_eq!(encoder.finish_at_pts(2).unwrap().encoded_frames, 2);
        assert_eq!(decoded_video_frame_count(&path).0, 2);
    }

    #[test]
    fn invalid_media_endpoint_cancels_staging_without_publishing() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("invalid-end.mp4");
        let mut encoder =
            StreamingEncoder::create(encoder_config(path.clone(), ExportFormat::Mp4)).unwrap();
        encoder
            .push_raster_rgba_frame_at_pts(3, vec![80; 16 * 16 * 4].into())
            .unwrap();
        assert!(encoder.finish_at_pts(3).is_err());
        assert!(!path.exists());
        assert_eq!(std::fs::read_dir(directory.path()).unwrap().count(), 0);
    }

    #[test]
    fn reordered_packets_keep_the_duration_of_their_own_image() {
        let mut pending = VideoPacketDurations::default();
        for entry in [(0, 3), (3, 3), (6, 6)] {
            pending.push_back(entry);
        }
        for (pts, duration) in [(0, 3), (6, 6), (3, 3)] {
            let mut packet = ffmpeg::Packet::empty();
            packet.set_pts(Some(pts));
            assert!(pending.apply(&mut packet, false));
            assert_eq!(packet.duration(), duration);
            assert!(!pending.apply(&mut packet, false), "duplicate PTS");
        }
        assert!(pending.is_empty());
    }

    #[test]
    fn offline_mp4_rejects_missing_picture_before_publication() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("missing.mp4");
        let mut encoder =
            StreamingEncoder::builder(encoder_config(path.clone(), ExportFormat::Mp4))
                .offline_output()
                .create()
                .unwrap();
        encoder
            .push_rgba_frame_at_pts(0, &[80; 16 * 16 * 4])
            .unwrap();
        encoder.pending_timed_durations.push_back((1, 1));
        assert!(matches!(
            encoder.finish_at_pts(2),
            Err(RecordingExportError::Encode(_))
        ));
        assert!(!path.exists());
    }

    #[test]
    fn video_mux_diagnostics_preserve_native_and_submitted_packet_timing() {
        let mut packet = ffmpeg::Packet::empty();
        packet.set_pts(Some(12));
        packet.set_dts(Some(11));
        packet.set_duration(2);
        let native = VideoPacketTiming::from(&packet);
        packet.rescale_ts((1, 30), (1, 15360));
        let mux = VideoPacketTiming::from(&packet);
        let report = StreamingEncoderReport {
            video_encoder: "libx264".into(),
            requested_video_encoder: "h264_amf".into(),
            pixel_format: "YUV420P".into(),
            hardware_fallback: true,
            encoded_frames: 20,
            video_packets: 19,
            coalesced_frames: 100,
            ..Default::default()
        };
        // The native packet is consumed during muxing. The diagnostic must use
        // the snapshots rather than reading the now-unreferenced packet.
        drop(packet);
        let message = video_mux_failure_message(
            &report,
            ExportFormat::Mp4,
            (1920, 1080),
            30,
            (1, 30).into(),
            (1, 15360).into(),
            native,
            mux,
            Some(6000),
            true,
            ffmpeg::Error::from(-22),
        );
        for expected in [
            "code=-22",
            "encoder=libx264",
            "requested_encoder=h264_amf",
            "hardware=false",
            "hardware_fallback=true",
            "format=Mp4",
            "width=1920; height=1080; fps=30",
            "pixel_format=YUV420P",
            "encoder_time_base=1/30; stream_time_base=1/15360",
            "native_pts=Some(12); native_dts=Some(11); native_duration=2",
            "pts=Some(6144); dts=Some(5632); duration=1024; previous_dts=Some(6000)",
            "flushing=true; encoded_frames=20; video_packets=19; coalesced_frames=100",
        ] {
            assert!(message.contains(expected), "missing {expected}: {message}");
        }
        let absent = VideoPacketTiming {
            pts: None,
            dts: None,
            duration: 0,
        };
        let message = video_mux_failure_message(
            &report,
            ExportFormat::Mp4,
            (1920, 1080),
            30,
            (1, 30).into(),
            (1, 15360).into(),
            absent,
            absent,
            None,
            false,
            ffmpeg::Error::from(-22),
        );
        assert!(message.contains("pts=None; dts=None; duration=0; previous_dts=None"));
    }

    #[cfg(windows)]
    #[test]
    fn video_mux_failure_logs_packet_before_native_unref() {
        use std::ffi::{CStr, c_char, c_void};
        thread_local! {
            static MESSAGE: std::cell::RefCell<Option<String>> = const { std::cell::RefCell::new(None) };
        }
        unsafe extern "C" fn capture(
            context: *mut c_void,
            level: i32,
            format: *const c_char,
            arguments: *mut c_char,
        ) {
            let mut line = [0_i8; 4096];
            let mut prefix = 1;
            // SAFETY: Windows va_list is a by-value pointer, so each callee
            // consumes its own cursor. Keep the default logger for other tests.
            unsafe {
                ffmpeg::ffi::av_log_format_line2(
                    context,
                    level,
                    format,
                    arguments,
                    line.as_mut_ptr(),
                    line.len() as i32,
                    &mut prefix,
                );
                ffmpeg::ffi::av_log_default_callback(context, level, format, arguments);
            }
            // SAFETY: av_log_format_line2 NUL-terminates the bounded buffer.
            let message = unsafe { CStr::from_ptr(line.as_ptr()) }.to_string_lossy();
            if message.starts_with("recording.video_packet_mux_failed:") {
                MESSAGE.with(|slot| *slot.borrow_mut() = Some(message.into_owned()));
            }
        }
        struct Restore;
        impl Drop for Restore {
            fn drop(&mut self) {
                // SAFETY: Restore the process-default callback after this probe.
                unsafe {
                    ffmpeg::ffi::av_log_set_callback(Some(ffmpeg::ffi::av_log_default_callback))
                };
            }
        }
        let directory = tempfile::tempdir().unwrap();
        let mut config = encoder_config(directory.path().join("bad-clock.mp4"), ExportFormat::Mp4);
        config.video.speed = snow_recording_model::VideoEncodingSpeed::UltraFast;
        let mut encoder = StreamingEncoder::create(config).unwrap();
        // Collapse distinct input timestamps into the same submitted mux tick.
        // This triggers real muxer validation without capture or a GPU.
        encoder.stream_time_base = (1, 1).into();
        // SAFETY: The callback has process-static code and thread-local storage.
        unsafe { ffmpeg::ffi::av_log_set_callback(Some(capture)) };
        let _restore = Restore;
        let result = (|| {
            for pts in 10..13 {
                encoder.push_rgba_frame_at_pts(pts, &[80 + (pts - 10) as u8 * 20; 16 * 16 * 4])?;
            }
            encoder.finish_at_pts(13)
        })();
        let error = result.unwrap_err().to_string();
        assert_eq!(error, "encode error: video packet mux: Invalid argument");
        let message = MESSAGE
            .with(|slot| slot.borrow_mut().take())
            .expect("mux diagnostic emitted");
        for expected in [
            "code=-22",
            "encoder=libx264",
            "stream_time_base=1/1",
            "pts=Some(1)",
            "dts=Some(1)",
            "previous_dts=Some(1)",
        ] {
            assert!(message.contains(expected), "missing {expected}: {message}");
        }
    }

    #[test]
    fn short_h265_clips_have_valid_decode_timestamps_and_exact_duration() {
        use ffmpeg::Rescale;
        let directory = tempfile::tempdir().unwrap();
        for frame_count in [1, 2] {
            let path = directory.path().join(format!("short-{frame_count}.mp4"));
            let mut config = encoder_config(path.clone(), ExportFormat::Mp4);
            config.codec = VideoCodec::H265;
            config.video = VideoEncodeConfig::default();
            let mut encoder = StreamingEncoder::create(config).unwrap();
            for index in 0..frame_count {
                encoder
                    .push_rgba_frame_at_pts(index * 3, &vec![80 + index as u8 * 40; 16 * 16 * 4])
                    .unwrap();
            }
            encoder.finish_at_duration_ms(701).unwrap();
            assert_eq!(decoded_video_frame_count(&path).0, frame_count as usize);
            let mut input = ffmpeg::format::input(&path).unwrap();
            let stream = input.streams().best(ffmpeg::media::Type::Video).unwrap();
            let end = 701i64.rescale(ffmpeg::Rational(1, 1000), stream.time_base());
            let mut previous = None;
            let mut actual_end = 0;
            for (_, packet) in input.packets() {
                let (pts, dts) = (packet.pts().unwrap(), packet.dts().unwrap());
                assert!(dts <= pts);
                assert!(previous.is_none_or(|at| at < dts));
                previous = Some(dts);
                actual_end = actual_end.max(pts + packet.duration());
            }
            assert_eq!(actual_end, end);
        }
    }

    #[test]
    fn h265_reordered_static_final_frame_reaches_stop_boundary() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("h265-timing.mp4");
        let mut config = encoder_config(path.clone(), ExportFormat::Mp4);
        config.codec = VideoCodec::H265;
        config.width = 64;
        config.height = 64;
        config.encode_threads = 1;
        let mut encoder = StreamingEncoder::create(config).unwrap();
        for (pts, value) in [(0, 60), (3, 120), (6, 180)] {
            encoder
                .push_raster_rgba_frame_at_pts(pts, vec![value; 64 * 64 * 4].into())
                .unwrap();
        }
        assert_eq!(encoder.finish_at_pts(12).unwrap().encoded_frames, 3);
        assert_eq!(decoded_video_frame_count(&path).0, 3);
        let mut input = ffmpeg::format::input(&path).unwrap();
        let stream = input.streams().best(ffmpeg::media::Type::Video).unwrap();
        let time_base = stream.time_base();
        let endpoint = input
            .packets()
            .map(|(_, p)| p.pts().unwrap() + p.duration())
            .max()
            .unwrap();
        let seconds =
            endpoint as f64 * f64::from(time_base.numerator()) / f64::from(time_base.denominator());
        assert!((seconds - 1.2).abs() < 0.001, "{seconds}");
        if let Some(directory) = std::env::var_os("SNOW_RECORDING_TEST_ARTIFACTS") {
            std::fs::create_dir_all(&directory).unwrap();
            std::fs::copy(&path, Path::new(&directory).join("h265-timing.mp4")).unwrap();
        }
    }

    #[test]
    fn failed_audio_initialization_after_video_open_removes_staging() {
        for hardware in [false, true] {
            let directory = tempfile::tempdir().unwrap();
            let path = directory.path().join("partial-initialization.mp4");
            let mut config = encoder_config(path.clone(), ExportFormat::Mp4);
            config.width = 640;
            config.height = 360;
            config.execution_mode = config.format.encoder_mode(hardware);
            // Reaches resampler initialization after opening video and adding its
            // stream. FFmpeg cannot represent this input rate as a positive int.
            config.audio = vec![StreamingAudioConfig {
                sample_rate_hz: u32::MAX,
                channels: 2,
                bitrate_kbps: 160,
                ..Default::default()
            }];
            assert!(StreamingEncoder::create(config).is_err());
            assert!(!path.exists());
            assert_eq!(std::fs::read_dir(directory.path()).unwrap().count(), 0);
        }
    }

    #[test]
    fn reencoding_boosts_only_the_first_pass_and_caps_quality() {
        for (quality, expected) in [
            (0, 10),
            (42, 52),
            (80, 90),
            (90, 100),
            (99, 100),
            (100, 100),
        ] {
            assert_eq!(reencode_source_quality(quality), expected);
        }
        let directory = tempfile::tempdir().unwrap();
        let mut config = encoder_config(directory.path().join("source.mp4"), ExportFormat::Mp4);
        (config.width, config.height, config.fps) = (640, 360, 30);
        let builder = StreamingEncoder::builder(config.clone()).software_only();
        let export = builder
            .clone()
            .offline_output_with_preset(Some(VideoEncodingSpeed::Medium));
        let original = crate::presets::OriginalVideo {
            encoder: None,
            export_preset: None,
            export_base: None,
            bit_rate: 10_000_000,
            srgb: false,
            display_matrix: None,
        };
        let budget = original.compact_encoding(&config, original.bit_rate);
        let ceiling = smart_quality_bitrate_bps(
            config.width,
            config.height,
            config.fps,
            &config.video,
            false,
        );
        for (pass, quality, max_rate) in [
            (builder.clone(), 80, 0),
            (builder.offline_output(), 80, 0),
            (export.clone(), 80, 0),
            (export.source_encoding(Some(budget)), 80, ceiling as i64),
        ] {
            let encoder = pass.create().unwrap();
            let context = unsafe { &*encoder.encoder.ffmpeg().unwrap().as_ptr() };
            assert_eq!(context.rc_max_rate, max_rate);
            let mut crf = 0.0;
            assert!(
                unsafe {
                    ffmpeg::ffi::av_opt_get_double(context.priv_data, c"crf".as_ptr(), 0, &mut crf)
                } >= 0
            );
            assert_eq!(
                crf,
                f64::from(crate::video_quality::quality_to_h264_crf(quality))
            );
        }
        config.video.quality = 101;
        assert!(StreamingEncoder::builder(config).create().is_err());
    }

    #[test]
    fn x265_threads_are_bounded_for_software_and_hardware_fallback() -> anyhow::Result<()> {
        let directory = tempfile::tempdir()?;
        let automatic = crate::codec::auto_thread_count_from_physical_cores().min(16);
        for (requested, fallback, expected) in [
            (0, None, automatic),
            (1, None, 1),
            (17, None, 16),
            (2, Some(1), 1),
            (2, Some(24), 16),
        ] {
            let mut config = encoder_config(directory.path().join("source.mp4"), ExportFormat::Mp4);
            config.codec = VideoCodec::H265;
            config.encode_threads = requested;
            if fallback.is_some() {
                config.execution_mode = ExportExecutionMode::HardwarePreferred;
            }
            let mut builder = StreamingEncoder::builder(config);
            if let Some(threads) = fallback {
                builder = builder.software_fallback_threads(threads);
                builder.force_hardware_failure = true;
            }
            let mut encoder = builder.create()?;
            assert_eq!(encoder.opened_video_encoder(), ("libx265", false));
            assert_eq!(encoder.report.effective_encode_threads, expected);
            encoder.push_rgba_frame_at_pts(0, &[128; 16 * 16 * 4])?;
            encoder.finish_at_pts(1)?;
        }
        Ok(())
    }

    #[test]
    fn hevc_hardware_failure_preserves_codec_quality_audio_and_cleanup() {
        for purpose in [
            VideoEncoderPurpose::LiveOutput,
            VideoEncoderPurpose::OfflineOutput,
        ] {
            let directory = tempfile::tempdir().unwrap();
            let path = directory.path().join("hevc-fallback.mp4");
            let mut config = encoder_config(path.clone(), ExportFormat::Mp4);
            config.codec = VideoCodec::H265;
            config.width = 64;
            config.height = 64;
            config.video.quality = 65;
            config.video.speed = VideoEncodingSpeed::Medium;
            config.execution_mode = ExportExecutionMode::HardwarePreferred;
            config.audio = vec![StreamingAudioConfig::default()];
            let expected = config.video;
            let budget = smart_quality_bitrate_bps(
                config.width,
                config.height,
                config.fps,
                &expected,
                false,
            );
            let builder = StreamingEncoder::builder(config).software_fallback_threads(2);
            let mut builder = match purpose {
                VideoEncoderPurpose::LiveOutput => builder,
                VideoEncoderPurpose::OfflineOutput => builder.offline_output(),
            };
            builder.force_hardware_failure = true;
            let mut encoder = builder.create().unwrap();
            assert_eq!(encoder.opened_video_encoder(), ("libx265", false));
            assert_eq!(encoder.report.effective_encode_threads, 2);
            assert!(
                encoder
                    .applied_preset
                    .as_ref()
                    .unwrap()
                    .matches_tier(expected.speed)
            );
            let context = unsafe { &*encoder.encoder.ffmpeg().unwrap().as_ptr() };
            assert_eq!(context.bit_rate, budget as i64);
            let mut crf = 0.0;
            assert!(
                unsafe {
                    ffmpeg::ffi::av_opt_get_double(context.priv_data, c"crf".as_ptr(), 0, &mut crf)
                } >= 0
            );
            assert_eq!(
                crf,
                f64::from(crate::video_quality::quality_to_h264_crf(expected.quality))
            );
            for (pts, value) in [(0, 40), (3, 90), (6, 150)] {
                encoder
                    .push_rgba_frame_at_pts(pts, &vec![value; 64 * 64 * 4])
                    .unwrap();
            }
            encoder
                .push_audio_pcm_i16(0, &vec![300; 48_000 * 2])
                .unwrap();
            let report = encoder.finish_at_duration_ms(1000).unwrap();
            assert!(report.hardware_fallback);
            assert_eq!(report.video_encoder, "libx265");
            let input = ffmpeg::format::input(&path).unwrap();
            assert_eq!(input.nb_streams(), 2);
            let stream = input.streams().best(ffmpeg::media::Type::Video).unwrap();
            assert_eq!(stream.parameters().id(), ffmpeg::codec::Id::HEVC);
            assert_eq!(
                unsafe { (*stream.parameters().as_ptr()).codec_tag },
                u32::from_le_bytes(*b"hvc1")
            );
            assert_eq!(input.duration(), 1_000_000);
            assert_eq!(decoded_video_frame_count(&path), (3, 64, 64));
            drop(input);
            assert_eq!(fs::read_dir(directory.path()).unwrap().count(), 1);
        }
    }

    #[test]
    fn hevc_hardware_only_failure_never_falls_back_or_publishes() {
        let directory = tempfile::tempdir().unwrap();
        let mut config = encoder_config(directory.path().join("hevc.mp4"), ExportFormat::Mp4);
        config.codec = VideoCodec::H265;
        config.execution_mode = ExportExecutionMode::HardwareOnly;
        let mut builder = StreamingEncoder::builder(config);
        builder.force_hardware_failure = true;
        assert!(builder.create().is_err());
        assert_eq!(fs::read_dir(directory.path()).unwrap().count(), 0);
    }

    #[test]
    #[ignore = "requires a native HEVC hardware encoder; no screen capture or desktop required"]
    fn hevc_hardware_live_and_offline_sparse_round_trip() {
        for offline in [false, true] {
            for timestamps in [&[0][..], &[0, 7, 14, 21, 28], &[0, 1, 2, 45, 46, 47]] {
                let directory = tempfile::tempdir().unwrap();
                let path = directory.path().join("hevc-hardware.mp4");
                let mut config = encoder_config(path.clone(), ExportFormat::Mp4);
                config.codec = VideoCodec::H265;
                config.width = 640;
                config.height = 360;
                config.fps = 30;
                config.execution_mode = ExportExecutionMode::HardwareOnly;
                let builder = StreamingEncoder::builder(config);
                #[cfg(target_os = "macos")]
                let builder = builder
                    .native_input(snow_media::PixelFormat::Nv12)
                    .cpu_input();
                let mut encoder = if offline {
                    builder.offline_output()
                } else {
                    builder
                }
                .create()
                .unwrap();
                assert!(encoder.opened_video_encoder().1);
                for (index, &pts) in timestamps.iter().enumerate() {
                    encoder
                        .push_rgba_frame_at_pts(
                            pts as u64,
                            &[40 + index as u8 * 30, 80, 120, 255].repeat(640 * 360),
                        )
                        .unwrap();
                }
                let report = encoder.finish_at_pts(60).unwrap();
                assert!(report.used_hardware_video_encoder && !report.hardware_fallback);
                assert_eq!(
                    decoded_video_frame_count(&path),
                    (timestamps.len(), 640, 360)
                );
                assert_mp4_timeline(&path, 30, timestamps, 60);
                let media = ffmpeg::format::input(&path).unwrap();
                let stream = media.streams().best(ffmpeg::media::Type::Video).unwrap();
                assert_eq!(stream.parameters().id(), ffmpeg::codec::Id::HEVC);
                assert_eq!(
                    unsafe { (*stream.parameters().as_ptr()).codec_tag },
                    u32::from_le_bytes(*b"hvc1")
                );
            }
        }
    }

    #[test]
    fn software_execution_mode_never_silently_selects_hardware() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("software.mp4");
        let mut config = encoder_config(path, ExportFormat::Mp4);
        config.execution_mode = ExportExecutionMode::SoftwareOnly;
        let mut encoder = StreamingEncoder::create(config).unwrap();
        write_test_frames(&mut encoder);
        let report = encoder.finish().unwrap();
        assert_eq!(report.video_encoder, "libx264");
        assert!(!report.used_hardware_video_encoder);
    }

    #[test]
    fn forced_hardware_failure_exposes_opened_software_identity_and_keeps_explicit_threads() {
        let directory = tempfile::tempdir().unwrap();
        let mut config = encoder_config(directory.path().join("fallback.mp4"), ExportFormat::Mp4);
        config.execution_mode = ExportExecutionMode::HardwarePreferred;
        config.encode_threads = 2;
        // Skip hardware initialization itself, so this test needs no display/GPU.
        let mut builder = StreamingEncoder::builder(config);
        builder.force_hardware_failure = true;
        let mut encoder = builder.create().unwrap();
        assert_eq!(encoder.opened_video_encoder(), ("libx264", false));
        assert_eq!(encoder.report.effective_encode_threads, 2);
        assert!(encoder.report.hardware_fallback);
        write_test_frames(&mut encoder);
        let report = encoder.finish().unwrap();
        assert_eq!(report.video_encoder, "libx264");
        assert!(!report.used_hardware_video_encoder);
    }

    #[test]
    fn software_fallback_threads_are_selected_only_for_actual_software_fallback() {
        let directory = tempfile::tempdir().unwrap();
        for preferred in [false, true] {
            let mut config = encoder_config(
                directory.path().join(format!("policy-{preferred}.mp4")),
                ExportFormat::Mp4,
            );
            config.execution_mode = if preferred {
                ExportExecutionMode::HardwarePreferred
            } else {
                ExportExecutionMode::SoftwareOnly
            };
            config.encode_threads = 1;
            let mut builder = StreamingEncoder::builder(config).software_fallback_threads(4);
            // The private test setting skips hardware initialization itself;
            // no display or GPU is needed to exercise the failure path.
            builder.force_hardware_failure = true;
            let mut encoder = builder.create().unwrap();
            assert_eq!(encoder.opened_video_encoder(), ("libx264", false));
            assert_eq!(
                encoder.report.effective_encode_threads,
                if preferred { 4 } else { 1 }
            );
            write_test_frames(&mut encoder);
            encoder.finish().unwrap();
        }
    }
}
