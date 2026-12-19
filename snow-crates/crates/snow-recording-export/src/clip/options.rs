use super::ClipSource;
use crate::codec::VideoEncoderPurpose;
use crate::error::{RecordingExportError, Result};
use crate::presets::{AppliedPreset, PresetRequest};
use crate::{ExportExecutionMode, ExportFormat, StreamingAudioConfig, StreamingEncoderConfig};
use snow_recording_model::{
    AudioSampleTiming, KeyboardOverlayFont, PlaybackOverlay, PlaybackSpeed, RetimedFrameTiming,
    TrimRange, VideoCodec, VideoEncodeConfig, VideoEncodingSpeed,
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
        scale_samples_i16_in_place(samples, self.0 as f32 / 100.0);
    }
}

fn scale_samples_i16_in_place(samples: &mut [i16], volume: f32) {
    use rayon::prelude::*;
    if samples.is_empty() {
        return;
    }
    let volume = volume.clamp(0.0, 2.0);
    if (volume - 1.0).abs() < f32::EPSILON {
        return;
    }

    if samples.len() >= 262_144 {
        samples.par_iter_mut().for_each(|sample| {
            let scaled = *sample as f32 * volume;
            *sample = scaled.round().clamp(i16::MIN as f32, i16::MAX as f32) as i16;
        });
    } else {
        for sample in samples {
            let scaled = *sample as f32 * volume;
            *sample = scaled.round().clamp(i16::MIN as f32, i16::MAX as f32) as i16;
        }
    }
}

#[derive(Clone, Debug)]
pub struct ClipExportTarget {
    pub format: ExportFormat,
    pub maximum_size: (u32, u32),
    pub fps: u32,
    pub codec: VideoCodec,
    pub video: VideoEncodeConfig,
    pub execution_mode: ExportExecutionMode,
    pub loop_images: bool,
    pub audio_bitrate_kbps: u16,
}

#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub enum ClipExportPreset {
    #[default]
    Disabled,
    /// Request compact MP4 output. Separate copies may trade some quality for size.
    HigherEffort(VideoEncodingSpeed),
}

/// A missing target retains the recorded settings, including variable animation delays.
#[derive(Clone, Debug, Default)]
pub struct ClipExportOptions {
    pub target: Option<ClipExportTarget>,
    pub export_preset: ClipExportPreset,
    pub speed: PlaybackSpeed,
    pub volume: ClipVolume,
    pub playback_overlay: PlaybackOverlay,
    pub playback_font: Option<KeyboardOverlayFont>,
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
        config.execution_mode = self.execution_mode;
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

#[derive(Clone)]
pub(super) enum ClipExportAction {
    ReuseSource,
    Render { preset: Option<VideoEncodingSpeed> },
    UpgradeVideo { preset: VideoEncodingSpeed },
}

/// A destination-independent snapshot. The editor can compare or execute it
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
    pub(crate) playback_overlay: PlaybackOverlay,
    pub(crate) playback_font: Option<KeyboardOverlayFont>,
    pub(super) action: ClipExportAction,
    pub(super) variable_delays: bool,
}

/// Encoding information for a published clip. It travels with the file if the editor copies it.
pub struct ClipExportArtifact {
    pub(super) plan: ClipExportPlan,
    pub(super) video: Option<EncodedVideo>,
}

pub(super) struct EncodedVideo {
    pub name: String,
    pub hardware: bool,
    pub applied_preset: Option<AppliedPreset>,
}

impl ClipExportArtifact {
    /// The encoder and hardware mode actually used, even if preset readback was unavailable.
    pub fn opened_video_encoder(&self) -> Option<(&str, bool)> {
        self.video
            .as_ref()
            .map(|video| (video.name.as_str(), video.hardware))
    }

    pub fn matches(&self, request: &ClipExportPlan) -> bool {
        let preset = self
            .video
            .as_ref()
            .and_then(|video| video.applied_preset.as_ref());
        self.plan.matches_output(request, preset)
    }
}

#[derive(Clone)]
pub enum ClipExportOutcome {
    ReusedSource,
    Written(Arc<ClipExportArtifact>),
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
        let playback_overlay = if config.format == ExportFormat::M4a {
            PlaybackOverlay::None
        } else {
            options.playback_overlay
        };
        playback_overlay
            .validate()
            .map_err(RecordingExportError::InvalidConfig)?;
        let playback_font = match playback_overlay {
            PlaybackOverlay::PlaybackTime { .. } => options.playback_font.clone(),
            _ => None,
        };
        let variable_delays = !playback_overlay.enabled()
            && options.target.is_none()
            && source.fixed_timeline.is_none();
        config
            .validate()
            .map_err(RecordingExportError::InvalidConfig)?;
        let timing = source.output_timing(range, speed)?;
        let volume = if source.config.audio.is_empty() || config.audio.is_empty() {
            ClipVolume::default()
        } else {
            options.volume
        };
        let requested = if config.format == ExportFormat::Mp4 {
            match options.export_preset {
                ClipExportPreset::Disabled => None,
                ClipExportPreset::HigherEffort(preset) => Some(preset),
            }
        } else {
            None
        };
        let original = source.original_video.as_ref();
        let base = config.video.speed;
        let recorded = source.config.video.speed;
        let whole_file = !playback_overlay.enabled()
            && range.start_us == 0
            && range.end_us == source.duration_us
            && speed == PlaybackSpeed::default()
            && volume == ClipVolume::default()
            && (source.fixed_timeline.is_some() || variable_delays)
            && same_encoding(&config, &source.config, VideoEncoderPurpose::LiveOutput)
            && (config.format != ExportFormat::Mp4
                || base == recorded
                || original
                    .and_then(|video| video.encoder.as_ref())
                    .is_some_and(|encoder| encoder.mapped(base) == encoder.mapped(recorded)));
        let action = if whole_file {
            let request = PresetRequest {
                base,
                export: requested,
            };
            match requested {
                Some(preset) if original.is_some_and(|video| video.needs_export(request)) => {
                    ClipExportAction::UpgradeVideo { preset }
                }
                _ => ClipExportAction::ReuseSource,
            }
        } else {
            ClipExportAction::Render { preset: requested }
        };
        Ok(Self {
            action,
            source,
            config,
            range,
            speed,
            timing,
            audio: timing
                .audio_samples(48_000)
                .map_err(RecordingExportError::InvalidConfig)?,
            volume,
            playback_overlay,
            playback_font,
            variable_delays,
        })
    }

    pub fn duration_ms(&self) -> u64 {
        if matches!(self.action, ClipExportAction::Render { .. }) {
            self.timing.duration_us().unwrap_or(self.source.duration_us) / 1000
        } else {
            self.source.playback_duration_us / 1000
        }
    }

    pub fn reuses_source(&self) -> bool {
        matches!(self.action, ClipExportAction::ReuseSource)
    }

    pub fn is_preset_upgrade(&self) -> bool {
        matches!(self.action, ClipExportAction::UpgradeVideo { .. })
    }

    pub(crate) fn render_preset(&self) -> Option<VideoEncodingSpeed> {
        match self.action {
            ClipExportAction::Render { preset } => preset,
            _ => None,
        }
    }

    pub fn same_output(&self, other: &Self) -> bool {
        self.matches_output(other, None)
    }

    fn presets(&self) -> PresetRequest {
        let export = match self.action {
            ClipExportAction::ReuseSource => None,
            ClipExportAction::Render { preset } => preset,
            ClipExportAction::UpgradeVideo { preset } => Some(preset),
        };
        PresetRequest {
            base: self.config.video.speed,
            export,
        }
    }

    fn matches_output(&self, other: &Self, applied: Option<&AppliedPreset>) -> bool {
        if std::mem::discriminant(&self.action) != std::mem::discriminant(&other.action)
            || !self.same_edits(other)
        {
            return false;
        }
        if self.reuses_source() || self.config.format != ExportFormat::Mp4 {
            return true;
        }
        let previous = self.presets();
        let request = other.presets();
        previous.same_output(request, self.config.hardware_requested())
            || applied.is_some_and(|encoder| encoder.matches_request(previous, request))
    }

    fn same_edits(&self, other: &Self) -> bool {
        Arc::ptr_eq(&self.source, &other.source)
            && self.range == other.range
            && self.speed == other.speed
            && self.volume == other.volume
            && self.playback_overlay == other.playback_overlay
            && self.playback_font == other.playback_font
            && self.variable_delays == other.variable_delays
            && same_encoding(
                &self.config,
                &other.config,
                if self.reuses_source() {
                    VideoEncoderPurpose::LiveOutput
                } else {
                    VideoEncoderPurpose::OfflineOutput
                },
            )
    }
}

// Compare the settings the selected media encoder consumes, including the resolved canvas
// and routed tracks. A destination and the original maximum-size preference are immaterial.
fn same_encoding(
    a: &StreamingEncoderConfig,
    b: &StreamingEncoderConfig,
    purpose: VideoEncoderPurpose,
) -> bool {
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
        use crate::animation::compression_level;
        return a.loop_animated_images == b.loop_animated_images
            && (a.format == ExportFormat::Apng || a.video.quality == b.video.quality)
            && compression_level(a.format, a.video.speed, purpose)
                == compression_level(b.format, b.video.speed, purpose);
    }
    a.codec == b.codec
        && a.video.quality == b.video.quality
        && a.execution_mode == b.execution_mode
        && a.encode_threads == b.encode_threads
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn animation_cache_compares_the_settings_consumed_by_each_encoder() {
        use VideoEncoderPurpose::{LiveOutput, OfflineOutput};
        fn matches(a: &StreamingEncoderConfig, b: &StreamingEncoderConfig) -> bool {
            same_encoding(a, b, OfflineOutput)
        }
        for format in [ExportFormat::Gif, ExportFormat::Apng, ExportFormat::Webp] {
            let mut base = StreamingEncoderConfig::mp4("clip.mp4".into(), 64, 48, 10);
            base.format = format;
            let mut changed = base.clone();
            changed.codec = VideoCodec::H265;
            changed.execution_mode = crate::ExportExecutionMode::HardwarePreferred;
            assert!(matches(&base, &changed));
            changed.video.quality += 1;
            assert_eq!(matches(&base, &changed), format == ExportFormat::Apng);
            changed.video = base.video;
            changed.video.speed = VideoEncodingSpeed::Placebo;
            assert_eq!(matches(&base, &changed), format == ExportFormat::Gif);
            base.video.speed = VideoEncodingSpeed::VerySlow;
            assert!(same_encoding(&base, &changed, LiveOutput));
            assert_eq!(matches(&base, &changed), format == ExportFormat::Gif);
            changed.video = base.video;
            changed.loop_animated_images = !base.loop_animated_images;
            assert!(!matches(&base, &changed));
        }
    }
}
