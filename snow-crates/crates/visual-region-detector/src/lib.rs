//! Screenshot region detection on owned BGR pixels.
pub use error::{InvalidImage, Result};
pub use geometry::{Rect, iou};
pub use grid::BgrImage;
pub use model::Region;
#[cfg(feature = "file-io")]
pub use output::{draw_regions, regions_to_jsonable, write_crops};
pub use pipeline::detect_regions;

mod backend;
mod color;
mod error;
mod geometry;
mod grid;
mod icons;
mod mask;
mod media;
mod model;
#[cfg(feature = "file-io")]
mod output;
mod pipeline;
mod selection;
mod surfaces;
mod text;
