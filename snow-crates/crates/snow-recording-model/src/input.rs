//! Live keyboard and pointer observations in the capture viewport.
pub use snow_media::geometry::{DesktopRect, DesktopSpace, PixelRect};

/// Meaning of a press before filtering. Labels are display strings, never input metadata.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum KeyAction {
    /// An individual key or mouse button without a repeat counter.
    Plain,
    /// One layout-derived character for opt-in grouping, not an IME transcript.
    Text(char),
    /// A printable key with a shortcut modifier.
    Shortcut,
    /// A non-printing keyboard key.
    Control,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct KeyEventRecord {
    pub at_ms: u64,
    pub key: u16,
    pub down: bool,
    pub label: String,
    pub action: KeyAction,
    pub modifiers: Vec<(u16, String)>,
}

/// Vertical wheel direction, independent of device-specific delta units.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum ScrollDirection {
    Up,
    Down,
}
impl ScrollDirection {
    pub fn from_delta(delta: f64) -> Option<Self> {
        if !delta.is_finite() || delta == 0.0 {
            None
        } else if delta > 0.0 {
            Some(Self::Up)
        } else {
            Some(Self::Down)
        }
    }
    pub fn key(self) -> u16 {
        match self {
            Self::Up => 0x205,
            Self::Down => 0x206,
        }
    }
    pub fn from_key(key: u16) -> Option<Self> {
        match key {
            0x205 => Some(Self::Up),
            0x206 => Some(Self::Down),
            _ => None,
        }
    }
    pub fn label(self) -> &'static str {
        match self {
            Self::Up => "Scroll up",
            Self::Down => "Scroll down",
        }
    }
}

/// Affine reprojection of spatial input history when the capture viewport moves.
/// Coordinates are in the recorded input canvas; observation ages are unchanged.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct PointerTransform {
    pub scale: [f64; 2],
    pub offset: [f64; 2],
}

impl PointerTransform {
    pub fn between(
        previous: snow_media::geometry::DesktopRect,
        previous_destination: snow_media::geometry::PixelRect,
        next: snow_media::geometry::DesktopRect,
        next_destination: snow_media::geometry::PixelRect,
    ) -> Result<Self, String> {
        previous
            .validate()
            .map_err(|_| "invalid previous pointer viewport")?;
        next.validate()
            .map_err(|_| "invalid next pointer viewport")?;
        if previous.space != next.space
            || previous_destination.width == 0
            || previous_destination.height == 0
            || next_destination.width == 0
            || next_destination.height == 0
        {
            return Err("incompatible pointer viewports".into());
        }
        let scale = [
            previous.width / f64::from(previous_destination.width)
                * f64::from(next_destination.width)
                / next.width,
            previous.height / f64::from(previous_destination.height)
                * f64::from(next_destination.height)
                / next.height,
        ];
        let result = Self {
            scale,
            offset: [
                f64::from(next_destination.x)
                    + (previous.x - next.x) * f64::from(next_destination.width) / next.width
                    - f64::from(previous_destination.x) * scale[0],
                f64::from(next_destination.y)
                    + (previous.y - next.y) * f64::from(next_destination.height) / next.height
                    - f64::from(previous_destination.y) * scale[1],
            ],
        };
        result.validate()?;
        Ok(result)
    }

    fn validate(self) -> Result<(), String> {
        if self.scale.into_iter().any(|v| !v.is_finite() || v <= 0.0)
            || self.offset.into_iter().any(|v| !v.is_finite())
        {
            return Err("invalid pointer viewport transform".into());
        }
        Ok(())
    }

    pub fn project(self, point: (i32, i32)) -> (i32, i32) {
        (
            (f64::from(point.0) * self.scale[0] + self.offset[0]).round() as i32,
            (f64::from(point.1) * self.scale[1] + self.offset[1]).round() as i32,
        )
    }

    pub fn for_output(self, source: (u32, u32), output: (u32, u32)) -> Self {
        Self {
            scale: self.scale,
            offset: [
                self.offset[0] * f64::from(output.0) / f64::from(source.0.max(1)),
                self.offset[1] * f64::from(output.1) / f64::from(source.1.max(1)),
            ],
        }
    }
}

/// Desktop geometry of a captured frame and its content rectangle on the recorded canvas.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct PointerViewport {
    pub desktop: DesktopRect,
    pub content: PixelRect,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct DesktopPointerSample {
    /// Native desktop coordinates. A missing sample breaks the path.
    pub position: Option<(f64, f64)>,
    pub at_ms: u64,
    pub cursor_visible: bool,
    pub break_before: bool,
}

impl PointerViewport {
    pub fn contains(self, (x, y): (f64, f64)) -> bool {
        let src = self.desktop;
        x >= src.x && x < src.right() && y >= src.y && y < src.bottom()
    }

    /// Fractional canvas coordinates, including the continuation of a stroke outside the crop.
    pub fn project(self, (x, y): (f64, f64)) -> (f64, f64) {
        let src = self.desktop;
        let dst = self.content;
        (
            f64::from(dst.x) + (x - src.x) / src.width * f64::from(dst.width),
            f64::from(dst.y) + (y - src.y) / src.height * f64::from(dst.height),
        )
    }

    pub fn visible_position(self, point: (f64, f64)) -> Option<(i32, i32)> {
        self.contains(point).then(|| {
            let (x, y) = self.project(point);
            (x.floor() as i32, y.floor() as i32)
        })
    }
}

impl DesktopPointerSample {
    pub fn in_view(self, view: PointerViewport) -> PointerSample {
        let position = self.position.and_then(|p| view.visible_position(p));
        PointerSample {
            position,
            at_ms: self.at_ms,
            cursor_visible: self.cursor_visible,
            break_before: self.break_before,
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct PointerSample {
    pub position: Option<(i32, i32)>,
    /// Observation time on the pause-free recording clock.
    pub at_ms: u64,
    pub cursor_visible: bool,
    pub break_before: bool,
}

impl PointerSample {
    pub fn highlight_position(self) -> Option<(i32, i32)> {
        self.position.filter(|_| self.cursor_visible)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn follow_mouse_viewport_projects_through_desktop_and_padded_canvas() {
        use snow_media::geometry::{DesktopRect, DesktopSpace, PixelRect};
        let previous = DesktopRect {
            space: DesktopSpace::PhysicalPixels,
            x: -1000.0,
            y: 100.0,
            width: 800.0,
            height: 600.0,
        };
        let next = DesktopRect {
            x: -600.0,
            y: 200.0,
            width: 400.0,
            height: 300.0,
            ..previous
        };
        let rect = PixelRect {
            x: 10,
            y: 20,
            width: 800,
            height: 600,
        };
        let transform = PointerTransform::between(previous, rect, next, rect).unwrap();
        // Old point (-500,250) becomes (200,100) in the new source, plus padding.
        assert_eq!(transform.project((510, 170)), (210, 120));
        let inverse = PointerTransform::between(next, rect, previous, rect).unwrap();
        assert_eq!(inverse.project(transform.project((510, 170))), (510, 170));
    }
}
