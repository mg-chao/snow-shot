#[cfg(any(test, feature = "full-image-io"))]
use std::path::PathBuf;

use crate::Geometry;

#[derive(Debug, thiserror::Error)]
pub enum StitchError {
    #[error("at least one input frame is required")]
    EmptyInput,

    #[error("first frame must be larger than 4x4 pixels, got {width}x{height}")]
    InvalidFirstGeometry { width: u32, height: u32 },

    #[error("frame {index} has geometry {actual}; expected {expected}")]
    ViewportMismatch {
        index: usize,
        expected: Geometry,
        actual: Geometry,
    },

    #[error("invalid stitching options: {message}")]
    InvalidOptions { message: String },

    #[error("invalid frame buffer: {message}")]
    InvalidFrame { message: String },

    #[error("stitched output {width}x{height} exceeds the output pixel limit")]
    OutputTooLarge { width: u32, height: u32 },

    #[error(
        "crop ({x}, {y}, {width}, {height}) is outside image bounds {image_width}x{image_height}"
    )]
    CheckedCrop {
        x: u32,
        y: u32,
        width: u32,
        height: u32,
        image_width: u32,
        image_height: u32,
    },

    #[error("checked arithmetic failed while {operation}")]
    Arithmetic { operation: &'static str },

    #[cfg(any(test, feature = "full-image-io"))]
    #[error("could not decode image {path}: {source}")]
    Decode {
        path: PathBuf,
        #[source]
        source: image::ImageError,
    },

    #[cfg(any(test, feature = "full-image-io"))]
    #[error("could not encode image {path}: {source}")]
    Encode {
        path: PathBuf,
        #[source]
        source: image::ImageError,
    },
}
