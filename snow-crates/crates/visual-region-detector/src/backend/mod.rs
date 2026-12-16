//! Image processing primitives used by the detector.

use crate::geometry::Rect;

mod pure_rust;
pub(crate) use pure_rust::{
    blur_row, connected_components, median_blur_image, median_row, morphology, outlined_controls,
};

#[derive(Clone, Copy, Debug)]
pub(crate) enum MorphOp {
    Dilate,
    Open,
    Close,
    Gradient,
}

#[derive(Clone, Copy, Debug)]
pub(crate) enum KernelShape {
    Rect,
    Ellipse,
}

/// One foreground component and its OpenCV-compatible statistics.
#[derive(Clone, Copy, Debug)]
pub(crate) struct Component {
    pub(crate) rect: Rect,
    pub(crate) area: i32,
    pub(crate) id: i32,
}
