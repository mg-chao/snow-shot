pub use snow_recording_model::{VideoCodec, VideoEncodeConfig, VideoEncodingSpeed};

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
// Tag 1 is reserved for the retired AVI exporter.
#[repr(u32)]
pub enum ExportFormat {
    #[default]
    Mp4 = 0,
    Gif = 2,
    Apng = 3,
    Webp = 4,
    M4a = 5,
}

impl From<ExportFormat> for u32 {
    fn from(format: ExportFormat) -> Self {
        format as u32
    }
}

impl TryFrom<u32> for ExportFormat {
    type Error = &'static str;

    fn try_from(tag: u32) -> Result<Self, Self::Error> {
        match tag {
            0 => Ok(Self::Mp4),
            2 => Ok(Self::Gif),
            3 => Ok(Self::Apng),
            4 => Ok(Self::Webp),
            5 => Ok(Self::M4a),
            _ => Err("unsupported recording output format"),
        }
    }
}

impl ExportFormat {
    pub const fn is_animated_image(self) -> bool {
        matches!(self, Self::Gif | Self::Apng | Self::Webp)
    }

    /// Returns the conventional filename extension for the selected output
    /// container. Callers that construct export paths should use this rather
    /// than assuming every export is an MP4.
    pub const fn file_extension(self) -> &'static str {
        match self {
            Self::Mp4 => "mp4",
            Self::M4a => "m4a",
            Self::Gif => "gif",
            Self::Apng => "apng",
            Self::Webp => "webp",
        }
    }

    /// Hardware preferences apply to MP4, including temporary playback sources.
    pub fn encoder_mode(self, prefer_hardware: bool) -> ExportExecutionMode {
        if self == Self::Mp4 && prefer_hardware {
            ExportExecutionMode::HardwarePreferred
        } else {
            ExportExecutionMode::SoftwareOnly
        }
    }

    pub const fn requires_even_dimensions(self) -> bool {
        matches!(self, Self::Mp4)
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum ExportExecutionMode {
    #[default]
    HardwarePreferred,
    HardwareOnly,
    SoftwareOnly,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ExportPerformanceConfig {
    pub mode: ExportExecutionMode,
    pub queue_depth: u16,
    pub memory_budget_mb: u32,
    pub decode_threads: u8,
    pub process_threads: u8,
    pub encode_threads: u8,
}

impl Default for ExportPerformanceConfig {
    fn default() -> Self {
        Self {
            mode: ExportExecutionMode::HardwarePreferred,
            queue_depth: 96,
            memory_budget_mb: 8192,
            decode_threads: 0,
            process_threads: 0,
            encode_threads: 0,
        }
    }
}

impl ExportPerformanceConfig {
    pub fn validate(&self, prefix: &str) -> Result<(), String> {
        if self.queue_depth == 0 {
            return Err(format!("{prefix}.queue_depth must be > 0"));
        }
        if self.queue_depth > 1024 {
            return Err(format!("{prefix}.queue_depth must be <= 1024"));
        }
        if self.memory_budget_mb < 256 {
            return Err(format!("{prefix}.memory_budget_mb must be >= 256"));
        }
        if self.memory_budget_mb > 262_144 {
            return Err(format!("{prefix}.memory_budget_mb must be <= 262144"));
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::ExportFormat;

    #[test]
    fn output_format_tags_stay_stable() {
        for (tag, format) in [
            (0_u32, ExportFormat::Mp4),
            (2, ExportFormat::Gif),
            (3, ExportFormat::Apng),
            (4, ExportFormat::Webp),
            (5, ExportFormat::M4a),
        ] {
            assert_eq!(ExportFormat::try_from(tag).unwrap(), format);
            assert_eq!(u32::from(format), tag);
        }
        for retired in [1_u32, 6, u32::MAX] {
            assert!(ExportFormat::try_from(retired).is_err());
        }
    }

    #[test]
    fn animated_formats_have_distinct_extensions() {
        assert!(ExportFormat::Gif.is_animated_image());
        assert!(ExportFormat::Apng.is_animated_image());
        assert!(ExportFormat::Webp.is_animated_image());
        assert_eq!(ExportFormat::Gif.file_extension(), "gif");
        assert_eq!(ExportFormat::Apng.file_extension(), "apng");
        assert_eq!(ExportFormat::Webp.file_extension(), "webp");
    }
}
