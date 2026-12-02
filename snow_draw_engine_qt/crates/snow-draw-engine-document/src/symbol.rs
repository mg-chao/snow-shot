//! Fixed-ratio marks store their horizontal axis in canvas coordinates and the handedness of the frame.
use crate::{ArrowData, LinearElementKind, bracket_geometry_bounds};
use serde::{Deserialize, Serialize};
use snow_draw_engine_core::{
    ColorRgba8, Point,
    arrow::{ArrowPathCommand, ArrowType, StrokeStyle},
};

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[repr(u32)]
#[serde(rename_all = "snake_case")]
pub enum SymbolType {
    #[default]
    Bracket,
    CheckMark,
    Cross,
}

impl SymbolType {
    fn linear_kind(self) -> LinearElementKind {
        match self {
            Self::Bracket => LinearElementKind::Bracket,
            Self::CheckMark => LinearElementKind::CheckMark,
            Self::Cross => LinearElementKind::Cross,
        }
    }

    pub fn aspect_ratio(self) -> Option<f64> {
        match self {
            Self::Bracket => None,
            Self::CheckMark => Some(4.0 / 3.0),
            Self::Cross => Some(1.0),
        }
    }
}

impl ArrowData {
    pub fn symbol_type(&self) -> Option<SymbolType> {
        match self.linear_kind {
            LinearElementKind::Bracket => Some(SymbolType::Bracket),
            LinearElementKind::CheckMark => Some(SymbolType::CheckMark),
            LinearElementKind::Cross => Some(SymbolType::Cross),
            _ => None,
        }
    }

    pub fn symbol_width(&self) -> Option<f64> {
        let frame = MarkFrame::from_arrow(self)?;
        Some(frame.axis.x.hypot(frame.axis.y))
    }

    pub fn with_symbol_width(&self, width: f64) -> Option<Self> {
        let frame = MarkFrame::from_arrow(self)?;
        let geometry = new_oriented_mark(
            self.symbol_type()?,
            frame.center,
            width,
            frame.axis.y.atan2(frame.axis.x),
            self.symbol_reflected,
            self.stroke,
            self.stroke_width,
        )?;
        Some(Self {
            x: geometry.x,
            y: geometry.y,
            width: geometry.width,
            height: geometry.height,
            points: geometry.points,
            ..self.clone()
        })
    }

    pub fn is_fixed_symbol(&self) -> bool {
        matches!(
            self.linear_kind,
            LinearElementKind::CheckMark | LinearElementKind::Cross
        )
    }
}

#[derive(Clone, Copy)]
struct MarkFrame {
    center: Point<f64>,
    axis: Point<f64>,
    vertical: Point<f64>,
}

impl MarkFrame {
    fn from_arrow(arrow: &ArrowData) -> Option<Self> {
        let ratio = arrow.symbol_type()?.aspect_ratio()?;
        let [a, b] = arrow.points.as_slice() else {
            return None;
        };
        let axis = Point::new(b[0] - a[0], b[1] - a[1]);
        let height_scale = if arrow.symbol_reflected { -1.0 } else { 1.0 } / ratio;
        let vertical = Point::new(-axis.y * height_scale, axis.x * height_scale);
        let center = Point::new(
            arrow.x + f64::midpoint(a[0], b[0]),
            arrow.y + f64::midpoint(a[1], b[1]),
        );
        (axis.x.hypot(axis.y) >= 1e-6
            && axis.x.is_finite()
            && axis.y.is_finite()
            && center.x.is_finite()
            && center.y.is_finite())
        .then_some(Self {
            center,
            axis,
            vertical,
        })
    }

    /// Normalized coordinates relative to the center, in units of frame width and height.
    fn point(self, x: f64, y: f64) -> Point<f64> {
        Point::new(
            self.center.x + x * self.axis.x + y * self.vertical.x,
            self.center.y + x * self.axis.y + y * self.vertical.y,
        )
    }
}

pub fn mark_segments(arrow: &ArrowData) -> Option<[[Point<f64>; 2]; 2]> {
    let frame = MarkFrame::from_arrow(arrow)?;
    let p = |x, y| frame.point(x, y);
    Some(match arrow.symbol_type()? {
        SymbolType::CheckMark => [[p(-0.5, 0.0), p(-0.16, 0.5)], [p(-0.16, 0.5), p(0.5, -0.5)]],
        SymbolType::Cross => [[p(-0.5, -0.5), p(0.5, 0.5)], [p(-0.5, 0.5), p(0.5, -0.5)]],
        SymbolType::Bracket => return None,
    })
}

pub fn mark_path_commands(arrow: &ArrowData) -> Vec<ArrowPathCommand> {
    let Some([[a, b], [c, d]]) = mark_segments(arrow) else {
        return Vec::new();
    };
    let mut path = Vec::with_capacity(4);
    path.push(ArrowPathCommand::MoveTo { point: [a.x, a.y] });
    path.push(ArrowPathCommand::LineTo { point: [b.x, b.y] });
    if arrow.symbol_type() == Some(SymbolType::Cross) {
        path.push(ArrowPathCommand::MoveTo { point: [c.x, c.y] });
    }
    path.push(ArrowPathCommand::LineTo { point: [d.x, d.y] });
    path
}

pub fn new_symbol_mark(
    kind: SymbolType,
    center: Point<f64>,
    width: f64,
    rotation: f64,
    stroke: ColorRgba8,
    stroke_width: f64,
) -> Option<ArrowData> {
    new_oriented_mark(kind, center, width, rotation, false, stroke, stroke_width)
}

fn new_oriented_mark(
    kind: SymbolType,
    center: Point<f64>,
    width: f64,
    rotation: f64,
    reflected: bool,
    stroke: ColorRgba8,
    stroke_width: f64,
) -> Option<ArrowData> {
    kind.aspect_ratio()?;
    if !(1e-6..=crate::DEFAULT_ARROW_MAX_COORDINATE).contains(&width) || !rotation.is_finite() {
        return None;
    }
    let (sin, cos) = rotation.sin_cos();
    let endpoints =
        [-0.5, 0.5].map(|t| Point::new(center.x + t * width * cos, center.y + t * width * sin));
    if !endpoints.iter().all(|p| {
        p.x.abs() <= crate::DEFAULT_ARROW_MAX_COORDINATE
            && p.y.abs() <= crate::DEFAULT_ARROW_MAX_COORDINATE
    }) {
        return None;
    }
    let mut mark = ArrowData::from_global_points(
        &endpoints,
        stroke,
        stroke_width,
        StrokeStyle::Solid,
        ArrowType::Straight,
        None,
        None,
    )?;
    mark.linear_kind = kind.linear_kind();
    mark.rotation = rotation;
    mark.symbol_reflected = reflected;
    mark_segments(&mark)?
        .into_iter()
        .flatten()
        .all(|p| {
            p.x.abs() <= crate::DEFAULT_ARROW_MAX_COORDINATE
                && p.y.abs() <= crate::DEFAULT_ARROW_MAX_COORDINATE
        })
        .then_some(mark)
}

/// In-place style conversion is performed by replacing geometry on the same document element.
pub fn converted_symbol(source: &ArrowData, target: SymbolType) -> Option<ArrowData> {
    let current = source.symbol_type()?;
    if current == target {
        return Some(source.clone());
    }
    let mut next = if current == SymbolType::Bracket {
        if let Some(width) = source.symbol_reference_width {
            // A fitted bracket still has the mark's frame. Its endpoints lie on the
            // left edge and the tip on the right, even after a rigid transform.
            let [a, tip, b] = crate::bracket_snap_points(source)?;
            let left = Point::new(f64::midpoint(a.x, b.x), f64::midpoint(a.y, b.y));
            let center = Point::new(f64::midpoint(left.x, tip.x), f64::midpoint(left.y, tip.y));
            let axis = Point::new(tip.x - left.x, tip.y - left.y);
            let reflected = axis.x * (b.y - a.y) < axis.y * (b.x - a.x);
            let mut mark = new_oriented_mark(
                target,
                center,
                width,
                axis.y.atan2(axis.x),
                reflected,
                source.stroke,
                source.stroke_width,
            )?;
            mark.rotation = source.rotation;
            mark
        } else {
            let bounds = bracket_geometry_bounds(source);
            new_symbol_mark(
                target,
                bounds.center(),
                bounds.width().min(bounds.height()),
                0.0,
                source.stroke,
                source.stroke_width,
            )?
        }
    } else if target == SymbolType::Bracket {
        let frame = MarkFrame::from_arrow(source)?;
        let points = [
            frame.point(-0.5, -0.5),
            frame.point(0.5, 0.0),
            frame.point(-0.5, 0.5),
        ];
        let mut bracket = crate::new_symbol_bracket(points, source.stroke, source.stroke_width)?;
        bracket.rotation = source.rotation;
        bracket.symbol_reference_width = Some(frame.axis.x.hypot(frame.axis.y));
        bracket
    } else {
        let mut mark = source.clone();
        mark.linear_kind = target.linear_kind();
        mark
    };
    next.opacity = source.opacity;
    Some(next)
}
