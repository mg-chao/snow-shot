use crate::{
    ArrowPatch, ArrowState, ElementId, ElementKind, FillStyle, FixedPointBinding,
    arrow_engine as editing, arrow_geom as geometry, arrow_render_core as rendering,
};
use serde::{Deserialize, Serialize};
use snow_draw_engine_core::arrow::{
    ArrowEndpointPosition, ArrowPathCommand, ArrowType, Arrowhead, ArrowheadFillMode,
    ArrowheadRenderPrimitive, CurvePathOp, FixedSegment, StrokeStyle,
};
use snow_draw_engine_core::{ColorRgba8, DrawRect, ErrorCode, Point};

pub const DEFAULT_ARROW_MAX_COORDINATE: f64 = 1e6;
const ELBOW_ARROW_CORNER_RADIUS: f64 = 16.0;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub enum LinearElementKind {
    #[default]
    Arrow,
    Line,
    PenHighlight,
    Distance,
    Angle,
    Bracket,
    CheckMark,
    Cross,
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct ArrowEndpointBinding {
    pub element_id: ElementId,
    pub fixed_point: [f64; 2],
    pub mode: snow_draw_engine_core::arrow::BindMode,
}

impl ArrowEndpointBinding {
    pub(crate) fn from_fixed_point_binding(binding: &FixedPointBinding) -> Self {
        Self {
            element_id: binding.element_id,
            fixed_point: binding.fixed_point,
            mode: binding.mode,
        }
    }

    pub(crate) fn to_fixed_point_binding(&self) -> FixedPointBinding {
        FixedPointBinding {
            element_id: self.element_id,
            fixed_point: self.fixed_point,
            mode: self.mode,
        }
    }
}

impl From<ArrowEndpointBinding> for FixedPointBinding {
    fn from(binding: ArrowEndpointBinding) -> Self {
        binding.to_fixed_point_binding()
    }
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct ArrowData {
    pub linear_kind: LinearElementKind,
    #[serde(default, skip_serializing_if = "crate::CanvasAxes::is_identity")]
    pub label_axes: crate::CanvasAxes,
    /// Width carried through a type-only switch from a fixed-ratio mark to a bracket.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub symbol_reference_width: Option<f64>,
    /// A fixed mark's local Y axis points clockwise from its stored X axis unless reflected.
    #[serde(default, skip_serializing_if = "std::ops::Not::not")]
    pub symbol_reflected: bool,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub distance: Option<crate::DistanceAnnotation>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub angle: Option<crate::AngleAnnotation>,
    /// Optional text owned by this arrow. Labels are ordinary text records so the
    /// host renderer remains the authority for fonts and exact text layout.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub text_element_id: Option<ElementId>,
    /// Fraction of the rendered arrow path occupied by the label. Older arrows
    /// retain the original middle-vertex placement until the label is dragged.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub text_path_fraction: Option<f64>,
    pub x: f64,
    pub y: f64,
    pub width: f64,
    pub height: f64,
    /// The accumulated canvas rotation transform applied to this arrow, in radians.
    ///
    /// Arrow points remain stored in their rendered canvas positions. Keeping the
    /// angle separately preserves the transform after a selection edit commits.
    pub rotation: f64,
    pub points: Vec<[f64; 2]>,
    pub start_binding: Option<ArrowEndpointBinding>,
    pub end_binding: Option<ArrowEndpointBinding>,
    pub start_arrowhead: Option<Arrowhead>,
    pub end_arrowhead: Option<Arrowhead>,
    pub arrow_type: ArrowType,
    #[serde(default)]
    pub arrow_shaft_type: snow_draw_engine_core::arrow::ArrowShaftType,
    #[serde(
        default = "snow_draw_engine_core::arrow::default_arrow_ratio",
        deserialize_with = "snow_draw_engine_core::arrow::deserialize_arrow_ratio"
    )]
    pub arrow_ratio: f64,
    pub fixed_segments: Option<Vec<FixedSegment>>,
    pub start_is_special: Option<bool>,
    pub end_is_special: Option<bool>,
    pub stroke: ColorRgba8,
    pub stroke_width: f64,
    pub stroke_style: StrokeStyle,
    #[serde(default)]
    pub stroke_rendering_style: snow_draw_engine_core::arrow::StrokeRenderingStyle,
    #[serde(default)]
    pub stroke_rendering_seed: u32,
    pub fill: ColorRgba8,
    pub fill_style: FillStyle,
    pub opacity: f64,
    #[serde(default = "snow_draw_engine_core::arrow::default_arrow_outline_color")]
    pub arrow_outline_color: ColorRgba8,
    #[serde(
        default,
        deserialize_with = "snow_draw_engine_core::arrow::deserialize_arrow_outline_width"
    )]
    pub arrow_outline_width: f64,
}

impl ArrowData {
    pub fn from_global_points(
        points: &[Point<f64>],
        stroke: ColorRgba8,
        stroke_width: f64,
        stroke_style: StrokeStyle,
        arrow_type: ArrowType,
        start_arrowhead: Option<Arrowhead>,
        end_arrowhead: Option<Arrowhead>,
    ) -> Option<Self> {
        if points.len() < 2 {
            return None;
        }
        let normalized = geometry::normalize_arrow_from_global_points(
            &points
                .iter()
                .map(|point| [point.x, point.y])
                .collect::<Vec<_>>(),
            DEFAULT_ARROW_MAX_COORDINATE,
        );
        Some(Self {
            arrow_outline_color: snow_draw_engine_core::arrow::default_arrow_outline_color(),
            arrow_outline_width: 0.0,
            stroke_rendering_seed: 0,
            stroke_rendering_style: Default::default(),
            linear_kind: LinearElementKind::Arrow,
            label_axes: Default::default(),
            symbol_reference_width: None,
            symbol_reflected: false,
            distance: None,
            angle: None,
            text_element_id: None,
            text_path_fraction: None,
            x: normalized.x,
            y: normalized.y,
            width: normalized.width,
            height: normalized.height,
            rotation: 0.0,
            points: normalized.points,
            start_binding: None,
            end_binding: None,
            start_arrowhead,
            end_arrowhead,
            arrow_type,
            arrow_shaft_type: Default::default(),
            arrow_ratio: 1.0,
            fixed_segments: None,
            start_is_special: None,
            end_is_special: None,
            stroke,
            stroke_width,
            stroke_style,
            fill: ColorRgba8::default(),
            fill_style: FillStyle::Solid,
            opacity: 1.0,
        })
    }

    pub fn into_line(mut self, fill: ColorRgba8, fill_style: FillStyle) -> Self {
        self.linear_kind = LinearElementKind::Line;
        self.distance = None;
        self.angle = None;
        self.start_arrowhead = None;
        self.end_arrowhead = None;
        self.arrow_type = normalized_line_arrow_type(self.arrow_type);
        self.fill = fill;
        self.fill_style = fill_style;
        self
    }

    pub fn into_pen_highlight(mut self) -> Self {
        self.linear_kind = LinearElementKind::PenHighlight;
        self.distance = None;
        self.angle = None;
        self.start_arrowhead = None;
        self.end_arrowhead = None;
        self.arrow_type = ArrowType::Straight;
        self.stroke_style = StrokeStyle::Solid;
        self.stroke_rendering_style = Default::default();
        self.fill = ColorRgba8::default();
        self.fill_style = FillStyle::Solid;
        self.start_binding = None;
        self.end_binding = None;
        self.fixed_segments = None;
        self.start_is_special = None;
        self.end_is_special = None;
        self
    }

    pub fn inherit_linear_metadata_from(&mut self, source: &Self) {
        self.stroke_rendering_style = source.stroke_rendering_style;
        self.stroke_rendering_seed = source.stroke_rendering_seed;
        self.linear_kind = source.linear_kind;
        self.label_axes = source.label_axes;
        self.symbol_reference_width = source.symbol_reference_width;
        self.symbol_reflected = source.symbol_reflected;
        self.distance = source.distance;
        self.angle = source.angle;
        self.text_element_id = source.text_element_id;
        self.text_path_fraction = source.text_path_fraction;
        self.arrow_shaft_type = source.arrow_shaft_type;
        self.arrow_ratio = snow_draw_engine_core::arrow::normalize_arrow_ratio(source.arrow_ratio);
        self.arrow_outline_color = source.arrow_outline_color;
        self.arrow_outline_width =
            snow_draw_engine_core::arrow::normalize_arrow_outline_width(source.arrow_outline_width);
        self.fill = source.fill;
        self.fill_style = source.fill_style;
        self.opacity = source.opacity;
        if self.is_line() || self.is_pen_highlight() {
            self.start_arrowhead = None;
            self.end_arrowhead = None;
            self.arrow_type = if self.is_pen_highlight() {
                ArrowType::Straight
            } else {
                normalized_line_arrow_type(self.arrow_type)
            };
        }
    }

    pub fn element_kind(&self) -> ElementKind {
        match self.linear_kind {
            LinearElementKind::Arrow => ElementKind::Arrow,
            LinearElementKind::Line => ElementKind::Line,
            LinearElementKind::PenHighlight => ElementKind::PenHighlight,
            LinearElementKind::Distance => ElementKind::Distance,
            LinearElementKind::Angle => ElementKind::Angle,
            LinearElementKind::Bracket
            | LinearElementKind::CheckMark
            | LinearElementKind::Cross => ElementKind::Bracket,
        }
    }

    pub fn is_distance(&self) -> bool {
        self.linear_kind == LinearElementKind::Distance
    }

    pub fn is_bracket(&self) -> bool {
        self.linear_kind == LinearElementKind::Bracket
    }

    pub fn is_angle(&self) -> bool {
        self.linear_kind == LinearElementKind::Angle
    }

    pub fn is_generated_annotation(&self) -> bool {
        self.is_distance() || self.is_angle()
    }

    /// Linear annotations share selection appearance, including brackets without labels.
    pub fn is_linear_annotation(&self) -> bool {
        self.is_generated_annotation() || self.symbol_type().is_some()
    }

    pub fn is_regular_arrow(&self) -> bool {
        self.linear_kind == LinearElementKind::Arrow
    }

    pub fn is_line(&self) -> bool {
        self.linear_kind == LinearElementKind::Line
    }

    pub fn fill_path_is_closed(&self) -> bool {
        self.is_line() && path_is_closed_with_tolerance(&arrow_visual_points(self), 1e-9)
    }

    pub fn is_pen_highlight(&self) -> bool {
        self.linear_kind == LinearElementKind::PenHighlight
    }

    pub fn start(&self) -> Point<f64> {
        arrow_point_global(self, 0).unwrap_or_default()
    }

    pub fn end(&self) -> Point<f64> {
        arrow_point_global(self, self.points.len().saturating_sub(1)).unwrap_or_default()
    }

    pub fn global_points(&self) -> Vec<Point<f64>> {
        arrow_global_points(self)
    }

    pub fn is_elbow(&self) -> bool {
        self.arrow_type.is_elbow()
    }

    pub fn is_curve(&self) -> bool {
        self.arrow_type.is_curve()
    }

    fn curve_tension(&self) -> f64 {
        1.0
    }

    pub fn start_element_binding(&self) -> Option<ArrowEndpointBinding> {
        self.start_binding.clone()
    }

    pub fn end_element_binding(&self) -> Option<ArrowEndpointBinding> {
        self.end_binding.clone()
    }

    pub fn set_start_element_binding(&mut self, binding: Option<ArrowEndpointBinding>) {
        self.start_binding = binding;
    }

    pub fn set_end_element_binding(&mut self, binding: Option<ArrowEndpointBinding>) {
        self.end_binding = binding;
    }

    pub fn bound_element_ids(&self) -> Vec<ElementId> {
        let mut ids = Vec::new();
        for id in [
            self.start_element_binding()
                .map(|binding| binding.element_id),
            self.end_element_binding().map(|binding| binding.element_id),
        ]
        .into_iter()
        .flatten()
        {
            if !ids.contains(&id) {
                ids.push(id);
            }
        }
        ids
    }

    pub fn path_commands(&self) -> Vec<ArrowPathCommand> {
        if self.is_fixed_symbol() {
            return crate::mark_path_commands(self);
        }
        if self.is_bracket() {
            return crate::bracket_path_commands(self);
        }
        if self.is_angle() {
            return crate::angle::angle_path_commands(self);
        }
        if self.is_elbow() {
            return rendering::generate_elbow_arrow_path_commands(
                &self
                    .global_points()
                    .iter()
                    .map(|point| [point.x, point.y])
                    .collect::<Vec<_>>(),
                ELBOW_ARROW_CORNER_RADIUS,
            );
        }

        let global_points = self.global_points();
        if self.is_curve() {
            return curve_path_commands(
                &global_points,
                self.curve_tension(),
                false,
                self.fixed_segments.as_deref(),
            );
        }
        linear_path_commands(&global_points)
    }

    pub(crate) fn apply_patch(&self, patch: &ArrowPatch) -> Self {
        let points = patch.points.clone().unwrap_or_else(|| self.points.clone());
        Self {
            arrow_outline_color: self.arrow_outline_color,
            arrow_outline_width: self.arrow_outline_width,
            stroke_rendering_seed: self.stroke_rendering_seed,
            stroke_rendering_style: self.stroke_rendering_style,
            linear_kind: self.linear_kind,
            label_axes: self.label_axes,
            symbol_reference_width: self.symbol_reference_width,
            symbol_reflected: self.symbol_reflected,
            distance: self.distance,
            angle: self.angle,
            text_element_id: self.text_element_id,
            text_path_fraction: self.text_path_fraction,
            x: patch.x.unwrap_or(self.x),
            y: patch.y.unwrap_or(self.y),
            width: patch.width.unwrap_or(self.width),
            height: patch.height.unwrap_or(self.height),
            rotation: self.rotation,
            points,
            start_binding: match &patch.start_binding {
                Some(binding) => binding
                    .as_ref()
                    .map(ArrowEndpointBinding::from_fixed_point_binding),
                None => self.start_binding.clone(),
            },
            end_binding: match &patch.end_binding {
                Some(binding) => binding
                    .as_ref()
                    .map(ArrowEndpointBinding::from_fixed_point_binding),
                None => self.end_binding.clone(),
            },
            start_arrowhead: self.start_arrowhead,
            end_arrowhead: self.end_arrowhead,
            arrow_type: self.arrow_type,
            arrow_shaft_type: self.arrow_shaft_type,
            arrow_ratio: self.arrow_ratio,
            fixed_segments: match &patch.fixed_segments {
                Some(segments) => segments.clone(),
                None => self.fixed_segments.clone(),
            },
            start_is_special: match patch.start_is_special {
                Some(value) => value,
                None => self.start_is_special,
            },
            end_is_special: match patch.end_is_special {
                Some(value) => value,
                None => self.end_is_special,
            },
            stroke: self.stroke,
            stroke_width: self.stroke_width,
            stroke_style: self.stroke_style,
            fill: self.fill,
            fill_style: self.fill_style,
            opacity: self.opacity,
        }
    }
}

fn normalized_line_arrow_type(arrow_type: ArrowType) -> ArrowType {
    match arrow_type {
        ArrowType::Straight | ArrowType::Curve => arrow_type,
        ArrowType::Elbow => ArrowType::Curve,
    }
}

impl ArrowState {
    pub(crate) fn from_arrow_data(id: ElementId, arrow: &ArrowData) -> Self {
        Self {
            id,
            x: arrow.x,
            y: arrow.y,
            width: arrow.width,
            height: arrow.height,
            points: arrow.points.clone(),
            start_binding: arrow
                .start_binding
                .as_ref()
                .map(ArrowEndpointBinding::to_fixed_point_binding),
            end_binding: arrow
                .end_binding
                .as_ref()
                .map(ArrowEndpointBinding::to_fixed_point_binding),
            start_arrowhead: arrow.start_arrowhead,
            end_arrowhead: arrow.end_arrowhead,
            elbowed: arrow.is_elbow(),
            fixed_segments: arrow.fixed_segments.clone(),
            start_is_special: arrow.start_is_special,
            end_is_special: arrow.end_is_special,
        }
    }
}

pub(crate) fn apply_arrow_patch(arrow: &ArrowData, patch: &ArrowPatch) -> ArrowData {
    arrow.apply_patch(patch)
}

fn arrow_point_global(arrow: &ArrowData, index: usize) -> Option<Point<f64>> {
    let point = arrow.points.get(index)?;
    Some(Point::new(arrow.x + point[0], arrow.y + point[1]))
}

fn arrow_global_points(arrow: &ArrowData) -> Vec<Point<f64>> {
    arrow
        .points
        .iter()
        .map(|point| Point::new(arrow.x + point[0], arrow.y + point[1]))
        .collect()
}

pub fn arrow_is_degenerate(arrow: &ArrowData) -> bool {
    if arrow.is_bracket() {
        return crate::bracket_segments(arrow).is_none();
    }
    if arrow.is_fixed_symbol() {
        return crate::mark_segments(arrow).is_none();
    }
    if arrow.is_angle() {
        return crate::angle_geometry(arrow).is_none();
    }
    if arrow.points.len() < 2 {
        return true;
    }

    !arrow
        .points
        .windows(2)
        .any(|segment| point_arrays_distance(segment[0], segment[1]) > 1e-6)
}

pub fn arrow_length(arrow: &ArrowData) -> f64 {
    if let Some(segments) = crate::mark_segments(arrow) {
        return segments
            .into_iter()
            .map(|[a, b]| point_distance(a, b))
            .sum();
    }
    arrow_visual_points(arrow)
        .windows(2)
        .map(|segment| point_distance(segment[0], segment[1]))
        .sum()
}

/// Unmoved labels use Excalidraw's middle vertex or middle segment. Dragged
/// labels follow their stored fraction of the rendered path.
pub fn arrow_text_anchor(arrow: &ArrowData) -> Point<f64> {
    if arrow.is_angle()
        && let Some(label) = crate::angle_label(arrow, None)
    {
        return label.center;
    }
    if !arrow.is_generated_annotation()
        && let Some(fraction) = arrow.text_path_fraction
        && let Some(point) = arrow_text_path_point(arrow, fraction)
    {
        return point;
    }
    let points = arrow.global_points();
    if points.is_empty() {
        return Point::new(arrow.x, arrow.y);
    }
    let middle = points.len() / 2;
    if points.len() % 2 == 1 {
        return points[middle];
    }
    if arrow.is_curve() && points.len() >= 3 {
        let segments = curve_bezier_segments(
            &points,
            arrow.curve_tension(),
            false,
            arrow.fixed_segments.as_deref(),
        );
        if let Some(segment) = segments.get(middle - 1) {
            let total = label_curve_length(segment, 1.0);
            if total > 1e-9 {
                let (mut low, mut high) = (0.0, 1.0);
                let mut t = 0.5;
                for _ in 0..24 {
                    let length = label_curve_length(segment, t);
                    if (length - total * 0.5).abs() <= total * 0.00001 {
                        break;
                    }
                    if length < total * 0.5 {
                        low = t;
                    } else {
                        high = t;
                    }
                    t = f64::midpoint(low, high);
                }
                return point_at_bezier(segment[0], segment[1], segment[2], segment[3], t);
            }
        }
    }
    Point::new(
        f64::midpoint(points[middle - 1].x, points[middle].x),
        f64::midpoint(points[middle - 1].y, points[middle].y),
    )
}

fn arrow_text_path_points(arrow: &ArrowData) -> Vec<Point<f64>> {
    crate::arrow_shaft::flatten(arrow.path_commands())
        .into_iter()
        .map(|point| Point::new(point[0], point[1]))
        .collect()
}

fn arrow_text_path_point(arrow: &ArrowData, fraction: f64) -> Option<Point<f64>> {
    let points = arrow_text_path_points(arrow);
    let total: f64 = points
        .windows(2)
        .map(|segment| point_distance(segment[0], segment[1]))
        .sum();
    if total <= 1e-9 {
        return points.first().copied();
    }
    let distance = fraction.clamp(0.0, 1.0) * total;
    let mut passed = 0.0;
    for segment in points.windows(2) {
        let length = point_distance(segment[0], segment[1]);
        if passed + length >= distance {
            let t = ((distance - passed) / length).clamp(0.0, 1.0);
            return Some(Point::new(
                segment[0].x + (segment[1].x - segment[0].x) * t,
                segment[0].y + (segment[1].y - segment[0].y) * t,
            ));
        }
        passed += length;
    }
    points.last().copied()
}

/// Project a drag point onto the rendered centerline and return its path fraction.
pub fn arrow_text_path_fraction_at(arrow: &ArrowData, point: Point<f64>) -> Option<f64> {
    let points = arrow_text_path_points(arrow);
    let total: f64 = points
        .windows(2)
        .map(|segment| point_distance(segment[0], segment[1]))
        .sum();
    if total <= 1e-9 {
        return None;
    }
    let mut passed = 0.0;
    let mut closest = (f64::INFINITY, 0.0);
    for segment in points.windows(2) {
        let dx = segment[1].x - segment[0].x;
        let dy = segment[1].y - segment[0].y;
        let squared_length = dx * dx + dy * dy;
        if squared_length <= 1e-18 {
            continue;
        }
        let length = squared_length.sqrt();
        let t = (((point.x - segment[0].x) * dx + (point.y - segment[0].y) * dy) / squared_length)
            .clamp(0.0, 1.0);
        let distance =
            (point.x - segment[0].x - t * dx).powi(2) + (point.y - segment[0].y - t * dy).powi(2);
        if distance < closest.0 {
            closest = (distance, (passed + length * t) / total);
        }
        passed += length;
    }
    Some(closest.1)
}

fn label_curve_length(points: &[Point<f64>; 4], end: f64) -> f64 {
    // Simpson integration of the cubic's speed, in canvas coordinates. The
    // fixed work bound keeps label placement deterministic during pointer moves.
    let speed = |t: f64| {
        let u = 1.0 - t;
        let component = |a: f64, b: f64, c: f64, d: f64| {
            3.0 * (u * u * (b - a) + 2.0 * u * t * (c - b) + t * t * (d - c))
        };
        component(points[0].x, points[1].x, points[2].x, points[3].x).hypot(component(
            points[0].y,
            points[1].y,
            points[2].y,
            points[3].y,
        ))
    };
    let step = end / 64.0;
    let sum = (1..64).fold(speed(0.0) + speed(end), |sum, i| {
        sum + speed(f64::from(i) * step) * if i % 2 == 0 { 2.0 } else { 4.0 }
    });
    sum * step / 3.0
}

pub fn arrow_text_max_width(arrow: &ArrowData, font_size: f64) -> f64 {
    if arrow.is_generated_annotation() {
        f64::MAX
    } else {
        (arrow.width * 0.7).max(font_size * 11.0)
    }
}

pub fn arrow_segment_midpoints(arrow: &ArrowData) -> Vec<(usize, Point<f64>)> {
    if arrow.symbol_type().is_some() {
        return Vec::new();
    }
    if arrow.is_angle() {
        return Vec::new();
    }
    let global_points = arrow_global_points(arrow);
    if arrow.is_curve() && global_points.len() >= 3 {
        return curve_bezier_segments(
            &global_points,
            arrow.curve_tension(),
            false,
            arrow.fixed_segments.as_deref(),
        )
        .into_iter()
        .enumerate()
        .map(|(index, [start, control_1, control_2, end])| {
            (
                index + 1,
                point_at_bezier(start, control_1, control_2, end, 0.5),
            )
        })
        .collect();
    }
    global_points
        .windows(2)
        .enumerate()
        .map(|(index, segment)| {
            (
                index + 1,
                Point::new(
                    f64::midpoint(segment[0].x, segment[1].x),
                    f64::midpoint(segment[0].y, segment[1].y),
                ),
            )
        })
        .collect()
}

pub fn validate_arrow(arrow: &ArrowData) -> Result<(), ErrorCode> {
    if !arrow.label_axes.is_valid() {
        return Err(ErrorCode::InvalidArgument);
    }
    if (arrow.symbol_reflected && !arrow.is_fixed_symbol())
        || arrow
            .symbol_reference_width
            .is_some_and(|width| !arrow.is_bracket() || !width.is_finite() || width <= 0.0)
    {
        return Err(ErrorCode::InvalidArgument);
    }
    if arrow.symbol_type().is_some()
        && ((arrow.is_bracket() && crate::bracket_segments(arrow).is_none())
            || (arrow.is_fixed_symbol() && crate::mark_segments(arrow).is_none())
            || arrow.arrow_type != ArrowType::Straight
            || arrow.start_arrowhead.is_some()
            || arrow.end_arrowhead.is_some()
            || arrow.start_binding.is_some()
            || arrow.end_binding.is_some()
            || arrow.distance.is_some()
            || arrow.angle.is_some()
            || arrow.text_element_id.is_some()
            || arrow.text_path_fraction.is_some()
            || arrow.fixed_segments.is_some()
            || arrow.start_is_special.is_some()
            || arrow.end_is_special.is_some()
            || arrow.arrow_shaft_type != snow_draw_engine_core::arrow::ArrowShaftType::Plain
            || arrow.stroke_style != StrokeStyle::Solid
            || arrow.fill.a != 0
            || arrow.fill_style != FillStyle::Solid
            || !arrow.stroke_width.is_finite()
            || !(1.0..=72.0).contains(&arrow.stroke_width))
    {
        return Err(ErrorCode::InvalidArgument);
    }
    if arrow.is_angle() {
        crate::validate_angle_annotation(arrow.angle.ok_or(ErrorCode::InvalidArgument)?)?;
        if arrow.points.len() != 3
            || arrow.arrow_type != ArrowType::Straight
            || arrow.start_arrowhead.is_some()
            || arrow.end_arrowhead.is_some()
            || arrow.start_binding.is_some()
            || arrow.end_binding.is_some()
            || arrow.stroke_style != StrokeStyle::Solid
            || !arrow.stroke_width.is_finite()
            || !(1.0..=72.0).contains(&arrow.stroke_width)
            || arrow.fill.a != 0
            || arrow.fill_style != FillStyle::Solid
            || arrow.arrow_shaft_type != snow_draw_engine_core::arrow::ArrowShaftType::Plain
            || arrow.fixed_segments.is_some()
            || arrow.start_is_special.is_some()
            || arrow.end_is_special.is_some()
            || arrow.text_path_fraction.is_some()
            || crate::angle_geometry(arrow).is_none()
        {
            return Err(ErrorCode::InvalidArgument);
        }
    } else if arrow.angle.is_some() {
        return Err(ErrorCode::InvalidArgument);
    }
    if arrow.is_distance() {
        crate::validate_distance_annotation(arrow.distance.ok_or(ErrorCode::InvalidArgument)?)?;
        if arrow.points.len() != 2
            || arrow.arrow_type != ArrowType::Straight
            || arrow.start_arrowhead != arrow.end_arrowhead
            || !arrow.arrow_ratio.is_finite()
            || !(0.5..=3.0).contains(&arrow.arrow_ratio)
            || arrow.start_binding.is_some()
            || arrow.end_binding.is_some()
            || !arrow.stroke_width.is_finite()
            || !(1.0..=72.0).contains(&arrow.stroke_width)
            || crate::distance_value(arrow).is_none()
        {
            return Err(ErrorCode::InvalidArgument);
        }
    } else if arrow.distance.is_some() {
        return Err(ErrorCode::InvalidArgument);
    }
    if !arrow.arrow_outline_width.is_finite() || !(0.0..=72.0).contains(&arrow.arrow_outline_width)
    {
        return Err(ErrorCode::InvalidArgument);
    }
    let scalar_fields = [
        arrow.x,
        arrow.y,
        arrow.width,
        arrow.height,
        arrow.rotation,
        arrow.stroke_width,
        arrow.opacity,
    ];
    if scalar_fields
        .iter()
        .any(|value| !value.is_finite() || (*value < 0.0 && value == &arrow.stroke_width))
    {
        return Err(ErrorCode::InvalidArgument);
    }
    if arrow.stroke_width < 0.0
        || arrow.opacity < 0.0
        || arrow.opacity > 1.0
        || arrow
            .text_path_fraction
            .is_some_and(|fraction| !fraction.is_finite() || !(0.0..=1.0).contains(&fraction))
        || arrow
            .points
            .iter()
            .flatten()
            .any(|value| !value.is_finite())
    {
        return Err(ErrorCode::InvalidArgument);
    }

    let report = editing::validate_arrow_invariant(&ArrowState::from_arrow_data(
        ElementId::default(),
        arrow,
    ));
    if !report.valid {
        return Err(ErrorCode::InvalidArgument);
    }
    Ok(())
}

/// Ink overflow is independent of the centerline used for binding and editing.
pub fn arrow_paint_bounds(arrow: &ArrowData) -> DrawRect {
    let bounds = arrow_bounds(arrow);
    let outset = arrow_stroke_rendering_outset(arrow) + arrow_outline_outset(arrow);
    DrawRect::new(
        bounds.min_x - outset,
        bounds.min_y - outset,
        bounds.max_x + outset,
        bounds.max_y + outset,
    )
}

pub fn arrow_outline_outset(arrow: &ArrowData) -> f64 {
    if arrow.is_regular_arrow() && arrow.arrow_outline_color.a != 0 && arrow.stroke_width > 0.0 {
        snow_draw_engine_core::arrow::normalize_arrow_outline_width(arrow.arrow_outline_width) / 2.0
    } else {
        0.0
    }
}

fn arrow_stroke_rendering_outset(arrow: &ArrowData) -> f64 {
    if !(arrow.is_regular_arrow() || arrow.is_line())
        || (arrow.stroke.a == 0 && arrow_outline_outset(arrow) == 0.0)
        || arrow.stroke_width <= 0.0
    {
        return 0.0;
    }
    snow_draw_engine_core::arrow::stroke_rendering_outset(arrow.stroke_rendering_style, f64::MAX)
}

pub fn arrow_bounds(arrow: &ArrowData) -> DrawRect {
    if arrow.is_bracket() {
        return crate::bracket_bounds(arrow);
    }
    if let Some(segments) = crate::mark_segments(arrow) {
        let radius = arrow.stroke_width.max(0.0) * 0.5;
        return segments
            .into_iter()
            .flatten()
            .map(|p| union_point_bounds(None, p, radius))
            .reduce(union_draw_rect)
            .unwrap_or_default();
    }
    let mut global_points = arrow_visual_points(arrow);
    if let Some(shaft) = crate::tapered_arrow_geometry(arrow) {
        global_points.extend(
            shaft
                .contours
                .iter()
                .flatten()
                .map(|p| Point::new(p[0], p[1])),
        );
    }
    let half_stroke = arrow.stroke_width.max(0.0) / 2.0;

    if let Some(arc_bounds) = crate::angle::angle_arc_bounds(arrow) {
        global_points.push(Point::new(arc_bounds.min_x, arc_bounds.min_y));
        global_points.push(Point::new(arc_bounds.max_x, arc_bounds.max_y));
    }

    let mut bounds = global_points
        .iter()
        .fold(None, |bounds, point| {
            Some(union_point_bounds(bounds, *point, half_stroke))
        })
        .unwrap_or_default();

    for primitive in arrowhead_render_primitives(arrow, ArrowEndpointPosition::Start) {
        bounds = union_draw_rect(bounds, arrowhead_primitive_bounds(&primitive, half_stroke));
    }
    for primitive in arrowhead_render_primitives(arrow, ArrowEndpointPosition::End) {
        bounds = union_draw_rect(bounds, arrowhead_primitive_bounds(&primitive, half_stroke));
    }
    bounds
}

pub fn arrow_hit_test(arrow: &ArrowData, point: Point<f64>, hit_tolerance: f64) -> bool {
    if arrow.is_fixed_symbol() {
        return arrow.stroke.a != 0
            && arrow.opacity > 0.0
            && crate::mark_segments(arrow).is_some_and(|segments| {
                segments.into_iter().any(|[a, b]| {
                    distance_point_to_segment(point, a, b)
                        <= arrow.stroke_width * 0.5 + hit_tolerance.max(0.0)
                })
            });
    }
    if arrow.is_bracket() {
        return crate::bracket_hit_test(arrow, point, hit_tolerance);
    }
    let hit_tolerance =
        hit_tolerance.max(0.0) + arrow_stroke_rendering_outset(arrow) + arrow_outline_outset(arrow);
    if arrow_is_degenerate(arrow) {
        return false;
    }

    let global_points = arrow_visual_points(arrow);
    if arrow.is_line()
        && arrow.fill_style.is_visible(arrow.fill)
        && arrow.opacity > 0.0
        && arrow.fill_path_is_closed()
        && point_in_polygon(&global_points, point)
    {
        return true;
    }

    if (arrow.stroke.a == 0 && arrow_outline_outset(arrow) == 0.0) || arrow.stroke_width <= 0.0 {
        return false;
    }

    let threshold = arrow.stroke_width / 2.0 + hit_tolerance.max(0.0);
    if crate::angle::angle_arc_hit_test(arrow, point, threshold) {
        return true;
    }
    if let Some(shaft) = crate::tapered_arrow_geometry(arrow) {
        let hit = shaft.contours.iter().any(|contour| {
            let polygon: Vec<_> = contour.iter().map(|p| Point::new(p[0], p[1])).collect();
            (!shaft.hollow && point_in_polygon(&polygon, point))
                || polygon
                    .iter()
                    .zip(polygon.iter().cycle().skip(1))
                    .take(polygon.len())
                    .any(|(&a, &b)| distance_point_to_segment(point, a, b) <= threshold)
        });
        return hit
            || shaft
                .arrowhead_primitives
                .iter()
                .any(|p| arrowhead_primitive_hit_test(p, point, threshold));
    }

    if global_points
        .windows(2)
        .any(|segment| distance_point_to_segment(point, segment[0], segment[1]) <= threshold)
    {
        return true;
    }

    arrowhead_render_primitives(arrow, ArrowEndpointPosition::Start)
        .into_iter()
        .chain(arrowhead_render_primitives(
            arrow,
            ArrowEndpointPosition::End,
        ))
        .any(|primitive| arrowhead_primitive_hit_test(&primitive, point, threshold))
}

fn path_is_closed_with_tolerance(points: &[Point<f64>], tolerance: f64) -> bool {
    points.len() > 3
        && points
            .first()
            .zip(points.last())
            .is_some_and(|(first, last)| {
                let dx = first.x - last.x;
                let dy = first.y - last.y;
                dx * dx + dy * dy <= tolerance * tolerance
            })
}

fn arrow_curve_ops(arrow: &ArrowData) -> Vec<CurvePathOp> {
    let global_points = arrow_global_points(arrow);
    if arrow.is_curve() {
        return curve_curve_ops(
            &global_points,
            arrow.curve_tension(),
            false,
            arrow.fixed_segments.as_deref(),
        );
    }
    linear_curve_ops(&global_points)
}

pub fn arrowhead_render_primitives(
    arrow: &ArrowData,
    position: ArrowEndpointPosition,
) -> Vec<ArrowheadRenderPrimitive> {
    let arrowhead = match position {
        ArrowEndpointPosition::Start => arrow.start_arrowhead,
        ArrowEndpointPosition::End => arrow.end_arrowhead,
    };
    let Some(arrowhead) = arrowhead else {
        return Vec::new();
    };

    rendering::get_arrowhead_render_primitives(&rendering::ArrowheadRenderPrimitivesInput {
        arrow_ratio: arrow.arrow_ratio,
        arrow_points: arrow
            .global_points()
            .iter()
            .map(|point| [point.x, point.y])
            .collect(),
        stroke_width: arrow.stroke_width,
        curve_ops: arrow_curve_ops(arrow),
        position,
        arrowhead,
        stroke_style: arrow.stroke_style,
    })
}

fn cubic_line_controls(start: Point<f64>, end: Point<f64>) -> [Point<f64>; 2] {
    [
        Point::new(
            start.x + (end.x - start.x) / 3.0,
            start.y + (end.y - start.y) / 3.0,
        ),
        Point::new(
            start.x + (end.x - start.x) * (2.0 / 3.0),
            start.y + (end.y - start.y) * (2.0 / 3.0),
        ),
    ]
}

fn linear_curve_ops(points: &[Point<f64>]) -> Vec<CurvePathOp> {
    let Some(first) = points.first().copied() else {
        return Vec::new();
    };

    let mut ops = vec![CurvePathOp {
        op: "move".to_owned(),
        data: vec![first.x, first.y],
    }];
    for segment in points.windows(2) {
        let [control_1, control_2] = cubic_line_controls(segment[0], segment[1]);
        ops.push(CurvePathOp {
            op: "bcurveTo".to_owned(),
            data: vec![
                control_1.x,
                control_1.y,
                control_2.x,
                control_2.y,
                segment[1].x,
                segment[1].y,
            ],
        });
    }
    ops
}

fn curve_curve_ops(
    points: &[Point<f64>],
    tension: f64,
    use_open_endpoint_phantom_points: bool,
    fixed_segments: Option<&[FixedSegment]>,
) -> Vec<CurvePathOp> {
    let Some(first) = points.first().copied() else {
        return Vec::new();
    };

    let mut ops = vec![CurvePathOp {
        op: "move".to_owned(),
        data: vec![first.x, first.y],
    }];
    for [start, control_1, control_2, end] in curve_bezier_segments(
        points,
        tension,
        use_open_endpoint_phantom_points,
        fixed_segments,
    ) {
        ops.push(CurvePathOp {
            op: "bcurveTo".to_owned(),
            data: vec![
                control_1.x,
                control_1.y,
                control_2.x,
                control_2.y,
                end.x,
                end.y,
            ],
        });
        let _ = start;
    }
    ops
}

fn curve_bezier_segments(
    points: &[Point<f64>],
    tension: f64,
    use_open_endpoint_phantom_points: bool,
    fixed_segments: Option<&[FixedSegment]>,
) -> Vec<[Point<f64>; 4]> {
    if points.len() < 2 {
        return Vec::new();
    }
    let mut fixed_segment_mask = vec![false; points.len()];
    for segment in fixed_segments.into_iter().flatten() {
        if let Some(fixed) = fixed_segment_mask.get_mut(segment.index) {
            *fixed = true;
        }
    }

    let closed = points.len() >= 4 && points.first() == points.last();
    if closed {
        let unique = &points[..points.len() - 1];
        let count = unique.len();
        let mut segments = Vec::with_capacity(count);
        for index in 0..count {
            let previous = unique[(index + count - 1) % count];
            let start = unique[index];
            let end = unique[(index + 1) % count];
            let next = unique[(index + 2) % count];
            let [control_1, control_2] = curve_segment_controls(
                previous,
                start,
                end,
                next,
                CurveSegmentContext {
                    tension,
                    fixed_segment_mask: &fixed_segment_mask,
                    segment_index: index + 1,
                    previous_segment_index: if index == 0 { count } else { index },
                    next_segment_index: if index + 2 > count { 1 } else { index + 2 },
                },
            );
            segments.push([start, control_1, control_2, end]);
        }
        return segments;
    }

    let mut segments = Vec::with_capacity(points.len().saturating_sub(1));
    let phantom_first = Point::new(
        points[0].x + (points[0].x - points[1].x),
        points[0].y + (points[0].y - points[1].y),
    );
    let last_index = points.len() - 1;
    let phantom_last = Point::new(
        points[last_index].x + (points[last_index].x - points[last_index - 1].x),
        points[last_index].y + (points[last_index].y - points[last_index - 1].y),
    );
    for index in 0..points.len() - 1 {
        let previous = if index == 0 && use_open_endpoint_phantom_points {
            phantom_first
        } else {
            points[index.saturating_sub(1)]
        };
        let start = points[index];
        let end = points[index + 1];
        let next = if index + 2 < points.len() {
            points[index + 2]
        } else if use_open_endpoint_phantom_points {
            phantom_last
        } else {
            end
        };
        let [control_1, control_2] = curve_segment_controls(
            previous,
            start,
            end,
            next,
            CurveSegmentContext {
                tension,
                fixed_segment_mask: &fixed_segment_mask,
                segment_index: index + 1,
                previous_segment_index: index,
                next_segment_index: index + 2,
            },
        );
        segments.push([start, control_1, control_2, end]);
    }
    segments
}

struct CurveSegmentContext<'a> {
    tension: f64,
    fixed_segment_mask: &'a [bool],
    segment_index: usize,
    previous_segment_index: usize,
    next_segment_index: usize,
}

fn curve_segment_controls(
    mut previous: Point<f64>,
    start: Point<f64>,
    end: Point<f64>,
    mut next: Point<f64>,
    context: CurveSegmentContext<'_>,
) -> [Point<f64>; 2] {
    let is_fixed = |index: usize| {
        context
            .fixed_segment_mask
            .get(index)
            .copied()
            .unwrap_or(false)
    };
    if is_fixed(context.segment_index) {
        return [
            Point::new(
                start.x + (end.x - start.x) / 3.0,
                start.y + (end.y - start.y) / 3.0,
            ),
            Point::new(
                start.x + (end.x - start.x) * 2.0 / 3.0,
                start.y + (end.y - start.y) * 2.0 / 3.0,
            ),
        ];
    }
    if is_fixed(context.previous_segment_index) {
        previous = start;
    }
    if is_fixed(context.next_segment_index) {
        next = end;
    }
    catmull_rom_cubic_controls(previous, start, end, next, context.tension)
}

fn catmull_rom_cubic_controls(
    previous: Point<f64>,
    start: Point<f64>,
    end: Point<f64>,
    next: Point<f64>,
    tension: f64,
) -> [Point<f64>; 2] {
    [
        Point::new(
            start.x + (end.x - previous.x) * (tension / 6.0),
            start.y + (end.y - previous.y) * (tension / 6.0),
        ),
        Point::new(
            end.x - (next.x - start.x) * (tension / 6.0),
            end.y - (next.y - start.y) * (tension / 6.0),
        ),
    ]
}

fn point_at_bezier(
    start: Point<f64>,
    control_1: Point<f64>,
    control_2: Point<f64>,
    end: Point<f64>,
    t: f64,
) -> Point<f64> {
    let one_minus_t = 1.0 - t;
    let x = one_minus_t.powi(3) * start.x
        + 3.0 * one_minus_t.powi(2) * t * control_1.x
        + 3.0 * one_minus_t * t.powi(2) * control_2.x
        + t.powi(3) * end.x;
    let y = one_minus_t.powi(3) * start.y
        + 3.0 * one_minus_t.powi(2) * t * control_1.y
        + 3.0 * one_minus_t * t.powi(2) * control_2.y
        + t.powi(3) * end.y;
    Point::new(x, y)
}

fn point_to_path_point(point: Point<f64>) -> [f64; 2] {
    [point.x, point.y]
}

fn linear_path_commands(points: &[Point<f64>]) -> Vec<ArrowPathCommand> {
    let Some(first) = points.first().copied() else {
        return Vec::new();
    };
    let mut commands = vec![ArrowPathCommand::MoveTo {
        point: point_to_path_point(first),
    }];
    commands.extend(points.iter().skip(1).map(|point| ArrowPathCommand::LineTo {
        point: point_to_path_point(*point),
    }));
    commands
}

fn curve_path_commands(
    points: &[Point<f64>],
    tension: f64,
    use_open_endpoint_phantom_points: bool,
    fixed_segments: Option<&[FixedSegment]>,
) -> Vec<ArrowPathCommand> {
    let Some(first) = points.first().copied() else {
        return Vec::new();
    };
    let mut commands = vec![ArrowPathCommand::MoveTo {
        point: point_to_path_point(first),
    }];
    for [_start, control_1, control_2, end] in curve_bezier_segments(
        points,
        tension,
        use_open_endpoint_phantom_points,
        fixed_segments,
    ) {
        commands.push(ArrowPathCommand::CubicTo {
            control_1: point_to_path_point(control_1),
            control_2: point_to_path_point(control_2),
            end: point_to_path_point(end),
        });
    }
    commands
}

fn arrow_visual_points(arrow: &ArrowData) -> Vec<Point<f64>> {
    if let Some(segments) = crate::bracket_segments(arrow) {
        let mut points = Vec::with_capacity(65);
        points.push(segments[0][0]);
        for [a, b, c, d] in segments {
            for step in 1..=16 {
                points.push(point_at_bezier(a, b, c, d, f64::from(step) / 16.0));
            }
        }
        return points;
    }
    if !arrow.is_curve() {
        return arrow_global_points(arrow);
    }
    sampled_curve_points(
        &arrow_global_points(arrow),
        16,
        arrow.curve_tension(),
        false,
        arrow.fixed_segments.as_deref(),
    )
}

fn sampled_curve_points(
    points: &[Point<f64>],
    steps_per_segment: usize,
    tension: f64,
    use_open_endpoint_phantom_points: bool,
    fixed_segments: Option<&[FixedSegment]>,
) -> Vec<Point<f64>> {
    let Some(first) = points.first().copied() else {
        return Vec::new();
    };

    let segments = curve_bezier_segments(
        points,
        tension,
        use_open_endpoint_phantom_points,
        fixed_segments,
    );
    if segments.is_empty() {
        return vec![first];
    }

    let steps_per_segment = steps_per_segment.max(1);
    let mut sampled = vec![first];
    for [start, control_1, control_2, end] in segments {
        let _ = start;
        for step in 1..=steps_per_segment {
            let t = step as f64 / steps_per_segment as f64;
            sampled.push(point_at_bezier(start, control_1, control_2, end, t));
        }
    }
    sampled
}

fn point_arrays_distance(left: [f64; 2], right: [f64; 2]) -> f64 {
    (left[0] - right[0]).hypot(left[1] - right[1])
}

fn point_distance(left: Point<f64>, right: Point<f64>) -> f64 {
    (left.x - right.x).hypot(left.y - right.y)
}

fn union_point_bounds(bounds: Option<DrawRect>, point: Point<f64>, radius: f64) -> DrawRect {
    let point_bounds = DrawRect::new(
        point.x - radius,
        point.y - radius,
        point.x + radius,
        point.y + radius,
    );
    bounds.map_or(point_bounds, |bounds| union_draw_rect(bounds, point_bounds))
}

fn union_draw_rect(left: DrawRect, right: DrawRect) -> DrawRect {
    DrawRect::new(
        left.min_x.min(right.min_x),
        left.min_y.min(right.min_y),
        left.max_x.max(right.max_x),
        left.max_y.max(right.max_y),
    )
}

fn distance_point_to_segment(point: Point<f64>, start: Point<f64>, end: Point<f64>) -> f64 {
    let dx = end.x - start.x;
    let dy = end.y - start.y;
    let length_sq = dx * dx + dy * dy;
    if length_sq <= 1e-12 {
        return ((point.x - start.x).powi(2) + (point.y - start.y).powi(2)).sqrt();
    }

    let t = (((point.x - start.x) * dx + (point.y - start.y) * dy) / length_sq).clamp(0.0, 1.0);
    let projection = Point::new(start.x + dx * t, start.y + dy * t);
    ((point.x - projection.x).powi(2) + (point.y - projection.y).powi(2)).sqrt()
}

fn arrowhead_primitive_bounds(
    primitive: &ArrowheadRenderPrimitive,
    stroke_padding: f64,
) -> DrawRect {
    match primitive {
        ArrowheadRenderPrimitive::Line(line) => DrawRect::new(
            line.from[0].min(line.to[0]) - stroke_padding,
            line.from[1].min(line.to[1]) - stroke_padding,
            line.from[0].max(line.to[0]) + stroke_padding,
            line.from[1].max(line.to[1]) + stroke_padding,
        ),
        ArrowheadRenderPrimitive::Polygon(polygon) => {
            let mut min_x = f64::INFINITY;
            let mut min_y = f64::INFINITY;
            let mut max_x = f64::NEG_INFINITY;
            let mut max_y = f64::NEG_INFINITY;
            for point in &polygon.points {
                min_x = min_x.min(point[0]);
                min_y = min_y.min(point[1]);
                max_x = max_x.max(point[0]);
                max_y = max_y.max(point[1]);
            }
            DrawRect::new(
                min_x - stroke_padding,
                min_y - stroke_padding,
                max_x + stroke_padding,
                max_y + stroke_padding,
            )
        }
        ArrowheadRenderPrimitive::Circle(circle) => {
            let radius = circle.diameter / 2.0 + stroke_padding;
            DrawRect::new(
                circle.center[0] - radius,
                circle.center[1] - radius,
                circle.center[0] + radius,
                circle.center[1] + radius,
            )
        }
    }
}

fn arrowhead_primitive_hit_test(
    primitive: &ArrowheadRenderPrimitive,
    point: Point<f64>,
    threshold: f64,
) -> bool {
    match primitive {
        ArrowheadRenderPrimitive::Line(line) => {
            distance_point_to_segment(
                point,
                Point::new(line.from[0], line.from[1]),
                Point::new(line.to[0], line.to[1]),
            ) <= threshold
        }
        ArrowheadRenderPrimitive::Polygon(polygon) => {
            let points = polygon
                .points
                .iter()
                .map(|point| Point::new(point[0], point[1]))
                .collect::<Vec<_>>();
            polygon_edges_hit(&points, point, threshold)
                || matches!(
                    polygon.fill_mode,
                    ArrowheadFillMode::Stroke | ArrowheadFillMode::Background
                ) && point_in_polygon(&points, point)
        }
        ArrowheadRenderPrimitive::Circle(circle) => {
            let center = Point::new(circle.center[0], circle.center[1]);
            let distance = ((point.x - center.x).powi(2) + (point.y - center.y).powi(2)).sqrt();
            distance <= circle.diameter / 2.0 + threshold
        }
    }
}

fn polygon_edges_hit(points: &[Point<f64>], point: Point<f64>, threshold: f64) -> bool {
    points
        .windows(2)
        .any(|segment| distance_point_to_segment(point, segment[0], segment[1]) <= threshold)
}

fn point_in_polygon(points: &[Point<f64>], point: Point<f64>) -> bool {
    if points.len() < 3 {
        return false;
    }

    let mut inside = false;
    let mut previous = points[points.len() - 1];
    for current in points {
        let intersects = ((current.y > point.y) != (previous.y > point.y))
            && (point.x
                < (previous.x - current.x) * (point.y - current.y)
                    / (previous.y - current.y + 1e-12)
                    + current.x);
        if intersects {
            inside = !inside;
        }
        previous = *current;
    }
    inside
}

#[cfg(test)]
mod line_tests {

    #[test]
    fn arrow_outline_round_trip_bounds_and_hit_testing() {
        let mut arrow = ArrowData::from_global_points(
            &[Point::new(0.0, 0.0), Point::new(100.0, 0.0)],
            ColorRgba8 {
                r: 255,
                g: 0,
                b: 0,
                a: 255,
            },
            2.0,
            StrokeStyle::Solid,
            ArrowType::Straight,
            None,
            None,
        )
        .unwrap();
        let original_bounds = arrow_paint_bounds(&arrow);
        assert!(!arrow_hit_test(&arrow, Point::new(50.0, 4.0), 0.0));
        arrow.arrow_outline_width = 8.0;
        arrow.stroke.a = 0;
        assert!(arrow_hit_test(&arrow, Point::new(50.0, 4.0), 0.0));
        assert_eq!(
            arrow_paint_bounds(&arrow).max_y,
            original_bounds.max_y + 4.0
        );
        let mut json = serde_json::to_value(&arrow).unwrap();
        assert_eq!(
            serde_json::from_value::<ArrowData>(json.clone()).unwrap(),
            arrow
        );
        json.as_object_mut().unwrap().remove("arrow_outline_width");
        json.as_object_mut().unwrap().remove("arrow_outline_color");
        let legacy: ArrowData = serde_json::from_value(json).unwrap();
        assert_eq!(legacy.arrow_outline_width, 0.0);
        assert_eq!(
            legacy.arrow_outline_color,
            snow_draw_engine_core::arrow::default_arrow_outline_color()
        );
        arrow.arrow_outline_color.a = 0;
        assert!(!arrow_hit_test(&arrow, Point::new(50.0, 4.0), 0.0));
        assert_eq!(arrow_paint_bounds(&arrow), original_bounds);
        arrow.arrow_outline_color.a = 255;
        let line = arrow.into_line(ColorRgba8::default(), FillStyle::Solid);
        assert_eq!(arrow_outline_outset(&line), 0.0);
    }

    #[test]
    fn border_fill_keeps_closed_line_interiors_unhittable() {
        let mut value = line(
            &[
                Point::new(-50.0, -40.0),
                Point::new(50.0, -40.0),
                Point::new(50.0, 40.0),
                Point::new(-50.0, 40.0),
                Point::new(-50.0, -40.0),
            ],
            ColorRgba8 {
                r: 255,
                g: 204,
                b: 199,
                a: 255,
            },
        );
        value.arrow_type = ArrowType::Straight;
        assert!(arrow_hit_test(&value, Point::default(), 0.0));
        value.fill_style = FillStyle::Border;
        assert!(!arrow_hit_test(&value, Point::default(), 0.0));
        assert!(arrow_hit_test(&value, Point::new(0.0, -40.0), 0.0));
    }

    use super::*;

    fn line(points: &[Point<f64>], fill: ColorRgba8) -> ArrowData {
        ArrowData::from_global_points(
            points,
            ColorRgba8 {
                r: 30,
                g: 30,
                b: 30,
                a: 255,
            },
            2.0,
            StrokeStyle::Dashed,
            ArrowType::Curve,
            None,
            None,
        )
        .unwrap()
        .into_line(fill, FillStyle::CrossLine)
    }

    #[test]
    fn line_conversion_preserves_supported_types_and_normalizes_elbow() {
        for (source_type, expected_type) in [
            (ArrowType::Straight, ArrowType::Straight),
            (ArrowType::Curve, ArrowType::Curve),
            (ArrowType::Elbow, ArrowType::Curve),
        ] {
            let line = ArrowData::from_global_points(
                &[Point::new(0.0, 0.0), Point::new(100.0, 50.0)],
                ColorRgba8::default(),
                2.0,
                StrokeStyle::Solid,
                source_type,
                Some(Arrowhead::Arrow),
                Some(Arrowhead::Dot),
            )
            .unwrap()
            .into_line(ColorRgba8::default(), FillStyle::Solid);

            assert!(line.is_line());
            assert_eq!(line.arrow_type, expected_type);
            assert_eq!(line.start_arrowhead, None);
            assert_eq!(line.end_arrowhead, None);
        }
    }

    #[test]
    fn inherited_line_metadata_preserves_the_recomputed_supported_type() {
        let source = line(
            &[
                Point::new(0.0, 0.0),
                Point::new(50.0, 100.0),
                Point::new(100.0, 0.0),
            ],
            ColorRgba8::default(),
        );
        let mut recomputed = ArrowData::from_global_points(
            &[Point::new(0.0, 0.0), Point::new(100.0, 100.0)],
            ColorRgba8::default(),
            2.0,
            StrokeStyle::Solid,
            ArrowType::Straight,
            Some(Arrowhead::Arrow),
            Some(Arrowhead::Dot),
        )
        .unwrap();

        recomputed.inherit_linear_metadata_from(&source);

        assert!(recomputed.is_line());
        assert_eq!(recomputed.arrow_type, ArrowType::Straight);
        assert_eq!(recomputed.start_arrowhead, None);
        assert_eq!(recomputed.end_arrowhead, None);
    }

    #[test]
    fn arrow_patch_resets_point_metadata_when_the_route_gains_a_point() {
        let arrow = ArrowData::from_global_points(
            &[
                Point::new(0.0, 100.0),
                Point::new(100.0, 100.0),
                Point::new(100.0, 0.0),
                Point::new(200.0, 0.0),
            ],
            ColorRgba8::default(),
            2.0,
            StrokeStyle::Solid,
            ArrowType::Elbow,
            None,
            None,
        )
        .unwrap();
        let patched = apply_arrow_patch(
            &arrow,
            &ArrowPatch {
                points: Some(vec![
                    [0.0, 0.0],
                    [100.0, 0.0],
                    [100.0, -70.0],
                    [200.0, -70.0],
                    [200.0, -100.0],
                ]),
                ..ArrowPatch::default()
            },
        );

        assert_eq!(patched.points.len(), 5);
        assert!(validate_arrow(&patched).is_ok());
    }

    #[test]
    fn curved_line_segment_handles_follow_the_rendered_curve() {
        let line = line(
            &[
                Point::new(0.0, 0.0),
                Point::new(100.0, 100.0),
                Point::new(200.0, 0.0),
            ],
            ColorRgba8::default(),
        );

        let midpoints = arrow_segment_midpoints(&line);

        assert_eq!(midpoints.len(), 2);
        assert_ne!(midpoints[0].1, Point::new(50.0, 50.0));
        let [start, control_1, control_2, end] =
            curve_bezier_segments(&line.global_points(), line.curve_tension(), false, None)[0];
        let expected = point_at_bezier(start, control_1, control_2, end, 0.5);
        assert_eq!(midpoints[0].1, expected);
    }

    #[test]
    fn only_closed_visible_line_fill_hits_the_interior() {
        let fill = ColorRgba8 {
            r: 255,
            g: 0,
            b: 0,
            a: 255,
        };
        let open = line(
            &[
                Point::new(0.0, 0.0),
                Point::new(100.0, 0.0),
                Point::new(50.0, 100.0),
            ],
            fill,
        );
        assert!(!arrow_hit_test(&open, Point::new(50.0, 40.0), 0.0));

        let closed = line(
            &[
                Point::new(0.0, 0.0),
                Point::new(100.0, 0.0),
                Point::new(50.0, 100.0),
                Point::new(0.0, 0.0),
            ],
            fill,
        );
        assert!(arrow_hit_test(&closed, Point::new(50.0, 35.0), 0.0));
        let transparent = ArrowData {
            fill: ColorRgba8::default(),
            ..closed
        };
        assert!(!arrow_hit_test(&transparent, Point::new(50.0, 35.0), 0.0));
        let invisible = ArrowData {
            fill,
            opacity: 0.0,
            ..transparent
        };
        assert!(!arrow_hit_test(&invisible, Point::new(50.0, 35.0), 0.0));
    }
}
