//! Region bounds and classification.

use crate::geometry::Rect;

#[derive(Clone, Debug, PartialEq, Eq)]
#[cfg_attr(feature = "file-io", derive(serde::Serialize))]
pub struct Region {
    #[cfg_attr(feature = "file-io", serde(flatten))]
    pub rect: Rect,
    #[cfg_attr(feature = "file-io", serde(rename = "type"))]
    pub kind: &'static str,
}
pub(crate) fn region(rect: Rect, kind: &'static str) -> Region {
    Region { rect, kind }
}
