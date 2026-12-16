pub use snow_capture::backend::CaptureBackendKind;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct RecordingRegion {
    pub x: i32,
    pub y: i32,
    pub width: u32,
    pub height: u32,
}

impl RecordingRegion {
    pub fn new(x: i32, y: i32, width: u32, height: u32) -> Self {
        Self {
            x,
            y,
            width,
            height,
        }
    }

    pub(crate) fn desktop_rect(self) -> snow_media::geometry::DesktopRect {
        use snow_media::geometry::{DesktopRect, DesktopSpace};

        DesktopRect {
            space: if cfg!(target_os = "macos") {
                DesktopSpace::Points
            } else {
                DesktopSpace::PhysicalPixels
            },
            x: f64::from(self.x),
            y: f64::from(self.y),
            width: f64::from(self.width),
            height: f64::from(self.height),
        }
    }
}
