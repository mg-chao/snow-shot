use serde::{Deserialize, Serialize};
use snow_draw_engine_core::{DrawRect, ErrorCode, Point};

use crate::{
    AutoFilterRegionRecord, ElementData, Operation, RectangleData, Transaction,
    flipped_corner_radii,
};

/// Orientation of an element's local axes in the current canvas.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct CanvasAxes {
    turns: u8,
    pub mirrored: bool,
}

impl CanvasAxes {
    pub fn from_quarter_turns(turns: u8, mirrored: bool) -> Self {
        Self {
            turns: turns % 4,
            mirrored,
        }
    }

    pub fn is_identity(&self) -> bool {
        self.turns == 0 && !self.mirrored
    }
    pub fn is_valid(self) -> bool {
        self.turns < 4
    }
    pub fn quarter_turns(self) -> u8 {
        self.turns
    }
    pub fn rotation(self) -> f64 {
        f64::from(self.turns) * std::f64::consts::FRAC_PI_2
    }
    pub fn orient_label(self, text: &mut crate::TextData) {
        text.rotation = self.rotation();
        text.mirrored = self.mirrored;
    }

    fn then(self, next: Self) -> Self {
        let turns = if next.mirrored {
            (4 - self.turns) % 4
        } else {
            self.turns
        };
        Self::from_quarter_turns(turns + next.turns, self.mirrored ^ next.mirrored)
    }
}

/// A change of canvas axes. Distances, layer IDs, styles and paint order are unchanged.
#[derive(Clone, Copy, Debug)]
pub struct CanvasOrientation {
    axes: CanvasAxes,
    offset: Point<f64>,
}

impl CanvasOrientation {
    pub fn new(turns: u8, mirror: bool, offset: Point<f64>) -> Result<Self, ErrorCode> {
        if turns > 3 || !offset.x.is_finite() || !offset.y.is_finite() {
            return Err(ErrorCode::InvalidArgument);
        }
        Ok(Self {
            axes: CanvasAxes {
                turns,
                mirrored: mirror,
            },
            offset,
        })
    }

    fn vector(self, [x, y]: [f64; 2]) -> [f64; 2] {
        let x = if self.axes.mirrored { -x } else { x };
        match self.axes.turns {
            0 => [x, y],
            1 => [-y, x],
            2 => [-x, -y],
            _ => [y, -x],
        }
    }

    fn point(self, p: Point<f64>) -> Point<f64> {
        let [x, y] = self.vector([p.x, p.y]);
        Point::new(x + self.offset.x, y + self.offset.y)
    }

    fn angle(self, angle: f64) -> f64 {
        let angle = if self.axes.mirrored { -angle } else { angle };
        (angle + self.axes.rotation()).rem_euclid(std::f64::consts::TAU)
    }

    fn rect(self, r: &mut RectangleData) {
        r.center = self.point(r.center);
        r.rotation = self.angle(r.rotation);
        r.corner_radii =
            flipped_corner_radii(r.highlight_shape, r.corner_radii, self.axes.mirrored, false);
    }

    fn bounds(self, r: DrawRect) -> DrawRect {
        let a = self.point(Point::new(r.min_x, r.min_y));
        let b = self.point(Point::new(r.max_x, r.max_y));
        DrawRect::new(a.x.min(b.x), a.y.min(b.y), a.x.max(b.x), a.y.max(b.y))
    }

    pub(crate) fn regions(self, record: &mut Option<AutoFilterRegionRecord>) {
        if let Some(record) = record {
            record.source_bounds = self.bounds(record.source_bounds);
            for region in &mut record.regions {
                region.bounds = self.bounds(region.bounds);
            }
        }
    }

    fn stroke(
        self,
        x: &mut f64,
        y: &mut f64,
        width: f64,
        height: f64,
        rotation: &mut f64,
        vertices: &mut [[f64; 2]],
    ) {
        let center = self.point(Point::new(*x + width / 2.0, *y + height / 2.0));
        *x = center.x - width / 2.0;
        *y = center.y - height / 2.0;
        *rotation = self.angle(*rotation);
        if self.axes.mirrored {
            for p in vertices {
                p[0] = 1.0 - p[0];
            }
        }
    }

    pub(crate) fn element(self, element: &mut ElementData) {
        match element {
            ElementData::Rectangle(r) => self.rect(r),
            ElementData::SpeechBubble(b) => {
                self.rect(&mut b.body);
                if self.axes.mirrored {
                    for tail in &mut b.tails {
                        tail.tip.x = -tail.tip.x;
                    }
                }
            }
            ElementData::Filter(f) => {
                f.center = self.point(f.center);
                // Generated filters are axis aligned with their source region.
                if f.auto_region_id.is_some() {
                    if self.axes.turns % 2 == 1 {
                        std::mem::swap(&mut f.width, &mut f.height);
                    }
                } else {
                    f.rotation = self.angle(f.rotation);
                }
            }
            ElementData::Magnifier(m) => {
                m.source_center = self.point(m.source_center);
                m.magnified_center = self.point(m.magnified_center);
                m.rotation = self.angle(m.rotation);
                m.corner_radii =
                    flipped_corner_radii(m.shape, m.corner_radii, self.axes.mirrored, false);
            }
            ElementData::FreeDraw(s) => self.stroke(
                &mut s.x,
                &mut s.y,
                s.width,
                s.height,
                &mut s.rotation,
                &mut s.vertices,
            ),
            ElementData::PenFilter(s) => self.stroke(
                &mut s.x,
                &mut s.y,
                s.width,
                s.height,
                &mut s.rotation,
                &mut s.points,
            ),
            ElementData::Arrow(a) => {
                if a.text_element_id.is_some() || a.is_generated_annotation() {
                    a.label_axes = a.label_axes.then(self.axes);
                }
                let origin = self.point(Point::new(a.x, a.y));
                (a.x, a.y) = (origin.x, origin.y);
                for p in &mut a.points {
                    *p = self.vector(*p);
                }
                if self.axes.turns % 2 == 1 {
                    std::mem::swap(&mut a.width, &mut a.height);
                    if let Some(distance) = &mut a.distance {
                        std::mem::swap(&mut distance.pixel_scale_x, &mut distance.pixel_scale_y);
                    }
                }
                for s in a.fixed_segments.iter_mut().flatten() {
                    s.start = self.vector(s.start);
                    s.end = self.vector(s.end);
                }
                a.rotation = self.angle(a.rotation);
                if self.axes.mirrored {
                    if a.is_angle() && a.points.len() == 3 {
                        // The directed measure uses a clockwise sweep. Reflection exchanges
                        // its rays so both the arc and its numeric label follow the image.
                        let end = a.points[2];
                        a.points.swap(0, 2);
                        a.x += end[0];
                        a.y += end[1];
                        for p in &mut a.points {
                            p[0] -= end[0];
                            p[1] -= end[1];
                        }
                    }
                    if a.is_fixed_symbol() {
                        a.symbol_reflected = !a.symbol_reflected;
                    }
                    for binding in [&mut a.start_binding, &mut a.end_binding]
                        .into_iter()
                        .flatten()
                    {
                        binding.fixed_point[0] = 1.0 - binding.fixed_point[0];
                    }
                }
            }
            ElementData::Text(t) => {
                t.center = self.point(t.center);
                t.rotation = self.angle(t.rotation);
                t.mirrored ^= self.axes.mirrored;
            }
            ElementData::SerialNumber(s) => {
                s.center = self.point(s.center);
                s.rotation = self.angle(s.rotation);
                s.mirrored ^= self.axes.mirrored;
            }
        }
    }

    pub fn transaction(self, tx: &mut Transaction) {
        for op in &mut tx.operations {
            match op {
                Operation::InsertElement { data, .. }
                | Operation::UpdateElementData { data, .. } => self.element(data),
                Operation::RestoreElement { element, .. } => self.element(&mut element.data),
                Operation::UpdateAutoFilterRegions { record } => self.regions(record),
                Operation::SetStripStrokeOrigin { origin, .. } => *origin = self.point(*origin),
                Operation::UpdateWatermark { config } => self.watermark(config),
                Operation::UpdateElementMeta { .. }
                | Operation::RemoveElement { .. }
                | Operation::ReorderElements { .. }
                | Operation::UpdateSpotlight { .. } => {}
            }
        }
    }

    pub(crate) fn watermark(self, config: &mut crate::WatermarkConfig) {
        if !config.text.is_empty() || !config.template_value.is_empty() {
            config.canvas_axes = config.canvas_axes.then(self.axes);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::{HighlightShape, MagnifierData, SpeechBubbleData};
    use snow_draw_engine_core::CornerRadii;

    #[test]
    fn canvas_reorientation_preserves_shape_corner_order() {
        let radii = CornerRadii {
            top_left: 1.0,
            top_right: 2.0,
            bottom_right: 3.0,
            bottom_left: 4.0,
        };
        let cases = [
            (
                HighlightShape::Diamond,
                CornerRadii {
                    top_right: 4.0,
                    bottom_left: 2.0,
                    ..radii
                },
            ),
            (
                HighlightShape::Rectangle,
                CornerRadii {
                    top_left: 2.0,
                    top_right: 1.0,
                    bottom_right: 4.0,
                    bottom_left: 3.0,
                },
            ),
        ];

        for (shape, mirrored_radii) in cases {
            let magnifier = MagnifierData {
                width: 120.0,
                height: 80.0,
                shape,
                corner_radii: radii,
                ..MagnifierData::default()
            };
            let rectangle = magnifier.magnified_rect();
            for (turns, mirrored, expected) in [(1, false, radii), (0, true, mirrored_radii)] {
                let orientation =
                    CanvasOrientation::new(turns, mirrored, Point::default()).unwrap();
                let mut elements = [
                    ElementData::Rectangle(rectangle),
                    ElementData::SpeechBubble(SpeechBubbleData::new(rectangle)),
                    ElementData::Magnifier(magnifier),
                ];
                for element in &mut elements {
                    orientation.element(element);
                }
                let [
                    ElementData::Rectangle(rectangle),
                    ElementData::SpeechBubble(bubble),
                    ElementData::Magnifier(magnifier),
                ] = elements
                else {
                    unreachable!();
                };
                assert_eq!(rectangle.corner_radii, expected, "rectangle {shape:?}");
                assert_eq!(
                    bubble.body.corner_radii, expected,
                    "speech bubble {shape:?}"
                );
                assert_eq!(magnifier.corner_radii, expected, "magnifier {shape:?}");
            }
        }
    }

    #[test]
    fn canvas_reflection_keeps_large_diamond_tips_valid() {
        let rectangle = MagnifierData {
            width: 120.0,
            height: 40.0,
            factor: 1.0,
            shape: HighlightShape::Diamond,
            corner_radii: CornerRadii {
                top_left: 32.0,
                top_right: 12.0,
                ..CornerRadii::default()
            },
            ..MagnifierData::default()
        }
        .magnified_rect();
        let mut element = ElementData::Rectangle(rectangle);
        let orientation = CanvasOrientation::new(0, true, Point::default()).unwrap();
        crate::validate_element_data(&element).unwrap();
        orientation.element(&mut element);
        crate::validate_element_data(&element).unwrap();
        let ElementData::Rectangle(mirrored) = &element else {
            unreachable!();
        };
        let expected = CornerRadii {
            top_left: 32.0,
            bottom_left: 12.0,
            ..CornerRadii::default()
        };
        assert_eq!(mirrored.corner_radii, expected);
        assert_eq!(
            crate::normalize_shape_corner_radii(
                mirrored.highlight_shape,
                mirrored.width,
                mirrored.height,
                mirrored.corner_radii,
            ),
            expected
        );
        assert_eq!(
            crate::diamond_corner_radius_limit(
                mirrored.width,
                mirrored.height,
                mirrored.corner_radii,
                0,
            ),
            crate::diamond_corner_radius_limit(
                rectangle.width,
                rectangle.height,
                rectangle.corner_radii,
                0,
            )
        );
        orientation.element(&mut element);
        assert_eq!(element, ElementData::Rectangle(rectangle));
    }
}
