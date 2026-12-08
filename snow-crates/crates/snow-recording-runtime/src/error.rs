use std::io;

use snow_capture::error::FirstFrameTimeoutKind;
use thiserror::Error;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Error)]
pub enum MediaPermission {
    #[error("screen recording")]
    Screen,
    #[error("microphone")]
    Microphone,
    #[error("input monitoring")]
    InputMonitoring,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum AudioInputIssue {
    PermissionDenied,
    Unavailable,
    TimedOut,
}

/// Startup and live failures keep independent reasons for the two selected inputs.
#[derive(Debug, Error)]
#[error("audio input failed (system: {system:?}, microphone: {microphone:?}, cause: {cause:?})")]
pub struct AudioInputFailure {
    pub system: Option<AudioInputIssue>,
    pub microphone: Option<AudioInputIssue>,
    #[source]
    pub cause: Option<snow_audio_recorder::AudioError>,
    pub saved_path: Option<std::path::PathBuf>,
}

#[derive(Debug, Error)]
pub enum ScreenRecorderError {
    #[error("{0} permission is required")]
    PermissionDenied(MediaPermission),

    #[error("invalid config: {0}")]
    InvalidConfig(String),

    #[error("unsupported feature: {0}")]
    UnsupportedFeature(String),

    #[error("capture error: {0}")]
    Capture(#[from] snow_capture::error::CaptureError),

    #[error("{recovery}")]
    CaptureRecovery {
        #[source]
        cause: snow_capture::error::CaptureError,
        recovery: Box<Self>,
    },

    #[error(transparent)]
    AudioInput(#[from] AudioInputFailure),

    #[error("audio error: {0}")]
    Audio(#[from] snow_audio_recorder::error::AudioError),

    #[error("io error: {0}")]
    Io(#[from] io::Error),

    #[error("encode error: {0}")]
    Encode(String),

    #[error("decode error: {0}")]
    Decode(String),

    #[error("export error: {0}")]
    Export(String),

    #[error("export canceled")]
    ExportCanceled,
}

pub type Result<T> = std::result::Result<T, ScreenRecorderError>;

impl ScreenRecorderError {
    pub fn first_frame_timeout_kind(&self) -> Option<FirstFrameTimeoutKind> {
        match self {
            Self::Capture(error) => error.first_frame_timeout_kind(),
            Self::CaptureRecovery { cause, .. } => cause.first_frame_timeout_kind(),
            _ => None,
        }
    }

    pub(crate) fn with_recovery(self, recovery: Self) -> Self {
        match self {
            Self::Capture(cause) | Self::CaptureRecovery { cause, .. } => Self::CaptureRecovery {
                cause,
                recovery: Box::new(recovery),
            },
            _ => recovery,
        }
    }
}

impl From<snow_recording_model::RecordingModelError> for ScreenRecorderError {
    fn from(value: snow_recording_model::RecordingModelError) -> Self {
        match value {
            snow_recording_model::RecordingModelError::Io(err) => Self::Io(err),
            snow_recording_model::RecordingModelError::Decode(err) => Self::Decode(err),
        }
    }
}

impl From<snow_recording_export::RecordingExportError> for ScreenRecorderError {
    fn from(value: snow_recording_export::RecordingExportError) -> Self {
        match value {
            snow_recording_export::RecordingExportError::InvalidConfig(error) => {
                Self::InvalidConfig(error)
            }
            snow_recording_export::RecordingExportError::Encode(error) => Self::Encode(error),
            snow_recording_export::RecordingExportError::Io(error) => Self::Io(error),
            snow_recording_export::RecordingExportError::Decode(error) => Self::Decode(error),
            snow_recording_export::RecordingExportError::Export(error) => Self::Export(error),
            changed @ snow_recording_export::RecordingExportError::SourceChanged => {
                Self::InvalidConfig(changed.to_string())
            }
            snow_recording_export::RecordingExportError::ExportCanceled => Self::ExportCanceled,
        }
    }
}
