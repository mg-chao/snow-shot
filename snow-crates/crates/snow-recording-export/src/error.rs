use std::io;

use thiserror::Error;

#[derive(Debug, Error)]
pub enum RecordingExportError {
    #[error("invalid config: {0}")]
    InvalidConfig(String),

    #[error("encode error: {0}")]
    Encode(String),

    #[error("io error: {0}")]
    Io(#[from] io::Error),

    #[error("decode error: {0}")]
    Decode(String),

    #[error("export error: {0}")]
    Export(String),

    #[error("the original recording changed or is no longer available")]
    SourceChanged,

    #[error("export canceled")]
    ExportCanceled,
}

pub type Result<T> = std::result::Result<T, RecordingExportError>;
