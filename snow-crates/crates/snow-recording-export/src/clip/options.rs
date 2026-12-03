use super::ClipSource;
use crate::error::{RecordingExportError, Result};
use crate::{ExportExecutionMode, ExportFormat, StreamingAudioConfig, StreamingEncoderConfig};
use snow_recording_model::{
    AudioSampleTiming, PlaybackSpeed, RetimedFrameTiming, TrimRange, VideoCodec, VideoEncodeConfig,
};
use std::sync::Arc;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct ClipVolume(u32);

impl Default for ClipVolume {
    fn default() -> Self {
        Self(100)
    }
}

impl ClipVolume {
    pub fn from_percent(percent: u32) -> std::result::Result<Self, String> {
        if percent <= 200 {
            Ok(Self(percent))
        } else {
            Err("clip volume must be between 0 and 200 percent".into())
        }
    }

    pub(crate) fn apply(self, samples: &mut [i16]) {
        crate::editing::scale_samples_i16_in_place(samples, self.0 as f32 / 100.0);
    }
}

#[derive(Clone, Debug)]
pub struct ClipExportTarget {
    pub format: ExportFormat,
    pub maximum_size: (u32, u32),
    pub fps: u32,
    pub codec: VideoCodec,
    pub video: VideoEncodeConfig,
    pub hardware: bool,
    pub loop_images: bool,
    pub audio_bitrate_kbps: u16,
}

/// A missing target retains the recorded settings, including variable animation delays.
#[derive(Clone, Debug, Default)]
pub struct ClipExportOptions {
    pub target: Option<ClipExportTarget>,
    pub speed: PlaybackSpeed,
    pub volume: ClipVolume,
}

impl ClipExportTarget {
    pub(crate) fn apply(&self, source: &ClipSource) -> Result<StreamingEncoderConfig> {
        let mut config = source.config.clone();
        let (width, height) = source.canvas();
        if width == 0 && self.format != ExportFormat::M4a {
            return Err(RecordingExportError::InvalidConfig(
                "this recording has no video".into(),
            ));
        }
        config.format = self.format;
        config
            .output_path
            .set_extension(self.format.file_extension());
        (config.width, config.height) = crate::scaled_output_dimensions(
            width,
            height,
            Some(self.maximum_size.0),
            Some(self.maximum_size.1),
            self.format,
        );
        config.fps = if self.format == ExportFormat::M4a {
            0
        } else {
            self.fps
        };
        config.video = self.video;
        config.codec = self.codec;
        config.prefer_hardware_h264 = self.hardware;
        config.execution_mode = if self.hardware {
            ExportExecutionMode::HardwarePreferred
        } else {
            ExportExecutionMode::SoftwareOnly
        };
        config.loop_animated_images = self.loop_images;
        if self.format.is_animated_image() {
            config.audio.clear();
        } else {
            if self.format == ExportFormat::M4a && config.audio.is_empty() {
                config.audio.push(StreamingAudioConfig::default());
            }
            for track in &mut config.audio {
                track.bitrate_kbps =
                    crate::codec::effective_audio_bitrate_kbps(self.audio_bitrate_kbps);
            }
        }
        Ok(config)
    }
}

impl ClipExportOptions {
    /// One-shot query. Prepare a plan when the same selection will also be cached or exported.
    pub fn can_reuse_source(&self, source: &ClipSource, range: TrimRange) -> bool {
        ClipExportPlan::new(Arc::new(source.clone()), range, self)
            .is_ok_and(|plan| plan.reuses_source())
    }
}

/// A destination-independent snapshot. The editor can compare, publish or execute it
/// after capture settings change or the preview closes.
#[derive(Clone)]
pub struct ClipExportPlan {
    pub(crate) source: Arc<ClipSource>,
    pub(crate) config: StreamingEncoderConfig,
    pub(crate) range: TrimRange,
    pub(crate) speed: PlaybackSpeed,
    pub(crate) timing: RetimedFrameTiming,
    pub(crate) audio: AudioSampleTiming,
    pub(crate) volume: ClipVolume,
    pub(super) variable_delays: bool,
}

impl ClipExportPlan {
    pub fn new(
        source: Arc<ClipSource>,
        range: TrimRange,
        options: &ClipExportOptions,
    ) -> Result<Self> {
        let config = match &options.target {
            Some(target) => target.apply(&source)?,
            None => source.config.clone(),
        };
        Self::from_config(source, range, config, options)
    }

    pub(crate) fn from_config(
        source: Arc<ClipSource>,
        range: TrimRange,
        config: StreamingEncoderConfig,
        options: &ClipExportOptions,
    ) -> Result<Self> {
        let speed = options.speed;
        let variable_delays = options.target.is_none() && source.fixed_timeline.is_none();
        config
            .validate()
            .map_err(RecordingExportError::InvalidConfig)?;
        let timing = source.output_timing(range, speed)?;
        let volume = if source.config.audio.is_empty() || config.audio.is_empty() {
            ClipVolume::default()
        } else {
            options.volume
        };
        Ok(Self {
            source,
            config,
            range,
            speed,
            timing,
            audio: timing
                .audio_samples(48_000)
                .map_err(RecordingExportError::InvalidConfig)?,
            volume,
            variable_delays,
        })
    }

    pub fn reuses_source(&self) -> bool {
        self.source.metadata.is_none()
            && self.range.start_us == 0
            && self.range.end_us == self.source.duration_us
            && self.speed == PlaybackSpeed::default()
            && self.volume == ClipVolume::default()
            && (self.source.fixed_timeline.is_some() || self.variable_delays)
            && same_encoding(&self.config, &self.source.config)
    }

    pub fn same_output(&self, other: &Self) -> bool {
        Arc::ptr_eq(&self.source, &other.source)
            && self.range == other.range
            && self.speed == other.speed
            && self.volume == other.volume
            && self.variable_delays == other.variable_delays
            && same_encoding(&self.config, &other.config)
    }
}

// Compare the settings the selected media encoder consumes, including the resolved canvas
// and routed tracks. A destination and the original maximum-size preference are immaterial.
fn same_encoding(a: &StreamingEncoderConfig, b: &StreamingEncoderConfig) -> bool {
    if a.format != b.format || a.audio != b.audio {
        return false;
    }
    if a.format == ExportFormat::M4a {
        return true;
    }
    if (a.width, a.height, a.fps) != (b.width, b.height, b.fps) {
        return false;
    }
    if a.format.is_animated_image() {
        // Only the GIF palette consumes the video quality setting for animations.
        return a.loop_animated_images == b.loop_animated_images
            && (a.format != ExportFormat::Gif || a.video.quality == b.video.quality);
    }
    a.codec == b.codec
        && a.video == b.video
        && a.prefer_hardware_h264 == b.prefer_hardware_h264
        && a.execution_mode == b.execution_mode
        && a.software_h264_priority == b.software_h264_priority
        && a.encode_threads == b.encode_threads
}
