//! Validated automation transactions, separate from internal document recovery JSON.
use super::*;
use serde::Deserialize;
use snow_draw_engine_core::{ColorRgba8, CornerRadii};
use snow_draw_engine_document::{
    ArrowData, ElementMeta, FillStyle, FilterData, FreeDrawData, FreeDrawStyle, HighlightShape,
    LinearElementKind, PenFilterData, RectangleData, RectangleElementKind, SerialNumberData,
    TextData, TextLayoutSize, Transaction,
};
const MAX_BYTES: usize = 1024 * 1024;
const MAX_OPERATIONS: usize = 256;
const MAX_POINTS: usize = 8192;
#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Batch {
    version: u32,
    #[serde(default = "default_label")]
    label: String,
    operations: Vec<Annotation>,
}
fn default_label() -> String {
    "MCP annotation".into()
}
#[derive(Deserialize)]
#[serde(tag = "type", rename_all = "snake_case", deny_unknown_fields)]
enum Annotation {
    Rectangle {
        bounds: [f64; 4],
        #[serde(default)]
        style: Style,
    },
    Ellipse {
        bounds: [f64; 4],
        #[serde(default)]
        style: Style,
    },
    Diamond {
        bounds: [f64; 4],
        #[serde(default)]
        style: Style,
    },
    EllipseHighlight {
        bounds: [f64; 4],
        #[serde(default)]
        style: Style,
    },
    RoundedRectangle {
        bounds: [f64; 4],
        #[serde(default)]
        style: Style,
    },
    RectangleHighlight {
        bounds: [f64; 4],
        #[serde(default)]
        style: Style,
    },
    Arrow {
        points: Vec<[f64; 2]>,
        #[serde(default)]
        style: Style,
    },
    CheckMark(SymbolMarkAnnotation),
    Cross(SymbolMarkAnnotation),
    Bracket {
        points: [[f64; 2]; 3],
        #[serde(default)]
        style: BracketAnnotationStyle,
    },
    Angle {
        /// First endpoint, vertex, and second-side direction; both sides use the first length.
        points: [[f64; 2]; 3],
        #[serde(default)]
        style: AngleAnnotationStyle,
        #[serde(default)]
        full_turn: bool,
    },
    Distance {
        points: [[f64; 2]; 2],
        #[serde(default)]
        style: DistanceAnnotationStyle,
        #[serde(default = "default_distance_pixel_scale")]
        pixel_scale: [f64; 2],
    },
    Line {
        points: Vec<[f64; 2]>,
        #[serde(default)]
        style: Style,
    },
    Freehand {
        points: Vec<[f64; 2]>,
        #[serde(default)]
        closed: bool,
        #[serde(default)]
        style: Style,
    },
    PenHighlight {
        points: Vec<[f64; 2]>,
        #[serde(default)]
        style: Style,
    },
    RectangleFilter {
        bounds: [f64; 4],
        #[serde(default)]
        style: Style,
    },
    PenFilter {
        points: Vec<[f64; 2]>,
        #[serde(default)]
        style: Style,
    },
    Text {
        bounds: [f64; 4],
        text: String,
        #[serde(default)]
        style: Style,
    },
    SerialNumber {
        center: [f64; 2],
        number: i64,
        #[serde(default)]
        style: Style,
    },
    Watermark {
        text: String,
        #[serde(default)]
        style: Style,
    },
    Spotlight {
        bounds: [f64; 4],
        #[serde(default)]
        style: Style,
    },
    Select {
        id: ElementId,
    },
    Delete {
        ids: Vec<ElementId>,
    },
}

fn default_distance_pixel_scale() -> [f64; 2] {
    [1.0, 1.0]
}
#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct SymbolMarkAnnotation {
    center: [f64; 2],
    width: f64,
    #[serde(default)]
    style: BracketAnnotationStyle,
}

impl SymbolMarkAnnotation {
    fn into_arrow(self, kind: crate::SymbolType) -> Result<ArrowData, ErrorCode> {
        let [x, y] = self.center;
        let arrow = snow_draw_engine_document::new_symbol_mark(
            kind,
            Point::new(x, y),
            self.width,
            0.0,
            rgba(self.style.stroke),
            self.style.stroke_width,
        )
        .ok_or(ErrorCode::InvalidArgument)?;
        snow_draw_engine_document::validate_arrow(&arrow)?;
        Ok(arrow)
    }
}

#[derive(Deserialize)]
#[serde(default, deny_unknown_fields)]
struct BracketAnnotationStyle {
    stroke: [u8; 4],
    stroke_width: f64,
}
impl Default for BracketAnnotationStyle {
    fn default() -> Self {
        Self {
            stroke: [245, 34, 45, 255],
            stroke_width: 2.0,
        }
    }
}
#[derive(Deserialize)]
#[serde(default, deny_unknown_fields)]
struct AngleAnnotationStyle {
    angle_type: snow_draw_engine_document::AngleType,
    stroke: [u8; 4],
    stroke_width: f64,
    unit: snow_draw_engine_document::AngleUnit,
    decimal_places: u8,
}
impl Default for AngleAnnotationStyle {
    fn default() -> Self {
        Self {
            angle_type: Default::default(),
            stroke: [245, 34, 45, 255],
            stroke_width: 2.0,
            unit: Default::default(),
            decimal_places: 0,
        }
    }
}
impl AngleAnnotationStyle {
    fn into_style(self) -> Result<snow_draw_engine_editor::AngleStyle, ErrorCode> {
        let style = snow_draw_engine_editor::AngleStyle {
            angle_type: self.angle_type,
            stroke: rgba(self.stroke),
            stroke_width: self.stroke_width,
            unit: self.unit,
            decimal_places: self.decimal_places,
        };
        snow_draw_engine_editor::validate_angle_style(style)?;
        Ok(style)
    }
}

#[derive(Deserialize)]
#[serde(default, deny_unknown_fields)]
struct DistanceAnnotationStyle {
    stroke: [u8; 4],
    stroke_width: f64,
    factor: f64,
    unit: snow_draw_engine_document::DistanceUnit,
    decimal_places: u8,
    endpoint_scale: f64,
    endpoint_style: String,
}
impl Default for DistanceAnnotationStyle {
    fn default() -> Self {
        Self {
            stroke: [245, 34, 45, 255],
            stroke_width: 2.0,
            factor: 1.0,
            unit: Default::default(),
            decimal_places: 0,
            endpoint_scale: 1.0,
            endpoint_style: "bar".into(),
        }
    }
}
impl DistanceAnnotationStyle {
    fn into_style(self) -> Result<snow_draw_engine_editor::DistanceStyle, ErrorCode> {
        let endpoint_style = if self.endpoint_style == "none" {
            None
        } else {
            Some(
                serde_json::from_value(serde_json::Value::String(self.endpoint_style))
                    .map_err(|_| ErrorCode::InvalidArgument)?,
            )
        };
        let style = snow_draw_engine_editor::DistanceStyle {
            stroke: rgba(self.stroke),
            stroke_width: self.stroke_width,
            factor: self.factor,
            unit: self.unit,
            decimal_places: self.decimal_places,
            endpoint_ratio: self.endpoint_scale,
            endpoint_style,
        };
        snow_draw_engine_editor::validate_distance_style(style)?;
        Ok(style)
    }
}

#[derive(Deserialize)]
#[serde(default, deny_unknown_fields)]
struct Style {
    stroke: [u8; 4],
    fill: [u8; 4],
    color: [u8; 4],
    stroke_width: f64,
    opacity: f64,
    corner_radius: f64,
    rotation: f64,
    font_size: f64,
    font_family: String,
    diameter: f64,
    strength: f64,
    gap: f64,
    stroke_style: crate::StrokeStyle,
    stroke_rendering_style: crate::StrokeRenderingStyle,
    arrow_type: crate::ArrowType,
    arrow_outline_color: [u8; 4],
    arrow_outline_width: f64,
    filter: Filter,
}
#[derive(Default, Deserialize)]
#[serde(rename_all = "snake_case")]
enum Filter {
    #[default]
    Mosaic,
    GaussianBlur,
    Grayscale,
    Inversion,
    Emboss,
    Brightness,
}
impl Default for Style {
    fn default() -> Self {
        Self {
            stroke: [244, 33, 44, 255],
            fill: [0, 0, 0, 0],
            color: [244, 33, 44, 255],
            stroke_width: 3.0,
            opacity: 1.0,
            corner_radius: 12.0,
            rotation: 0.0,
            font_size: 24.0,
            font_family: String::new(),
            diameter: 32.0,
            strength: 0.5,
            gap: 56.0,
            stroke_style: Default::default(),
            stroke_rendering_style: Default::default(),
            arrow_type: Default::default(),
            arrow_outline_color: [0xff, 0xcc, 0xc7, 255],
            arrow_outline_width: 0.0,
            filter: Default::default(),
        }
    }
}
impl Style {
    fn validate(&self) -> Result<(), ErrorCode> {
        let valid = [
            self.stroke_width,
            self.opacity,
            self.corner_radius,
            self.rotation,
            self.font_size,
            self.diameter,
            self.strength,
            self.gap,
        ]
        .iter()
        .all(|v| v.is_finite())
            && (0.0..=1024.0).contains(&self.stroke_width)
            && (0.0..=72.0).contains(&self.arrow_outline_width)
            && (0.0..=1.0).contains(&self.opacity)
            && (0.0..=1.0).contains(&self.strength)
            && (0.0..=10000.0).contains(&self.corner_radius)
            && (1.0..=1024.0).contains(&self.font_size)
            && (1.0..=10000.0).contains(&self.diameter)
            && (10.0..=200.0).contains(&self.gap)
            && self.font_family.len() <= 256;
        if valid {
            Ok(())
        } else {
            Err(ErrorCode::InvalidArgument)
        }
    }
    fn filter_type(&self) -> crate::CanvasFilterType {
        match self.filter {
            Filter::Mosaic => crate::CanvasFilterType::Mosaic,
            Filter::GaussianBlur => crate::CanvasFilterType::GaussianBlur,
            Filter::Grayscale => crate::CanvasFilterType::Grayscale,
            Filter::Inversion => crate::CanvasFilterType::Inversion,
            Filter::Emboss => crate::CanvasFilterType::Emboss,
            Filter::Brightness => crate::CanvasFilterType::Brightness,
        }
    }
}
fn rgba([r, g, b, a]: [u8; 4]) -> ColorRgba8 {
    ColorRgba8 { r, g, b, a }
}
fn bounds(b: [f64; 4]) -> Result<(Point<f64>, f64, f64), ErrorCode> {
    if b.iter().any(|v| !v.is_finite() || v.abs() > 1e6) || b[2] <= 0.0 || b[3] <= 0.0 {
        return Err(ErrorCode::InvalidArgument);
    }
    Ok((Point::new(b[0] + b[2] / 2.0, b[1] + b[3] / 2.0), b[2], b[3]))
}
fn points(p: Vec<[f64; 2]>) -> Result<Vec<Point<f64>>, ErrorCode> {
    if !(2..=MAX_POINTS).contains(&p.len())
        || p.iter().flatten().any(|v| !v.is_finite() || v.abs() > 1e6)
    {
        return Err(ErrorCode::InvalidArgument);
    }
    Ok(p.into_iter().map(|[x, y]| Point::new(x, y)).collect())
}
fn text_valid(text: &str) -> Result<(), ErrorCode> {
    if text.len() > 65536 || text.contains('\0') {
        Err(ErrorCode::InvalidArgument)
    } else {
        Ok(())
    }
}
fn rectangle(b: [f64; 4], s: &Style, id: ElementId) -> Result<RectangleData, ErrorCode> {
    s.validate()?;
    let (center, width, height) = bounds(b)?;
    Ok(RectangleData {
        text_element_id: None,
        center,
        width,
        height,
        rotation: s.rotation,
        rectangle_kind: RectangleElementKind::Rectangle,
        highlight_shape: HighlightShape::Rectangle,
        fill: rgba(s.fill),
        fill_style: FillStyle::Solid,
        stroke: rgba(s.stroke),
        stroke_width: s.stroke_width,
        stroke_style: s.stroke_style,
        stroke_rendering_style: s.stroke_rendering_style,
        stroke_rendering_seed: snow_draw_engine_core::arrow::stroke_rendering_seed(
            id.index,
            id.generation,
        ),
        corner_radii: CornerRadii::default(),
        opacity: s.opacity,
    })
}
impl Engine {
    pub fn document_revision(&self) -> u64 {
        self.model.document_revision().0
    }
    pub fn has_document_content(&self) -> bool {
        let watermark = self.model.watermark_config();
        !self.model.paint_order().is_empty()
            || !watermark.text.is_empty()
            || !watermark.template_value.is_empty()
    }
    pub fn uses_image_sampling(&self) -> bool {
        self.model.paint_order().iter().any(|&id| {
            self.model.document().element(id).is_ok_and(|e| {
                e.meta.visible
                    && matches!(
                        e.data,
                        snow_draw_engine_document::ElementData::Filter(_)
                            | snow_draw_engine_document::ElementData::PenFilter(_)
                            | snow_draw_engine_document::ElementData::Magnifier(_)
                    )
            })
        })
    }
    /// Validates a complete batch before committing one normal history transaction.
    pub fn apply_annotation_json(
        &mut self,
        bytes: &[u8],
    ) -> Result<(MutationResult, Vec<u8>), ErrorCode> {
        if bytes.is_empty() || bytes.len() > MAX_BYTES {
            return Err(ErrorCode::InvalidArgument);
        }
        let batch: Batch = serde_json::from_slice(bytes).map_err(|_| ErrorCode::InvalidArgument)?;
        if batch.version != 1 {
            return Err(ErrorCode::Unsupported);
        }
        if batch.operations.is_empty()
            || batch.operations.len() > MAX_OPERATIONS
            || batch.label.len() > 128
        {
            return Err(ErrorCode::InvalidArgument);
        }
        let mut tx = Transaction::new(batch.label);
        let mut next = self.model.peek_next_element_id();
        let mut created = Vec::new();
        let mut removed = std::collections::HashSet::new();
        let mut selection = None;
        for op in batch.operations {
            let id = next;
            let meta = ElementMeta::default();
            let linear_kind = match &op {
                Annotation::Line { .. } => LinearElementKind::Line,
                Annotation::PenHighlight { .. } => LinearElementKind::PenHighlight,
                _ => LinearElementKind::Arrow,
            };
            match op {
                Annotation::Select { id } => {
                    let record = self.model.element(id)?;
                    tx.update_element_meta(id, record.meta);
                    selection = Some(id);
                    continue;
                }
                Annotation::Delete { ids } => {
                    if ids.is_empty() || ids.len() > MAX_OPERATIONS {
                        return Err(ErrorCode::InvalidArgument);
                    }
                    for id in ids {
                        if self.model.element(id)?.data.is_background_restore() {
                            return Err(ErrorCode::InvalidState);
                        }
                        if removed.insert(id) {
                            tx.remove_element(id);
                        }
                        if let Some(text_id) = self.model.bound_text_id_for_shape(id)
                            && removed.insert(text_id)
                        {
                            tx.remove_element(text_id);
                        }
                    }
                    continue;
                }
                Annotation::Watermark { text, style: s } => {
                    s.validate()?;
                    text_valid(&text)?;
                    tx.update_watermark(WatermarkConfig {
                        text,
                        color: rgba(s.color),
                        font_size: s.font_size,
                        font_family: s.font_family,
                        angle: s.rotation,
                        gap: s.gap,
                        opacity: s.opacity,
                        ..Default::default()
                    });
                    continue;
                }
                Annotation::Rectangle {
                    bounds: b,
                    style: s,
                } => {
                    tx.insert_rectangle(id, meta, rectangle(b, &s, id)?);
                }
                Annotation::Ellipse {
                    bounds: b,
                    style: s,
                } => {
                    let mut data = rectangle(b, &s, id)?;
                    data.highlight_shape = HighlightShape::Ellipse;
                    tx.insert_rectangle(id, meta, data);
                }
                Annotation::Diamond {
                    bounds: b,
                    style: s,
                } => {
                    let mut data = rectangle(b, &s, id)?;
                    data.highlight_shape = HighlightShape::Diamond;
                    tx.insert_rectangle(id, meta, data);
                }
                Annotation::EllipseHighlight {
                    bounds: b,
                    style: s,
                } => {
                    tx.insert_rectangle(
                        id,
                        meta,
                        rectangle(b, &s, id)?.into_highlight(HighlightShape::Ellipse),
                    );
                }
                Annotation::RoundedRectangle {
                    bounds: b,
                    style: s,
                } => {
                    let mut r = rectangle(b, &s, id)?;
                    r.corner_radii = CornerRadii::splat(s.corner_radius);
                    tx.insert_rectangle(id, meta, r);
                }
                Annotation::RectangleHighlight {
                    bounds: b,
                    style: s,
                } => {
                    tx.insert_rectangle(
                        id,
                        meta,
                        rectangle(b, &s, id)?.into_highlight(HighlightShape::Rectangle),
                    );
                }
                Annotation::Spotlight {
                    bounds: b,
                    style: s,
                } => {
                    tx.insert_rectangle(id, meta, rectangle(b, &s, id)?.into_spotlight());
                    tx.update_spotlight(SpotlightConfig {
                        color: rgba(s.color),
                        opacity: s.opacity,
                    });
                }
                Annotation::RectangleFilter {
                    bounds: b,
                    style: s,
                } => {
                    s.validate()?;
                    let (center, width, height) = bounds(b)?;
                    tx.insert_filter(
                        id,
                        meta,
                        FilterData {
                            center,
                            width,
                            height,
                            rotation: s.rotation,
                            filter_type: s.filter_type(),
                            strength: s.strength,
                            opacity: s.opacity,
                            ..Default::default()
                        },
                    );
                }
                Annotation::PenFilter {
                    points: p,
                    style: s,
                } => {
                    s.validate()?;
                    let data = PenFilterData::from_global_points(
                        &points(p)?,
                        s.filter_type(),
                        s.strength,
                        s.stroke_width,
                        s.opacity,
                    )
                    .ok_or(ErrorCode::InvalidArgument)?;
                    tx.insert_pen_filter(id, meta, data);
                }
                Annotation::Freehand {
                    points: p,
                    closed,
                    style: s,
                } => {
                    s.validate()?;
                    let data = FreeDrawData::from_global_vertices(
                        &points(p)?,
                        Vec::new(),
                        closed,
                        FreeDrawStyle {
                            brush_mode: Default::default(),
                            stroke: rgba(s.stroke),
                            stroke_width: s.stroke_width,
                            stroke_style: s.stroke_style,
                            fill: rgba(s.fill),
                            fill_style: FillStyle::Solid,
                            opacity: s.opacity,
                        },
                    )
                    .ok_or(ErrorCode::InvalidArgument)?;
                    tx.insert_free_draw(id, meta, data);
                }
                Annotation::CheckMark(mark) => {
                    tx.insert_arrow(id, meta, mark.into_arrow(crate::SymbolType::CheckMark)?);
                }
                Annotation::Cross(mark) => {
                    tx.insert_arrow(id, meta, mark.into_arrow(crate::SymbolType::Cross)?);
                }
                Annotation::Bracket { points, style } => {
                    let data = snow_draw_engine_document::new_symbol_bracket(
                        points.map(|p| Point::new(p[0], p[1])),
                        rgba(style.stroke),
                        style.stroke_width,
                    )
                    .ok_or(ErrorCode::InvalidArgument)?;
                    tx.insert_arrow(id, meta, data);
                }
                Annotation::Angle {
                    points: p,
                    style: s,
                    full_turn,
                } => {
                    let style = s.into_style()?;
                    let mut data = ArrowData::from_global_points(
                        &points(p.to_vec())?,
                        style.stroke,
                        style.stroke_width,
                        crate::StrokeStyle::Solid,
                        crate::ArrowType::Straight,
                        None,
                        None,
                    )
                    .ok_or(ErrorCode::InvalidArgument)?;
                    style.apply_to_arrow(&mut data);
                    data.angle
                        .as_mut()
                        .ok_or(ErrorCode::InvalidArgument)?
                        .full_turn = full_turn;
                    snow_draw_engine_document::normalize_angle_in_place(&mut data)?;
                    next.index = next
                        .index
                        .checked_add(1)
                        .ok_or(ErrorCode::InvalidArgument)?;
                    let label_id = next;
                    data.text_element_id = Some(label_id);
                    let label = snow_draw_engine_document::angle_label(&data, None)
                        .ok_or(ErrorCode::InvalidArgument)?;
                    tx.insert_arrow(id, meta, data);
                    tx.insert_text(label_id, meta, label);
                }
                Annotation::Distance {
                    points: p,
                    style: s,
                    pixel_scale,
                } => {
                    let style = s.into_style()?;
                    let mut data = ArrowData::from_global_points(
                        &points(p.to_vec())?,
                        style.stroke,
                        style.stroke_width,
                        crate::StrokeStyle::Solid,
                        crate::ArrowType::Straight,
                        None,
                        None,
                    )
                    .ok_or(ErrorCode::InvalidArgument)?;
                    data.distance = Some(snow_draw_engine_document::DistanceAnnotation {
                        pixel_scale_x: pixel_scale[0],
                        pixel_scale_y: pixel_scale[1],
                        ..Default::default()
                    });
                    style.apply_to_arrow(&mut data);
                    snow_draw_engine_document::validate_arrow(&data)?;
                    if snow_draw_engine_document::arrow_length(&data) <= 1e-6 {
                        return Err(ErrorCode::InvalidArgument);
                    }
                    next.index = next
                        .index
                        .checked_add(1)
                        .ok_or(ErrorCode::InvalidArgument)?;
                    let label_id = next;
                    data.text_element_id = Some(label_id);
                    let label = snow_draw_engine_document::distance_label(&data, None)
                        .ok_or(ErrorCode::InvalidArgument)?;
                    tx.insert_arrow(id, meta, data);
                    tx.insert_text(label_id, meta, label);
                }
                Annotation::Arrow {
                    points: p,
                    style: s,
                }
                | Annotation::Line {
                    points: p,
                    style: s,
                }
                | Annotation::PenHighlight {
                    points: p,
                    style: s,
                } => {
                    s.validate()?;
                    let mut data = ArrowData::from_global_points(
                        &points(p)?,
                        rgba(s.stroke),
                        s.stroke_width,
                        s.stroke_style,
                        s.arrow_type,
                        None,
                        Some(crate::Arrowhead::Arrow),
                    )
                    .ok_or(ErrorCode::InvalidArgument)?;
                    data.opacity = s.opacity;
                    data.stroke_rendering_style = s.stroke_rendering_style;
                    if linear_kind == LinearElementKind::Arrow {
                        data.arrow_outline_color = rgba(s.arrow_outline_color);
                        data.arrow_outline_width = s.arrow_outline_width;
                    }
                    data.stroke_rendering_seed =
                        snow_draw_engine_core::arrow::stroke_rendering_seed(
                            id.index,
                            id.generation,
                        );
                    data = match linear_kind {
                        LinearElementKind::Line => data.into_line(rgba(s.fill), FillStyle::Solid),
                        LinearElementKind::PenHighlight => data.into_pen_highlight(),
                        LinearElementKind::Arrow
                        | LinearElementKind::Distance
                        | LinearElementKind::Angle
                        | LinearElementKind::Bracket
                        | LinearElementKind::CheckMark
                        | LinearElementKind::Cross => data,
                    };
                    tx.insert_arrow(id, meta, data);
                }
                Annotation::Text {
                    bounds: b,
                    text,
                    style: s,
                } => {
                    s.validate()?;
                    text_valid(&text)?;
                    let (center, width, height) = bounds(b)?;
                    tx.insert_text(
                        id,
                        meta,
                        TextData {
                            center,
                            layout: TextLayoutSize::new(width, height),
                            text,
                            rotation: s.rotation,
                            color: rgba(s.color),
                            font_size: s.font_size,
                            font_family: snow_draw_engine_document::normalize_font_family(Some(
                                s.font_family,
                            )),
                            fill: rgba(s.fill),
                            opacity: s.opacity,
                            auto_resize: false,
                            ..Default::default()
                        },
                    );
                }
                Annotation::SerialNumber {
                    center: [x, y],
                    number,
                    style: s,
                } => {
                    s.validate()?;
                    if !x.is_finite() || !y.is_finite() || x.abs() > 1e6 || y.abs() > 1e6 {
                        return Err(ErrorCode::InvalidArgument);
                    }
                    tx.insert_serial_number(
                        id,
                        meta,
                        SerialNumberData {
                            center: Point::new(x, y),
                            number,
                            diameter: s.diameter,
                            color: rgba(s.color),
                            fill: rgba(s.fill),
                            font_size: s.font_size,
                            font_family: snow_draw_engine_document::normalize_font_family(Some(
                                s.font_family,
                            )),
                            stroke_width: s.stroke_width,
                            stroke_rendering_style: s.stroke_rendering_style,
                            stroke_rendering_seed:
                                snow_draw_engine_core::arrow::stroke_rendering_seed(
                                    id.index,
                                    id.generation,
                                ),
                            opacity: s.opacity,
                            ..Default::default()
                        },
                    );
                }
            }
            created.push(id);
            next.index = next.index.checked_add(1).ok_or(ErrorCode::InvalidState)?;
        }
        if let Some(id) = selection
            && tx.operations().iter().any(|op|matches!(op,snow_draw_engine_document::Operation::RemoveElement{id:removed} if *removed==id)) {return Err(ErrorCode::InvalidArgument);}
        let before = self.capture_session_snapshot();
        let previous_editor = self.editor.clone();
        if let Some(id) = selection {
            self.editor.select_element(&self.model, id)?;
        }
        let mutation = match self.commit_transaction(
            ViewportId(0),
            ApplyTransactionCommand {
                transaction: tx,
                history_undo_snapshot: Some(before),
                created_selection_target: None,
            },
        ) {
            Ok(result) => result,
            Err(error) => {
                self.editor = previous_editor;
                return Err(error);
            }
        };
        let history = self.history_state();
        let result = serde_json::json!({"created_element_ids":created,"selected_element_ids":self.selected_ids(),"changed_viewport_ids":mutation.changed_viewports.iter().map(|id|id.0).collect::<Vec<_>>(),"can_undo":history.can_undo,"can_redo":history.can_redo});
        Ok((
            mutation,
            serde_json::to_vec(&result).map_err(|_| ErrorCode::Internal)?,
        ))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;
    fn apply(
        engine: &mut Engine,
        operations: serde_json::Value,
    ) -> Result<serde_json::Value, ErrorCode> {
        let (_, result) = engine.apply_annotation_json(
            &serde_json::to_vec(&json!({"version":1,"operations":operations})).unwrap(),
        )?;
        Ok(serde_json::from_slice(&result).unwrap())
    }
    #[test]
    fn shape_text_annotation_delete_removes_label_once_and_undo_restores_binding() {
        for delete_label_explicitly in [false, true] {
            let mut engine = Engine::default();
            let viewport = engine.create_viewport(ViewportConfig::default()).unwrap();
            apply(
                &mut engine,
                json!([
                    {"type":"rectangle","bounds":[10,20,40,60]},
                    {"type":"text","bounds":[100,100,80,30],"text":"label"}
                ]),
            )
            .unwrap();
            let shape_id = engine.model.paint_order()[0];
            let text_id = engine.model.paint_order()[1];
            let mut shape = *engine.model.rectangle(shape_id).unwrap();
            shape.text_element_id = Some(text_id);
            let mut transaction = Transaction::new("bind shape label");
            transaction.update_rectangle(shape_id, shape);
            engine
                .commit_transaction(
                    viewport,
                    ApplyTransactionCommand {
                        transaction,
                        history_undo_snapshot: None,
                        created_selection_target: None,
                    },
                )
                .unwrap();
            let ids = if delete_label_explicitly {
                vec![text_id, shape_id]
            } else {
                vec![shape_id]
            };
            apply(&mut engine, json!([{"type":"delete","ids":ids}])).unwrap();
            assert!(engine.model.paint_order().is_empty());
            engine.undo().unwrap();
            assert_eq!(
                engine.model.bound_text_id_for_shape(shape_id),
                Some(text_id)
            );
            assert_eq!(engine.model.text(text_id).unwrap().text, "label");
            engine.redo().unwrap();
            assert!(engine.model.paint_order().is_empty());
        }
    }

    #[test]
    fn reorient_document_preserves_undo_and_redo_in_the_new_axes() {
        let mut engine = Engine::new(EngineConfig::default());
        apply(
            &mut engine,
            json!([{"type":"rectangle","bounds":[92,22,18,16]}]),
        )
        .unwrap();
        let id = engine.model.paint_order()[0];
        apply(
            &mut engine,
            json!([{"type":"freehand","points":[[15,3],[20,8],[41,13]]}]),
        )
        .unwrap();
        engine.undo().unwrap();
        let viewport = engine
            .create_viewport(crate::ViewportConfig::default())
            .unwrap();
        engine
            .set_viewport_active_tool(viewport, crate::ActiveTool::FreeDraw)
            .unwrap();
        let transform = crate::CanvasOrientation::new(1, false, Point::new(80.0, 0.0)).unwrap();
        let mut rotated = engine.reoriented_document_session(transform).unwrap();
        let viewport = rotated
            .create_viewport(crate::ViewportConfig::default())
            .unwrap();
        assert_eq!(
            rotated.viewport_active_tool(viewport).unwrap(),
            crate::ActiveTool::FreeDraw
        );
        assert_eq!(
            rotated.model.rectangle(id).unwrap().center,
            Point::new(50.0, 101.0)
        );
        rotated.redo().unwrap();
        let id2 = rotated.model.paint_order()[1];
        assert_eq!(
            rotated.model.free_draw(id2).unwrap().global_vertices()[0],
            Point::new(77.0, 15.0)
        );
        rotated.undo().unwrap();
        rotated.undo().unwrap();
        rotated.redo().unwrap();
        assert_eq!(
            rotated.model.rectangle(id).unwrap().center,
            Point::new(50.0, 101.0)
        );
    }

    #[test]
    fn reorient_measurement_labels_preserves_values_and_anchors() {
        use snow_draw_engine_document::{angle_label, distance_label};
        let mut engine = Engine::new(EngineConfig::default());
        apply(
            &mut engine,
            json!([
                {"type":"distance","points":[[5,8],[25,12]],"pixel_scale":[1,3]},
                {"type":"angle","points":[[30,20],[40,20],[45,30]]}
            ]),
        )
        .unwrap();
        let ids = engine.model.paint_order();
        let distance = ids[0];
        let angle = ids[2];
        let labels = |e: &Engine| {
            [
                distance_label(e.model.arrow(distance).unwrap(), None).unwrap(),
                angle_label(e.model.arrow(angle).unwrap(), None).unwrap(),
            ]
        };
        // A horizontal reflection followed by a clockwise quarter turn maps (x,y) to (-y,-x).
        let axes = crate::CanvasOrientation::new(1, true, Point::new(80.0, 120.0)).unwrap();
        let rotated = engine.reoriented_document_session(axes).unwrap();
        for (before, after) in labels(&engine).into_iter().zip(labels(&rotated)) {
            assert_eq!(before.text, after.text);
            assert!((after.center.x - (80.0 - before.center.y)).abs() < 1e-8);
            assert!((after.center.y - (120.0 - before.center.x)).abs() < 1e-8);
            assert_eq!(after.rotation, std::f64::consts::FRAC_PI_2);
            assert!(after.mirrored);
        }
    }

    #[test]
    fn reorient_reflected_text_badges_and_watermark_round_trip_with_history() {
        let mut engine = Engine::new(EngineConfig::default());
        apply(
            &mut engine,
            json!([
                {"type":"text","bounds":[12,20,50,22],"text":"Left"},
                {"type":"serial_number","center":[85,28],"number":7},
                {"type":"watermark","text":"mark","style":{"rotation":30}}
            ]),
        )
        .unwrap();
        let text = engine.model.paint_order()[0];
        let badge = engine.model.paint_order()[1];
        let mirror = crate::CanvasOrientation::new(0, true, Point::new(120.0, 0.0)).unwrap();
        let reflected = engine.reoriented_document_session(mirror).unwrap();
        assert!(reflected.model.text(text).unwrap().mirrored);
        assert!(reflected.model.serial_number(badge).unwrap().mirrored);
        assert!(reflected.watermark_config().rendered_mirrored());
        assert_eq!(reflected.watermark_config().angle, 30.0);
        assert_eq!(reflected.watermark_config().rendered_angle(), -30.0);
        let mut restored = Engine::from_serialized_document_session_with_config(
            &reflected.serialize_document_session().unwrap(),
            EngineConfig::default(),
        )
        .unwrap();
        restored.undo().unwrap();
        restored.redo().unwrap();
        assert!(restored.model.text(text).unwrap().mirrored);
        assert_eq!(restored.watermark_config(), reflected.watermark_config());
        let twice = restored.reoriented_document_session(mirror).unwrap();
        assert_eq!(
            twice.model.text(text).unwrap(),
            engine.model.text(text).unwrap()
        );
        assert_eq!(
            twice.model.serial_number(badge).unwrap(),
            engine.model.serial_number(badge).unwrap()
        );
        assert_eq!(twice.watermark_config(), engine.watermark_config());
    }

    #[test]
    fn document_content_excludes_styles_and_history() {
        let mut engine = Engine::new(EngineConfig::default());
        assert!(!engine.has_document_content());
        apply(
            &mut engine,
            json!([{"type":"rectangle","bounds":[10,20,40,60]}]),
        )
        .unwrap();
        assert!(engine.has_document_content());
        engine.undo().unwrap();
        assert!(!engine.has_document_content());
        assert!(engine.history_state().can_redo);
        apply(&mut engine, json!([{"type":"watermark","text":"sample"}])).unwrap();
        assert!(engine.has_document_content());
        engine.clear_document_preserving_viewports().unwrap();
        assert!(!engine.has_document_content());
    }

    #[test]
    fn annotation_families_form_one_undoable_transaction() {
        let mut engine = Engine::new(EngineConfig::default());
        let viewport = engine.create_viewport(ViewportConfig::default()).unwrap();
        let mut operations = Vec::new();
        for kind in [
            "rectangle",
            "rounded_rectangle",
            "rectangle_highlight",
            "rectangle_filter",
            "spotlight",
        ] {
            operations.push(json!({"type":kind,"bounds":[10,20,40,60]}));
        }
        for kind in ["arrow", "line", "freehand", "pen_highlight", "pen_filter"] {
            operations.push(json!({"type":kind,"points":[[0,0],[20,30],[40,10]]}));
        }
        operations.push(json!({"type":"text","bounds":[10,20,40,60],"text":"hello"}));
        operations.push(json!({"type":"serial_number","center":[20,30],"number":7}));
        operations.push(json!({"type":"watermark","text":"sample"}));
        for operation in &operations {
            let mut isolated = Engine::new(EngineConfig::default());
            assert!(
                apply(&mut isolated, json!([operation])).is_ok(),
                "failed operation: {operation}"
            );
        }
        let result = apply(&mut engine, json!(operations)).unwrap();
        assert_eq!(result["created_element_ids"].as_array().unwrap().len(), 12);
        assert!(
            result["changed_viewport_ids"]
                .as_array()
                .unwrap()
                .contains(&json!(viewport.0))
        );
        assert!(engine.history_state().can_undo);
        engine.undo().unwrap();
        assert!(!engine.history_state().can_undo);
        engine.redo().unwrap();
        assert!(engine.history_state().can_undo);
        let id = result["created_element_ids"][0].clone();
        let selected = apply(&mut engine, json!([{"type":"select","id":id}])).unwrap();
        assert_eq!(selected["selected_element_ids"], json!([id]));
        apply(&mut engine, json!([{"type":"delete","ids":[id]}])).unwrap();
        engine.undo().unwrap();
        assert!(apply(&mut engine, json!([{"type":"select","id":id}])).is_ok());
    }
    #[test]
    fn annotation_invalid_batches_leave_document_and_history_unchanged() {
        let invalid = vec![
            json!({"type":"rectangle","bounds":[0,0,-1,10]}),
            json!({"type":"text","bounds":[0,0,10,10],"text":"x".repeat(65537)}),
            json!({"type":"freehand","points":vec![[0,0];8193]}),
            json!({"type":"rectangle","bounds":[0,0,10,10],"style":{"stroke":[256,0,0,255]}}),
            json!({"type":"rectangle","bounds":[0,0,10,10],"style":{"opacity":1.1}}),
            json!({"type":"arrow","points":[[0,0],[1,1]],"style":{"arrow_type":"invalid"}}),
            json!({"type":"rectangle_filter","bounds":[0,0,10,10],"style":{"filter":"invalid"}}),
            json!({"type":"execute","code":"no"}),
            json!({"type":"rectangle","bounds":[0,0,10,10],"unknown":true}),
        ];
        for invalid in invalid {
            let mut engine = Engine::new(EngineConfig::default());
            let revision = engine.document_revision();
            assert!(
                apply(
                    &mut engine,
                    json!([{"type":"rectangle","bounds":[0,0,20,20]},invalid])
                )
                .is_err()
            );
            assert_eq!(engine.document_revision(), revision);
            assert!(!engine.history_state().can_undo);
        }
        let mut engine = Engine::new(EngineConfig::default());
        for input in [
            br#"{"version":2,"operations":[]}"#.as_slice(),
            br#"{"version":1,"operations":[{"type":"rectangle","bounds":[NaN,0,1,1]}]}"#,
            br#"{"version":1,"operations":[{"type":"rectangle","bounds":[1e999,0,1,1]}]}"#,
        ] {
            assert!(engine.apply_annotation_json(input).is_err());
        }
        assert!(
            engine
                .apply_annotation_json(&vec![b' '; 1024 * 1024 + 1])
                .is_err()
        );
        assert!(
            apply(
                &mut engine,
                json!(vec![json!({"type":"rectangle","bounds":[0,0,1,1]}); 257])
            )
            .is_err()
        );
    }
    #[test]
    fn arrow_outline_annotations_preserve_scope_and_validate_width() {
        let mut engine = Engine::default();
        apply(
            &mut engine,
            json!([
                {"type":"arrow", "points":[[0,0],[100,80]], "style":{
                    "arrow_outline_width":8, "arrow_outline_color":[12,120,240,128]}},
                {"type":"line", "points":[[0,80],[100,0]], "style":{
                    "arrow_outline_width":8}},
                {"type":"arrow", "points":[[0,20],[100,20]]}
            ]),
        )
        .unwrap();
        let ids = engine.model.paint_order().to_vec();
        let arrow = engine.model.arrow(ids[0]).unwrap().clone();
        assert_eq!(arrow.arrow_outline_width, 8.0);
        assert_eq!(arrow.arrow_outline_color, rgba([12, 120, 240, 128]));
        assert_eq!(engine.model.arrow(ids[1]).unwrap().arrow_outline_width, 0.0);
        assert_eq!(engine.model.arrow(ids[2]).unwrap().arrow_outline_width, 0.0);
        let saved = engine.serialize_document_session().unwrap();
        for width in [-1.0, 73.0] {
            assert!(
                apply(
                    &mut engine,
                    json!([{
                        "type":"arrow", "points":[[0,0],[100,80]],
                        "style":{"arrow_outline_width":width}
                    }])
                )
                .is_err()
            );
            assert_eq!(engine.serialize_document_session().unwrap(), saved);
        }
        engine.undo().unwrap();
        assert!(engine.model.paint_order().is_empty());
        engine.redo().unwrap();
        assert_eq!(*engine.model.arrow(ids[0]).unwrap(), arrow);
    }

    #[test]
    fn stroke_rendering_annotations_history_and_sessions_preserve_styles_and_seeds() {
        use snow_draw_engine_core::arrow::StrokeRenderingStyle;
        let mut engine = Engine::new(EngineConfig::default());
        apply(&mut engine, json!([
            {"type":"rectangle", "bounds":[10,20,100,80], "style":{"stroke_rendering_style":"artist"}},
            {"type":"arrow", "points":[[0,0],[100,80]], "style":{"stroke_rendering_style":"cartoonist"}},
            {"type":"line", "points":[[0,80],[100,0]], "style":{"stroke_rendering_style":"artist"}},
            {"type":"serial_number", "center":[50,50], "number":4, "style":{"stroke_rendering_style":"cartoonist"}}
        ])).unwrap();
        let ids = engine.model.paint_order().to_vec();
        let rect = *engine.model.rectangle(ids[0]).unwrap();
        let arrow = engine.model.arrow(ids[1]).unwrap().clone();
        let line = engine.model.arrow(ids[2]).unwrap().clone();
        let serial = engine.model.serial_number(ids[3]).unwrap().clone();
        assert_eq!(
            serial.stroke_rendering_style,
            StrokeRenderingStyle::Cartoonist
        );
        assert_ne!(serial.stroke_rendering_seed, 0);
        assert_eq!(rect.stroke_rendering_style, StrokeRenderingStyle::Artist);
        assert_eq!(
            arrow.stroke_rendering_style,
            StrokeRenderingStyle::Cartoonist
        );
        assert_eq!(line.stroke_rendering_style, StrokeRenderingStyle::Artist);
        assert!(line.is_line());
        assert_ne!(rect.stroke_rendering_seed, arrow.stroke_rendering_seed);
        engine.undo().unwrap();
        assert!(engine.model.paint_order().is_empty());
        engine.redo().unwrap();
        assert_eq!(*engine.model.rectangle(ids[0]).unwrap(), rect);
        assert_eq!(*engine.model.arrow(ids[1]).unwrap(), arrow);
        assert_eq!(*engine.model.serial_number(ids[3]).unwrap(), serial);
        for restored in [
            Engine::from_serialized_document_session_with_config(
                &engine.serialize_document_session().unwrap(),
                EngineConfig::default(),
            )
            .unwrap(),
            Engine::from_serialized_document_history_with_config(
                &engine.serialize_document_history().unwrap(),
                EngineConfig::default(),
            )
            .unwrap(),
        ] {
            assert_eq!(*restored.model.rectangle(ids[0]).unwrap(), rect);
            assert_eq!(*restored.model.arrow(ids[1]).unwrap(), arrow);
            assert_eq!(*restored.model.arrow(ids[2]).unwrap(), line);
            assert_eq!(*restored.model.serial_number(ids[3]).unwrap(), serial);
        }
    }
    #[test]
    fn stroke_rendering_legacy_sessions_default_to_architect_without_changing_undo_history() {
        fn remove_rendering_fields(value: &mut serde_json::Value) {
            match value {
                serde_json::Value::Object(fields) => {
                    fields.remove("stroke_rendering_style");
                    fields.remove("stroke_rendering_seed");
                    for child in fields.values_mut() {
                        remove_rendering_fields(child);
                    }
                }
                serde_json::Value::Array(items) => {
                    for child in items {
                        remove_rendering_fields(child);
                    }
                }
                _ => {}
            }
        }
        let mut engine = Engine::new(EngineConfig::default());
        apply(
            &mut engine,
            json!([
                {"type":"rectangle", "bounds":[10,20,100,80]},
                {"type":"arrow", "points":[[0,0],[100,80]]}
            ]),
        )
        .unwrap();
        let ids = engine.model.paint_order().to_vec();
        let mut legacy: serde_json::Value =
            serde_json::from_slice(&engine.serialize_document_session().unwrap()).unwrap();
        legacy["schemaVersion"] = 14.into();
        remove_rendering_fields(&mut legacy);
        let mut restored = Engine::from_serialized_document_session_with_config(
            &serde_json::to_vec(&legacy).unwrap(),
            EngineConfig::default(),
        )
        .unwrap();
        assert_eq!(
            restored
                .model
                .rectangle(ids[0])
                .unwrap()
                .stroke_rendering_style,
            crate::StrokeRenderingStyle::Architect
        );
        assert_eq!(
            restored.model.arrow(ids[1]).unwrap().stroke_rendering_seed,
            0
        );
        restored.undo().unwrap();
        assert!(restored.model.paint_order().is_empty());
        restored.redo().unwrap();
        assert_eq!(
            restored.model.arrow(ids[1]).unwrap().stroke_rendering_style,
            crate::StrokeRenderingStyle::Architect
        );
    }
}
