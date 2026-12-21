mod compositor;
mod decisions;
mod error;
mod estimator;
mod frame;
mod orb;
pub mod perf;
mod region;
mod sampling;
mod state;
mod stitcher;
mod tiled_canvas;
mod types;

pub use compositor::{
    append_and_repaint, band_height, prepend_and_repaint, synthesize_append, synthesize_prepend,
};
pub use decisions::{StitchDecision, StitchProgressState};
pub use error::StitchError;
pub use estimator::VerticalMotionEstimator;
pub use frame::{Frame, Geometry, PixelFormat};
pub use state::{ViewportState, ViewportTransition};
pub use stitcher::Stitcher;
#[cfg(test)]
use stitcher::stitch;
#[cfg(feature = "full-image-io")]
pub use stitcher::{StitchResult, stitch_files, stitch_iter};
pub use tiled_canvas::{CANVAS_TILE_SPAN, TiledCanvas, TiledCanvasSnapshot};
pub use types::{
    CandidateDiagnostics, FastCheck, FastMatchDiagnostics, MotionDiagnostics, MotionEstimate,
    MotionEstimatorOptions, MotionOutcome, MotionStage, ReferenceMode, StitchAxis, StitchBranch,
    StitchOptions,
};

#[cfg(all(test, target_arch = "aarch64"))]
mod neon_benchmark;
