//! Portable webcam styling. Coordinates follow the other fixed-pixel recording effects.
use serde::{Deserialize, Serialize};

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub enum WebcamShape {
    #[default]
    Square,
    Circle,
}

/// Clockwise quarter-turns in bits 0..1, horizontal reflection before rotation in bit 2.
#[repr(u32)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub enum WebcamOrientation {
    #[default]
    Identity,
    Clockwise90,
    Clockwise180,
    Clockwise270,
    Mirrored,
    MirroredClockwise90,
    MirroredClockwise180,
    MirroredClockwise270,
}

impl WebcamOrientation {
    pub fn from_raw(value: u32) -> Result<Self, String> {
        match value {
            0 => Ok(Self::Identity),
            1 => Ok(Self::Clockwise90),
            2 => Ok(Self::Clockwise180),
            3 => Ok(Self::Clockwise270),
            4 => Ok(Self::Mirrored),
            5 => Ok(Self::MirroredClockwise90),
            6 => Ok(Self::MirroredClockwise180),
            7 => Ok(Self::MirroredClockwise270),
            _ => Err("invalid webcam orientation".into()),
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct WebcamStyle {
    pub size: u32,
    pub shape: WebcamShape,
    /// Preferred distances from the recording region's left and bottom edges.
    pub offset_left: u32,
    pub offset_bottom: u32,
    pub orientation: WebcamOrientation,
}

impl Default for WebcamStyle {
    fn default() -> Self {
        Self {
            size: 150,
            shape: WebcamShape::Square,
            offset_left: 48,
            offset_bottom: 48,
            orientation: WebcamOrientation::Identity,
        }
    }
}

impl WebcamStyle {
    pub fn validate(self) -> Result<(), String> {
        if !(50..=500).contains(&self.size) {
            return Err("webcam size must be between 50 and 500 pixels".into());
        }
        Ok(())
    }

    /// Reduce the inset before reducing the image, retaining the complete square/circle.
    pub fn placement(self, output: (u32, u32)) -> (u32, u32, u32) {
        let side = self.size.min(output.0).min(output.1);
        let x = self.offset_left.min(output.0.saturating_sub(side));
        let bottom = self.offset_bottom.min(output.1.saturating_sub(side));
        (x, output.1.saturating_sub(bottom + side), side)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn webcam_orientation_rejects_unknown_values() {
        for raw in 0..8 {
            assert_eq!(WebcamOrientation::from_raw(raw).unwrap() as u32, raw);
        }
        for raw in [8, 9, 255, u32::MAX] {
            assert!(WebcamOrientation::from_raw(raw).is_err());
        }
    }
    #[test]
    fn webcam_offsets_fit_without_changing_the_preferred_layout() {
        let style = WebcamStyle {
            offset_left: 600,
            offset_bottom: 400,
            ..Default::default()
        };
        assert_eq!(style.placement((1000, 800)), (600, 250, 150));
        assert_eq!(style.placement((700, 500)), (550, 0, 150));
        assert_eq!(style.placement((100, 80)), (20, 0, 80));
        assert_eq!(style.placement((1000, 800)), (600, 250, 150));
        for output in [(0, 0), (1, 1), (160, 170), (800, 600)] {
            for offset in [0, 48, 900, u32::MAX] {
                let style = WebcamStyle {
                    offset_left: offset,
                    offset_bottom: offset,
                    ..style
                };
                let (x, y, side) = style.placement(output);
                assert!(x + side <= output.0 && y + side <= output.1);
            }
        }
    }
}
