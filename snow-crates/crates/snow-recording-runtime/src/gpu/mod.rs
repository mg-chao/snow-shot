//! Windows GPU recording primitives.
use crate::error::{Result, ScreenRecorderError};

mod canvas;
mod nv12;
pub(crate) mod resize;
pub(crate) mod shader;
#[cfg(test)]
pub(crate) mod test_support;

pub(crate) use canvas::{DesktopRevision, RgbCanvas};
pub(crate) use nv12::Nv12Writer;

pub(crate) fn gpu_error(error: impl std::fmt::Display) -> ScreenRecorderError {
    ScreenRecorderError::Encode(format!("GPU composition: {error:#}"))
}
