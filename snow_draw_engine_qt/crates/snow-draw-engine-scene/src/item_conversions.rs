#![allow(clippy::items_after_test_module)]

use super::*;
use snow_draw_engine_display::{
    DisplayFilterType, DisplaySerialNumberType, FilterDisplayItem, FilterRenderSpec,
};
use snow_draw_engine_document::{
    ArrowShaftGeometry, CanvasFilterType, FilterData, FreeDrawData, PenFilterData,
    SerialNumberType, SerialPaintGeometry, TextHorizontalAlign, TextPaintGeometry,
    TextVerticalAlign, filter_bounds, pen_filter_bounds,
    resolve_serial_number_square_corner_radius,
};
use snow_draw_engine_editor::{
    BindingHighlightPresentation, FreeDrawPreview, MIN_BINDING_HIGHLIGHT_ZOOM, PenFilterPreview,
    TextPreviewPaint,
};

pub(crate) const BINDING_HIGHLIGHT_COLOR: ColorRgba8 = ColorRgba8 {
    r: 106,
    g: 189,
    b: 252,
    a: 255,
};
// Excalidraw's light-theme `BINDING_MIDPOINT_COLOR`: rgba(65, 65, 65, 0.5).
pub(crate) const BINDING_NEAR_MIDPOINT_COLOR: ColorRgba8 = ColorRgba8 {
    r: 65,
    g: 65,
    b: 65,
    a: 128,
};
const BINDING_MIDPOINT_DOT_RADIUS_PX: f64 = 4.0;

pub(crate) fn binding_highlight_outline_item(
    highlight: &BindingHighlightPresentation,
) -> UiRectangleDisplayItem {
    UiRectangleDisplayItem {
        kind: UiShapeKind::BindingHighlight,
        center_x: highlight.rect.center.x,
        center_y: highlight.rect.center.y,
        width: highlight.rect.width,
        height: highlight.rect.height,
        rotation: highlight.rect.rotation,
        fill: ColorRgba8::default(),
        fill_style: DisplayFillStyle::Solid,
        stroke: BINDING_HIGHLIGHT_COLOR,
        stroke_width: highlight.stroke_width,
        corner_radii: highlight.rect.corner_radii,
    }
}

fn binding_midpoint_dot_item(
    mid_point: Point<f64>,
    zoom: f64,
    color: ColorRgba8,
) -> UiRectangleDisplayItem {
    let radius = BINDING_MIDPOINT_DOT_RADIUS_PX / zoom.max(MIN_BINDING_HIGHLIGHT_ZOOM);
    UiRectangleDisplayItem {
        kind: UiShapeKind::BindingHighlight,
        center_x: mid_point.x,
        center_y: mid_point.y,
        width: radius * 2.0,
        height: radius * 2.0,
        rotation: 0.0,
        fill: color,
        fill_style: DisplayFillStyle::Solid,
        stroke: ColorRgba8::default(),
        stroke_width: 0.0,
        corner_radii: CornerRadii::splat(radius),
    }
}

pub(crate) fn binding_snapped_midpoint_dot_item(
    mid_point: Point<f64>,
    zoom: f64,
) -> UiRectangleDisplayItem {
    binding_midpoint_dot_item(mid_point, zoom, BINDING_HIGHLIGHT_COLOR)
}

pub(crate) fn binding_near_midpoint_dot_item(
    mid_point: Point<f64>,
    zoom: f64,
) -> UiRectangleDisplayItem {
    binding_midpoint_dot_item(mid_point, zoom, BINDING_NEAR_MIDPOINT_COLOR)
}

pub(crate) fn scene_item_from_magnifier(
    id: ElementId,
    value: snow_draw_engine_document::MagnifierData,
) -> SceneDisplayItem {
    let SceneDisplayItem::Rectangle(mut lens) = scene_item_from_rect(id, value.magnified_rect())
    else {
        unreachable!()
    };
    lens.fill = ColorRgba8::default();
    let leader = value
        .leader()
        .and_then(|arrow| match scene_item_from_arrow(id, arrow) {
            SceneDisplayItem::Arrow(arrow) => Some(arrow),
            _ => None,
        });
    SceneDisplayItem::Magnifier(snow_draw_engine_display::MagnifierDisplayItem {
        lens,
        source_center: value.source_center,
        source_width: value.width,
        source_height: value.height,
        factor: value.factor,
        connection_type: value.connection_type,
        source_outline: value.source_outline,
        sharp_magnification: value.sharp_magnification,
        leader,
    })
}

pub(crate) fn scene_item_from_rect(id: ElementId, rect: RectangleData) -> SceneDisplayItem {
    SceneDisplayItem::Rectangle(RectangleDisplayItem {
        id: display_item_id(id),
        bound_text_id: rect.text_element_id.map(display_item_id),
        center_x: rect.center.x,
        center_y: rect.center.y,
        width: rect.width,
        height: rect.height,
        rotation: rect.rotation,
        fill: rect.fill,
        fill_style: display_fill_style(rect.fill_style),
        stroke: rect.stroke,
        stroke_width: rect.stroke_width,
        stroke_style: rect.stroke_style,
        stroke_rendering_style: if rect.is_highlight() || rect.is_spotlight() {
            Default::default()
        } else {
            rect.stroke_rendering_style
        },
        stroke_rendering_seed: rect.stroke_rendering_seed,
        corner_radii: rect.corner_radii,
        opacity: rect.opacity,
        shape: match rect.highlight_shape {
            snow_draw_engine_document::HighlightShape::ThoughtBubble => {
                unreachable!("thought bubbles use dedicated path geometry")
            }
            snow_draw_engine_document::HighlightShape::Rectangle => {
                snow_draw_engine_display::DisplayRectangleShape::Rectangle
            }
            snow_draw_engine_document::HighlightShape::Ellipse => {
                snow_draw_engine_display::DisplayRectangleShape::Ellipse
            }
            snow_draw_engine_document::HighlightShape::Diamond => {
                snow_draw_engine_display::DisplayRectangleShape::Diamond
            }
        },
        blend_mode: if rect.is_highlight() {
            snow_draw_engine_display::DisplayBlendMode::Multiply
        } else {
            snow_draw_engine_display::DisplayBlendMode::Normal
        },
    })
}

pub(crate) fn scene_item_from_arrow(id: ElementId, arrow: ArrowData) -> SceneDisplayItem {
    let shaft = snow_draw_engine_document::tapered_arrow_geometry(&arrow);
    let path_commands = shaft
        .as_ref()
        .map_or_else(|| arrow.path_commands(), |g| g.path_commands());
    let fill_path_is_closed = arrow.fill_path_is_closed();
    let geometry = Arc::new(snow_draw_engine_core::PathGeometry::from_commands(
        0,
        path_commands.clone(),
        fill_path_is_closed,
    ));
    let arrowhead_primitives = arrowhead_display_primitives(&arrow, shaft.as_ref());
    SceneDisplayItem::Arrow(ArrowDisplayItem {
        arrow_outline_color: arrow.arrow_outline_color,
        arrow_outline_width: if arrow.is_regular_arrow() {
            arrow.arrow_outline_width
        } else {
            0.0
        },
        brush_mode: Default::default(),
        pressure_geometry: None,
        bound_text_id: None,
        label_bounds: None,
        bound_text_overlay: arrow.is_angle(),
        id: display_item_id(id),
        points: arrow
            .global_points()
            .iter()
            .map(|point| [point.x, point.y])
            .collect(),
        path_commands,
        geometry,
        arrow_type: arrow.arrow_type,
        arrow_ratio: arrow.arrow_ratio,
        arrow_shaft_type: if shaft.is_some() {
            arrow.arrow_shaft_type
        } else {
            Default::default()
        },
        start_arrowhead: arrow.start_arrowhead,
        end_arrowhead: arrow.end_arrowhead,
        stroke: arrow.stroke,
        stroke_width: arrow.stroke_width,
        stroke_style: arrow.stroke_style,
        stroke_rendering_style: if arrow.is_regular_arrow() || arrow.is_line() {
            arrow.stroke_rendering_style
        } else {
            Default::default()
        },
        stroke_rendering_seed: arrow.stroke_rendering_seed,
        fill: arrow.fill,
        fill_style: display_fill_style(arrow.fill_style),
        arrowhead_primitives,
        opacity: arrow.opacity,
        is_free_draw: false,
        blend_mode: if arrow.is_pen_highlight() {
            snow_draw_engine_display::DisplayBlendMode::Multiply
        } else {
            snow_draw_engine_display::DisplayBlendMode::Normal
        },
    })
}

pub(crate) fn scene_item_from_arrow_revision(
    id: ElementId,
    arrow: ArrowData,
    revision: u64,
) -> SceneDisplayItem {
    let mut item = scene_item_from_arrow(id, arrow);
    if let SceneDisplayItem::Arrow(item) = &mut item {
        let closed = item.geometry.closed;
        item.geometry = Arc::new(snow_draw_engine_core::PathGeometry::from_commands(
            revision,
            item.path_commands.clone(),
            closed,
        ));
    }
    item
}

pub(crate) fn scene_item_from_free_draw(
    id: ElementId,
    free_draw: FreeDrawData,
    geometry: Arc<snow_draw_engine_core::PathGeometry>,
) -> SceneDisplayItem {
    let pressure_geometry = free_draw
        .pressure_geometry(geometry.revision, &geometry)
        .map(Arc::new);
    SceneDisplayItem::Arrow(ArrowDisplayItem {
        arrow_outline_color: snow_draw_engine_core::arrow::default_arrow_outline_color(),
        arrow_outline_width: 0.0,
        stroke_rendering_style: Default::default(),
        stroke_rendering_seed: 0,
        brush_mode: free_draw.brush_mode,
        pressure_geometry,
        bound_text_id: None,
        label_bounds: None,
        bound_text_overlay: false,
        id: display_item_id(id),
        points: free_draw
            .global_vertices()
            .iter()
            .map(|point| [point.x, point.y])
            .collect(),
        path_commands: geometry.flattened_commands(),
        geometry,
        arrow_type: snow_draw_engine_core::arrow::ArrowType::Curve,
        arrow_shaft_type: Default::default(),
        arrow_ratio: 1.0,
        start_arrowhead: None,
        end_arrowhead: None,
        stroke: free_draw.stroke,
        stroke_width: free_draw.stroke_width,
        stroke_style: free_draw.stroke_style,
        fill: free_draw.fill,
        fill_style: display_fill_style(free_draw.fill_style),
        arrowhead_primitives: Vec::new(),
        opacity: free_draw.opacity,
        is_free_draw: true,
        blend_mode: snow_draw_engine_display::DisplayBlendMode::Normal,
    })
}

pub(crate) fn scene_item_from_free_draw_preview(
    id: ElementId,
    preview: &FreeDrawPreview,
) -> SceneDisplayItem {
    SceneDisplayItem::Arrow(ArrowDisplayItem {
        arrow_outline_color: snow_draw_engine_core::arrow::default_arrow_outline_color(),
        arrow_outline_width: 0.0,
        stroke_rendering_style: Default::default(),
        stroke_rendering_seed: 0,
        brush_mode: preview.brush_mode,
        pressure_geometry: preview.pressure_geometry.clone(),
        bound_text_id: None,
        label_bounds: None,
        bound_text_overlay: false,
        id: display_item_id(id),
        points: Vec::new(),
        path_commands: Vec::new(),
        geometry: preview.geometry.clone(),
        arrow_type: snow_draw_engine_core::arrow::ArrowType::Curve,
        arrow_shaft_type: Default::default(),
        arrow_ratio: 1.0,
        start_arrowhead: None,
        end_arrowhead: None,
        stroke: preview.stroke,
        stroke_width: preview.stroke_width,
        stroke_style: preview.stroke_style,
        fill: preview.fill,
        fill_style: display_fill_style(preview.fill_style),
        arrowhead_primitives: Vec::new(),
        opacity: preview.opacity,
        is_free_draw: true,
        blend_mode: snow_draw_engine_display::DisplayBlendMode::Normal,
    })
}

pub(crate) fn free_draw_preview_bounds(preview: &FreeDrawPreview) -> DrawRect {
    let bounds = preview.geometry.canvas_bounds;
    let outset = if preview.brush_mode == snow_draw_engine_core::BrushMode::PressureSensitive {
        snow_draw_engine_core::pressure_radius(preview.stroke_width, 1.0)
    } else {
        preview.stroke_width.max(0.0) * 0.5
    };
    DrawRect::new(
        bounds[0] - outset,
        bounds[1] - outset,
        bounds[2] + outset,
        bounds[3] + outset,
    )
}

fn arrowhead_display_primitives(
    arrow: &ArrowData,
    shaft: Option<&ArrowShaftGeometry>,
) -> Vec<ArrowheadDisplayPrimitive> {
    if let Some(shaft) = shaft {
        return shaft
            .arrowhead_primitives
            .iter()
            .cloned()
            .map(arrowhead_display_primitive)
            .collect();
    }
    [ArrowEndpointPosition::Start, ArrowEndpointPosition::End]
        .into_iter()
        .flat_map(|position| arrowhead_render_primitives(arrow, position))
        .map(arrowhead_display_primitive)
        .collect()
}

fn arrowhead_display_primitive(primitive: ArrowheadRenderPrimitive) -> ArrowheadDisplayPrimitive {
    match primitive {
        ArrowheadRenderPrimitive::Line(line) => ArrowheadDisplayPrimitive {
            kind: ArrowheadDisplayPrimitiveKind::Line,
            points: vec![line.from, line.to],
            center: [0.0, 0.0],
            diameter: 0.0,
            roughness_cap: line.roughness_cap,
            fill_mode: ArrowheadDisplayFillMode::Stroke,
            dash_mode: arrowhead_display_dash_mode(line.dash_mode),
        },
        ArrowheadRenderPrimitive::Polygon(polygon) => ArrowheadDisplayPrimitive {
            kind: ArrowheadDisplayPrimitiveKind::Polygon,
            points: polygon.points,
            center: [0.0, 0.0],
            diameter: 0.0,
            roughness_cap: polygon.roughness_cap,
            fill_mode: arrowhead_display_fill_mode(polygon.fill_mode),
            dash_mode: arrowhead_display_dash_mode(polygon.dash_mode),
        },
        ArrowheadRenderPrimitive::Circle(circle) => ArrowheadDisplayPrimitive {
            kind: ArrowheadDisplayPrimitiveKind::Circle,
            points: Vec::new(),
            center: circle.center,
            diameter: circle.diameter,
            roughness_cap: circle.roughness_cap,
            fill_mode: arrowhead_display_fill_mode(circle.fill_mode),
            dash_mode: arrowhead_display_dash_mode(circle.dash_mode),
        },
    }
}

fn arrowhead_display_fill_mode(fill_mode: ArrowheadFillMode) -> ArrowheadDisplayFillMode {
    match fill_mode {
        ArrowheadFillMode::Stroke => ArrowheadDisplayFillMode::Stroke,
        ArrowheadFillMode::Background => ArrowheadDisplayFillMode::Background,
    }
}

fn arrowhead_display_dash_mode(dash_mode: ArrowheadDashMode) -> ArrowheadDisplayDashMode {
    match dash_mode {
        ArrowheadDashMode::Inherit => ArrowheadDisplayDashMode::Inherit,
        ArrowheadDashMode::Solid => ArrowheadDisplayDashMode::Solid,
        ArrowheadDashMode::DottedCap => ArrowheadDisplayDashMode::DottedCap,
    }
}

pub(crate) fn scene_item_from_text(id: ElementId, text: TextData) -> SceneDisplayItem {
    let (content_width, content_height) = text.layout.ink_or_wrap();
    SceneDisplayItem::Text(TextDisplayItem {
        mirrored: text.mirrored,
        text_ink_reserve: text.text_ink_reserve,
        id: display_item_id(id),
        center_x: text.center.x,
        center_y: text.center.y,
        width: text.width(),
        height: text.height(),
        rotation: text.rotation,
        content_width,
        content_height,
        text: text.text,
        color: text.color,
        font_size: text.font_size,
        bold: text.bold,
        italic: text.italic,
        font_family: text.font_family,
        fill: text.fill,
        fill_style: display_fill_style(text.fill_style),
        stroke: text.stroke,
        stroke_width: text.stroke_width,
        corner_radii: text.corner_radii,
        horizontal_align: display_text_horizontal_align(text.horizontal_align),
        vertical_align: display_text_vertical_align(text.vertical_align),
        opacity: text.opacity,
    })
}

pub(crate) fn scene_item_from_serial_number(
    id: ElementId,
    serial: SerialNumberData,
    bound_text_id: Option<ElementId>,
) -> SceneDisplayItem {
    let stroke_width = resolve_serial_number_stroke_width(&serial);
    let corner_radius = resolve_serial_number_square_corner_radius(&serial);
    SceneDisplayItem::SerialNumber(SerialNumberDisplayItem {
        mirrored: serial.mirrored,
        id: display_item_id(id),
        center_x: serial.center.x,
        center_y: serial.center.y,
        diameter: serial.diameter,
        rotation: serial.rotation,
        number: serial.number.max(0),
        label: snow_draw_engine_document::format_serial_number(serial.number, serial.numeric_type),
        serial_number_type: match serial.serial_number_type {
            SerialNumberType::OutlinedCircle => DisplaySerialNumberType::OutlinedCircle,
            SerialNumberType::SolidCircle => DisplaySerialNumberType::SolidCircle,
            SerialNumberType::OutlinedSquare => DisplaySerialNumberType::OutlinedSquare,
            SerialNumberType::SolidSquare => DisplaySerialNumberType::SolidSquare,
            SerialNumberType::Circle => DisplaySerialNumberType::Circle,
        },
        color: serial.color,
        fill: serial.fill,
        fill_style: display_fill_style(serial.fill_style),
        font_size: serial.font_size,
        font_family: serial.font_family,
        stroke_width,
        stroke_style: serial.stroke_style,
        stroke_rendering_style: serial.stroke_rendering_style,
        stroke_rendering_seed: serial.stroke_rendering_seed,
        corner_radii: snow_draw_engine_core::CornerRadii::splat(corner_radius),
        opacity: serial.opacity,
        bound_text_id: bound_text_id.map(display_item_id),
    })
}

pub(crate) fn scene_item_with_serial_bound_text(
    mut item: SceneDisplayItem,
    bound_text_id: Option<ElementId>,
) -> SceneDisplayItem {
    if let SceneDisplayItem::SerialNumber(serial) = &mut item {
        serial.bound_text_id = bound_text_id.map(display_item_id);
    }
    item
}

pub(crate) fn scene_item_from_serial_connector_paint(
    id: ElementId,
    stroke: ColorRgba8,
    stroke_width: f64,
    opacity: f64,
    connection: snow_draw_engine_document::SerialNumberTextConnection,
) -> SceneDisplayItem {
    let baseline_start = connection.text_baseline_start.unwrap_or_default();
    let baseline_end = connection.text_baseline_end.unwrap_or_default();
    SceneDisplayItem::SerialNumberConnector(SerialNumberConnectorDisplayItem {
        id: display_item_id(id),
        start_x: connection.start.x,
        start_y: connection.start.y,
        end_x: connection.end.x,
        end_y: connection.end.y,
        baseline_start_x: baseline_start.x,
        baseline_start_y: baseline_start.y,
        baseline_end_x: baseline_end.x,
        baseline_end_y: baseline_end.y,
        has_baseline: connection.text_baseline_start.is_some()
            && connection.text_baseline_end.is_some(),
        stroke,
        stroke_width,
        opacity,
    })
}

pub(crate) fn serial_connector_bounds(
    connection: &snow_draw_engine_document::SerialNumberTextConnection,
    stroke_width: f64,
) -> DrawRect {
    let mut min_x = connection.start.x.min(connection.end.x);
    let mut min_y = connection.start.y.min(connection.end.y);
    let mut max_x = connection.start.x.max(connection.end.x);
    let mut max_y = connection.start.y.max(connection.end.y);
    if let (Some(start), Some(end)) = (connection.text_baseline_start, connection.text_baseline_end)
    {
        min_x = min_x.min(start.x.min(end.x));
        min_y = min_y.min(start.y.min(end.y));
        max_x = max_x.max(start.x.max(end.x));
        max_y = max_y.max(start.y.max(end.y));
    }
    let padding = stroke_width.max(1.0);
    DrawRect::new(
        min_x - padding,
        min_y - padding,
        max_x + padding,
        max_y + padding,
    )
}

/// Presented-text geometry for serial connectors. Connectors must read this
/// from the emitted display item, never from a parallel reconstruction of the
/// document element, so drafts and live resize previews cannot drift from what
/// the frame paints.
pub(crate) fn text_paint_geometry_from_display_item(text: &TextDisplayItem) -> TextPaintGeometry {
    TextPaintGeometry {
        text_ink_reserve: text.text_ink_reserve,
        center: Point::new(text.center_x, text.center_y),
        width: text.width,
        height: text.height,
        rotation: text.rotation,
        content_width: text.content_width,
        content_height: text.content_height,
        horizontal_align: document_text_horizontal_align(text.horizontal_align)
            .in_canvas(text.mirrored),
        vertical_align: document_text_vertical_align(text.vertical_align),
        has_text: !text.text.is_empty(),
        font_size: text.font_size,
        fill: text.fill,
        fill_style: match text.fill_style {
            DisplayFillStyle::Line => FillStyle::Line,
            DisplayFillStyle::CrossLine => FillStyle::CrossLine,
            DisplayFillStyle::Solid => FillStyle::Solid,
            DisplayFillStyle::Border => FillStyle::Border,
        },
        stroke: text.stroke,
        stroke_width: text.stroke_width,
    }
}

fn document_text_horizontal_align(value: DisplayTextHorizontalAlign) -> TextHorizontalAlign {
    match value {
        DisplayTextHorizontalAlign::Left => TextHorizontalAlign::Left,
        DisplayTextHorizontalAlign::Center => TextHorizontalAlign::Center,
        DisplayTextHorizontalAlign::Right => TextHorizontalAlign::Right,
    }
}

fn document_text_vertical_align(value: DisplayTextVerticalAlign) -> TextVerticalAlign {
    match value {
        DisplayTextVerticalAlign::Top => TextVerticalAlign::Top,
        DisplayTextVerticalAlign::Center => TextVerticalAlign::Center,
        DisplayTextVerticalAlign::Bottom => TextVerticalAlign::Bottom,
    }
}

pub(crate) fn serial_paint_geometry_from_display_item(
    serial: &SerialNumberDisplayItem,
) -> SerialPaintGeometry {
    SerialPaintGeometry {
        center: Point::new(serial.center_x, serial.center_y),
        diameter: serial.diameter,
        rotation: serial.rotation,
        serial_number_type: document_serial_number_type(serial.serial_number_type),
        stroke_width: serial.stroke_width,
        corner_radius: serial.corner_radii.top_left,
    }
}

pub(crate) fn shape_geometry_from_display_item(shape: &RectangleDisplayItem) -> RectangleData {
    RectangleData {
        text_element_id: shape.bound_text_id.map(|id| ElementId {
            index: id.index,
            generation: id.generation,
        }),
        rectangle_kind: snow_draw_engine_document::RectangleElementKind::Rectangle,
        highlight_shape: match shape.shape {
            snow_draw_engine_display::DisplayRectangleShape::Rectangle => {
                snow_draw_engine_document::HighlightShape::Rectangle
            }
            snow_draw_engine_display::DisplayRectangleShape::Ellipse => {
                snow_draw_engine_document::HighlightShape::Ellipse
            }
            snow_draw_engine_display::DisplayRectangleShape::Diamond => {
                snow_draw_engine_document::HighlightShape::Diamond
            }
        },
        center: Point::new(shape.center_x, shape.center_y),
        width: shape.width,
        height: shape.height,
        rotation: shape.rotation,
        fill: shape.fill,
        fill_style: match shape.fill_style {
            DisplayFillStyle::Solid => FillStyle::Solid,
            DisplayFillStyle::Line => FillStyle::Line,
            DisplayFillStyle::CrossLine => FillStyle::CrossLine,
            DisplayFillStyle::Border => FillStyle::Border,
        },
        stroke: shape.stroke,
        stroke_width: shape.stroke_width,
        stroke_style: shape.stroke_style,
        stroke_rendering_style: shape.stroke_rendering_style,
        stroke_rendering_seed: shape.stroke_rendering_seed,
        corner_radii: shape.corner_radii,
        opacity: shape.opacity,
    }
}

fn document_serial_number_type(serial_number_type: DisplaySerialNumberType) -> SerialNumberType {
    match serial_number_type {
        DisplaySerialNumberType::OutlinedCircle => SerialNumberType::OutlinedCircle,
        DisplaySerialNumberType::SolidCircle => SerialNumberType::SolidCircle,
        DisplaySerialNumberType::OutlinedSquare => SerialNumberType::OutlinedSquare,
        DisplaySerialNumberType::SolidSquare => SerialNumberType::SolidSquare,
        DisplaySerialNumberType::Circle => SerialNumberType::Circle,
    }
}

/// The one place that turns a committed text plus its selection preview into
/// the text geometry the frame presents. Serial connectors then derive from
/// the emitted display item so they track that same preview exactly.
pub(crate) fn text_with_selection_preview(
    text: &TextData,
    rect: &RectangleData,
    paint: Option<TextPreviewPaint>,
) -> TextData {
    let mut preview = text.clone();
    preview.center = rect.center;
    preview.layout = preview.layout.with_wrap(rect.width, rect.height);
    preview.rotation = rect.rotation;
    preview.corner_radii = rect.corner_radii;
    preview.opacity = rect.opacity;
    let Some(paint) = paint else {
        return preview;
    };
    if let Some(font_size) = paint.font_size {
        if text.font_size > f64::EPSILON && font_size.is_finite() && font_size > f64::EPSILON {
            // Until the host's exact re-measurement lands, keep the committed
            // ink box proportional to the preview font.
            let scale = font_size / text.font_size;
            preview.layout = preview.layout.scaled_ink(scale);
        }
        preview.font_size = font_size;
    }
    // Host-measured ink overwrites the font-scaled approximation, including
    // width-only wraps that do not change the font at all.
    if let Some(ink) = paint.ink {
        preview.layout = preview.layout.with_ink(Some(ink));
    }
    preview
}

pub(crate) fn scene_item_from_selection_preview(
    model: &DocumentModel,
    id: ElementId,
    rect: RectangleData,
    text_paint: Option<TextPreviewPaint>,
) -> Option<(SceneDisplayItem, DrawRect)> {
    match &model.element(id).ok()?.data {
        ElementData::Rectangle(committed) if !committed.is_spotlight() => {
            Some((scene_item_from_rect(id, rect), rect_bounds(rect)))
        }
        ElementData::Rectangle(_) => None,
        ElementData::SpeechBubble(value) => {
            let bubble = snow_draw_engine_document::speech_bubble_with_selection_rect(value, rect);
            let bounds = snow_draw_engine_document::speech_bubble_bounds(&bubble);
            Some((scene_item_from_speech_bubble(id, &bubble), bounds))
        }
        ElementData::Magnifier(value) => {
            let mut preview = *value;
            preview.opacity = rect.opacity;
            Some((
                scene_item_from_magnifier(id, preview),
                snow_draw_engine_document::magnifier_bounds(&preview),
            ))
        }
        ElementData::Filter(filter) => {
            let mut preview = *filter;
            preview.center = rect.center;
            preview.width = rect.width;
            preview.height = rect.height;
            preview.rotation = rect.rotation;
            preview.opacity = rect.opacity;
            Some((scene_item_from_filter(id, preview), filter_bounds(&preview)))
        }
        ElementData::PenFilter(filter) => {
            let mut preview = filter.clone();
            // Selection rectangles describe the painted outer contour, while
            // PenFilterData stores the unpainted centerline rectangle.
            let stroke_outset = filter.stroke_width.max(0.0);
            preview.width = (rect.width - stroke_outset).max(0.0);
            preview.height = (rect.height - stroke_outset).max(0.0);
            preview.x = rect.center.x - preview.width / 2.0;
            preview.y = rect.center.y - preview.height / 2.0;
            preview.rotation = rect.rotation;
            preview.opacity = rect.opacity;
            let bounds = pen_filter_bounds(&preview);
            Some((scene_item_from_pen_filter(id, preview), bounds))
        }
        ElementData::Text(text) => {
            let preview = text_with_selection_preview(text, &rect, text_paint);
            Some((
                scene_item_from_text(id, preview.clone()),
                text_bounds(&preview),
            ))
        }
        ElementData::SerialNumber(serial) => {
            let mut preview = serial_number_with_selection_rect(serial, rect);
            preview.opacity = rect.opacity;
            Some((
                scene_item_from_serial_number(
                    id,
                    preview.clone(),
                    model.bound_text_id_for_serial_number(id),
                ),
                serial_number_bounds(&preview),
            ))
        }
        ElementData::Arrow(_) => None,
        ElementData::FreeDraw(free_draw) => {
            let mut preview = free_draw.clone();
            preview.x = rect.center.x - rect.width / 2.0;
            preview.y = rect.center.y - rect.height / 2.0;
            preview.width = rect.width;
            preview.height = rect.height;
            preview.rotation = rect.rotation;
            preview.opacity = rect.opacity;
            let bounds = snow_draw_engine_document::free_draw_bounds(&preview);
            let geometry = Arc::new(preview.path_geometry(0));
            Some((scene_item_from_free_draw(id, preview, geometry), bounds))
        }
    }
}

fn display_fill_style(style: FillStyle) -> DisplayFillStyle {
    match style {
        FillStyle::Line => DisplayFillStyle::Line,
        FillStyle::CrossLine => DisplayFillStyle::CrossLine,
        FillStyle::Solid => DisplayFillStyle::Solid,
        FillStyle::Border => DisplayFillStyle::Border,
    }
}

pub(super) fn display_text_horizontal_align(
    align: TextHorizontalAlign,
) -> DisplayTextHorizontalAlign {
    match align {
        TextHorizontalAlign::Left => DisplayTextHorizontalAlign::Left,
        TextHorizontalAlign::Center => DisplayTextHorizontalAlign::Center,
        TextHorizontalAlign::Right => DisplayTextHorizontalAlign::Right,
    }
}

fn display_text_vertical_align(align: TextVerticalAlign) -> DisplayTextVerticalAlign {
    match align {
        TextVerticalAlign::Top => DisplayTextVerticalAlign::Top,
        TextVerticalAlign::Center => DisplayTextVerticalAlign::Center,
        TextVerticalAlign::Bottom => DisplayTextVerticalAlign::Bottom,
    }
}

pub(crate) fn ui_rect_item(kind: UiShapeKind, rect: RectangleData) -> UiRectangleDisplayItem {
    UiRectangleDisplayItem {
        kind,
        center_x: rect.center.x,
        center_y: rect.center.y,
        width: rect.width,
        height: rect.height,
        rotation: rect.rotation,
        fill: rect.fill,
        fill_style: display_fill_style(rect.fill_style),
        stroke: rect.stroke,
        stroke_width: rect.stroke_width,
        corner_radii: rect.corner_radii,
    }
}

pub(crate) fn focus_connection_item(
    anchor: Point<f64>,
    focus_point: Point<f64>,
    zoom: f64,
) -> UiFocusConnectionDisplayItem {
    UiFocusConnectionDisplayItem {
        arrow_outline_color: snow_draw_engine_core::arrow::default_arrow_outline_color(),
        arrow_outline_width: 0.0,
        points: vec![[anchor.x, anchor.y], [focus_point.x, focus_point.y]],
        path_commands: vec![
            ArrowPathCommand::MoveTo {
                point: [anchor.x, anchor.y],
            },
            ArrowPathCommand::LineTo {
                point: [focus_point.x, focus_point.y],
            },
        ],
        arrow_type: ArrowType::Straight,
        arrow_shaft_type: Default::default(),
        arrow_ratio: 1.0,
        start_arrowhead: None,
        end_arrowhead: None,
        stroke: SNOW_SHOT_FOCUS_CONNECTION_STROKE,
        stroke_width: 1.0 / zoom.max(0.0001),
        stroke_style: StrokeStyle::Dashed,
        arrowhead_primitives: Vec::new(),
    }
}

pub(crate) fn hover_arrow_item(arrow: &ArrowData, zoom: f64) -> UiFocusConnectionDisplayItem {
    let shaft = snow_draw_engine_document::tapered_arrow_geometry(arrow);
    UiFocusConnectionDisplayItem {
        arrow_outline_color: snow_draw_engine_core::arrow::default_arrow_outline_color(),
        arrow_outline_width: 0.0,
        points: arrow
            .global_points()
            .iter()
            .map(|point| [point.x, point.y])
            .collect(),
        path_commands: shaft
            .as_ref()
            .map_or_else(|| arrow.path_commands(), |g| g.path_commands()),
        arrow_type: arrow.arrow_type,
        arrow_ratio: arrow.arrow_ratio,
        arrow_shaft_type: if shaft.is_some() {
            arrow.arrow_shaft_type
        } else {
            Default::default()
        },
        start_arrowhead: arrow.start_arrowhead,
        end_arrowhead: arrow.end_arrowhead,
        stroke: SELECTION_COLOR,
        stroke_width: 1.0 / zoom.max(0.0001),
        stroke_style: StrokeStyle::Solid,
        arrowhead_primitives: arrowhead_display_primitives(arrow, shaft.as_ref()),
    }
}

pub(crate) fn hover_free_draw_item(
    free_draw: &FreeDrawData,
    zoom: f64,
) -> UiFocusConnectionDisplayItem {
    UiFocusConnectionDisplayItem {
        arrow_outline_color: snow_draw_engine_core::arrow::default_arrow_outline_color(),
        arrow_outline_width: 0.0,
        points: free_draw
            .global_vertices()
            .iter()
            .map(|point| [point.x, point.y])
            .collect(),
        path_commands: free_draw.path_commands(),
        arrow_type: ArrowType::Curve,
        arrow_shaft_type: Default::default(),
        arrow_ratio: 1.0,
        start_arrowhead: None,
        end_arrowhead: None,
        stroke: SELECTION_COLOR,
        stroke_width: 1.0 / zoom.max(0.0001),
        stroke_style: StrokeStyle::Solid,
        arrowhead_primitives: Vec::new(),
    }
}

pub(crate) fn hover_pen_filter_item(filter: &PenFilterData) -> UiFocusConnectionDisplayItem {
    let points = filter.global_points();
    let path_commands = points
        .iter()
        .enumerate()
        .map(|(index, point)| {
            if index == 0 {
                ArrowPathCommand::MoveTo {
                    point: [point.x, point.y],
                }
            } else {
                ArrowPathCommand::LineTo {
                    point: [point.x, point.y],
                }
            }
        })
        .collect();
    UiFocusConnectionDisplayItem {
        arrow_outline_color: snow_draw_engine_core::arrow::default_arrow_outline_color(),
        arrow_outline_width: 0.0,
        points: points.iter().map(|point| [point.x, point.y]).collect(),
        path_commands,
        arrow_type: ArrowType::Straight,
        arrow_shaft_type: Default::default(),
        arrow_ratio: 1.0,
        start_arrowhead: None,
        end_arrowhead: None,
        stroke: SELECTION_COLOR,
        stroke_width: filter.stroke_width,
        stroke_style: StrokeStyle::Solid,
        arrowhead_primitives: Vec::new(),
    }
}

pub(crate) fn arrow_handle_item(handle: ArrowHandleState, zoom: f64) -> UiRectangleDisplayItem {
    let (size, fill, stroke, stroke_width) = match handle.kind {
        ArrowHandleKind::Endpoint | ArrowHandleKind::AngleArc => (
            arrow_point_handle_size(zoom),
            SNOW_SHOT_CONTROL_FILL,
            SNOW_SHOT_CONTROL_STROKE,
            1.0 / zoom.max(0.0001),
        ),
        ArrowHandleKind::LoopStart => (
            arrow_point_handle_size(zoom),
            SNOW_SHOT_CONTROL_FILL,
            SNOW_SHOT_CONTROL_STROKE,
            1.0 / zoom.max(0.0001),
        ),
        ArrowHandleKind::LoopEnd => (
            arrow_point_handle_size(zoom) * 2.0,
            TRANSPARENT,
            SNOW_SHOT_CONTROL_STROKE,
            1.0 / zoom.max(0.0001),
        ),
        ArrowHandleKind::FocusPoint => (
            focus_point_handle_size(zoom),
            SNOW_SHOT_CONTROL_FILL,
            SNOW_SHOT_CONTROL_STROKE,
            1.0 / zoom.max(0.0001),
        ),
        ArrowHandleKind::Segment => (
            arrow_point_handle_size(zoom),
            if handle.fixed_segment {
                SNOW_SHOT_CONTROL_FILL
            } else {
                SNOW_SHOT_CONTROL_PHANTOM_FILL
            },
            if handle.fixed_segment {
                SNOW_SHOT_CONTROL_STROKE
            } else {
                TRANSPARENT
            },
            if handle.fixed_segment {
                1.0 / zoom.max(0.0001)
            } else {
                0.0
            },
        ),
    };

    ui_rect_item(
        match handle.kind {
            ArrowHandleKind::Endpoint
            | ArrowHandleKind::AngleArc
            | ArrowHandleKind::LoopStart
            | ArrowHandleKind::LoopEnd => UiShapeKind::ArrowEndpointHandle,
            ArrowHandleKind::FocusPoint => UiShapeKind::ArrowFocusHandle,
            ArrowHandleKind::Segment => UiShapeKind::ArrowSegmentHandle,
        },
        RectangleData {
            text_element_id: None,
            stroke_rendering_style: Default::default(),
            stroke_rendering_seed: 0,
            rectangle_kind: snow_draw_engine_document::RectangleElementKind::Rectangle,
            highlight_shape: snow_draw_engine_document::HighlightShape::Rectangle,
            center: handle.center,
            width: size,
            height: size,
            rotation: 0.0,
            fill,
            fill_style: FillStyle::Solid,
            stroke,
            stroke_width,
            stroke_style: StrokeStyle::Solid,
            corner_radii: CornerRadii::splat(size * 0.5),
            opacity: 1.0,
        },
    )
}

pub(crate) fn display_item_id(id: ElementId) -> DisplayItemId {
    DisplayItemId {
        index: id.index,
        generation: id.generation,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use snow_draw_engine_document::{
        ElementMeta, InkBox, TextLayoutSize, Transaction, pen_filter_rect_proxy, text_paint_bounds,
    };
    use snow_draw_engine_model::DocumentModel;

    #[test]
    fn angle_display_items_overlay_labels_while_other_arrows_keep_clipping() {
        let mut arrow = ArrowData::from_global_points(
            &[
                Point::new(100.0, 0.0),
                Point::new(0.0, 0.0),
                Point::new(0.0, -100.0),
            ],
            ColorRgba8::default(),
            2.0,
            StrokeStyle::Solid,
            ArrowType::Straight,
            None,
            None,
        )
        .unwrap();
        for is_angle in [false, true] {
            if is_angle {
                snow_draw_engine_editor::AngleStyle::default().apply_to_arrow(&mut arrow);
            }
            let SceneDisplayItem::Arrow(display) =
                scene_item_from_arrow(ElementId::default(), arrow.clone())
            else {
                panic!("arrow display item");
            };
            assert_eq!(display.bound_text_overlay, is_angle);
        }
    }

    #[test]
    fn pen_filter_selection_preview_consumes_outer_proxy_once() {
        let filter = PenFilterData {
            x: 10.0,
            y: 20.0,
            width: 100.0,
            height: 40.0,
            points: vec![[0.0, 0.0], [1.0, 1.0]],
            stroke_width: 20.0,
            ..PenFilterData::default()
        };
        let mut model = DocumentModel::new();
        let id = model.peek_next_element_id();
        let mut transaction = Transaction::new("insert pen filter");
        transaction.insert_pen_filter(id, ElementMeta::default(), filter.clone());
        model.apply_transaction(transaction).unwrap();

        let proxy = pen_filter_rect_proxy(&filter);
        let Some((SceneDisplayItem::Filter(item), bounds)) =
            scene_item_from_selection_preview(&model, id, proxy, None)
        else {
            panic!("expected a pen filter selection preview");
        };

        assert_eq!((item.width, item.height), (filter.width, filter.height));
        assert_eq!(bounds, pen_filter_bounds(&filter));
    }

    #[test]
    fn serial_connector_text_geometry_roundtrips_paint_bounds() {
        let text = TextData {
            center: Point::new(130.0, 10.0),
            text: "note".to_owned(),
            font_size: 40.0,
            fill: ColorRgba8 {
                r: 0xff,
                g: 0xff,
                b: 0xff,
                a: 0xff,
            },
            layout: TextLayoutSize::new(80.0, 40.0),
            ..TextData::default()
        };
        let SceneDisplayItem::Text(display) = scene_item_from_text(
            ElementId {
                index: 1,
                generation: 1,
            },
            text.clone(),
        ) else {
            panic!("expected a text display item");
        };

        assert_eq!(
            text_paint_bounds(&text_paint_geometry_from_display_item(&display)),
            text_bounds(&text)
        );
    }

    #[test]
    fn serial_display_item_preserves_resolved_stroke_for_connectors() {
        let serial = SerialNumberData {
            center: Point::new(0.0, 0.0),
            diameter: 24.0,
            font_size: 40.0,
            stroke_width: 2.0,
            stroke_rendering_style: snow_draw_engine_core::arrow::StrokeRenderingStyle::Artist,
            stroke_rendering_seed: 45,
            ..SerialNumberData::default()
        };
        let SceneDisplayItem::SerialNumber(display) = scene_item_from_serial_number(
            ElementId {
                index: 0,
                generation: 1,
            },
            serial.clone(),
            None,
        ) else {
            panic!("expected a serial display item");
        };

        let paint = serial_paint_geometry_from_display_item(&display);
        assert_eq!(
            display.stroke_rendering_style,
            serial.stroke_rendering_style
        );
        assert_eq!(display.stroke_rendering_seed, serial.stroke_rendering_seed);
        assert_eq!(paint, SerialPaintGeometry::from_serial(&serial));
        assert!((paint.stroke_width - 4.0).abs() < 1e-9);
    }

    fn preview_rect(center: Point<f64>, width: f64, height: f64) -> RectangleData {
        RectangleData {
            text_element_id: None,
            stroke_rendering_style: Default::default(),
            stroke_rendering_seed: 0,
            rectangle_kind: snow_draw_engine_document::RectangleElementKind::Rectangle,
            highlight_shape: snow_draw_engine_document::HighlightShape::Rectangle,
            center,
            width,
            height,
            rotation: 0.0,
            fill: ColorRgba8::default(),
            fill_style: FillStyle::Solid,
            stroke: ColorRgba8::default(),
            stroke_width: 0.0,
            stroke_style: StrokeStyle::Solid,
            corner_radii: CornerRadii::default(),
            opacity: 1.0,
        }
    }

    #[test]
    fn selection_preview_applies_measured_ink_without_scaling_font() {
        let text = TextData {
            font_size: 20.0,
            auto_resize: false,
            layout: TextLayoutSize::with_content(80.0, 20.0, 80.0, 20.0),
            ..TextData::default()
        };
        let preview = text_with_selection_preview(
            &text,
            &preview_rect(Point::new(0.0, 10.0), 80.0, 40.0),
            Some(TextPreviewPaint {
                id: ElementId {
                    index: 1,
                    generation: 1,
                },
                font_size: None,
                ink: InkBox::new(44.0, 40.0),
            }),
        );
        assert_eq!(
            preview.font_size, 20.0,
            "width-only wrap must keep the font"
        );
        assert_eq!(preview.width(), 80.0);
        assert_eq!(preview.height(), 40.0);
        assert_eq!(preview.layout.ink(), InkBox::new(44.0, 40.0));
    }

    #[test]
    fn selection_preview_measured_ink_replaces_font_scaled_approximation() {
        let text = TextData {
            font_size: 20.0,
            layout: TextLayoutSize::with_content(80.0, 20.0, 80.0, 20.0),
            ..TextData::default()
        };
        let preview = text_with_selection_preview(
            &text,
            &preview_rect(Point::new(0.0, 10.0), 80.0, 40.0),
            Some(TextPreviewPaint {
                id: ElementId {
                    index: 1,
                    generation: 1,
                },
                font_size: Some(40.0),
                ink: InkBox::new(90.0, 38.0),
            }),
        );
        assert_eq!(preview.font_size, 40.0);
        assert_eq!(
            preview.layout.ink(),
            InkBox::new(90.0, 38.0),
            "host-measured ink must replace the font-scaled 160-wide approximation"
        );
    }

    #[test]
    fn rectangle_display_item_preserves_fill_style() {
        let item = scene_item_from_rect(
            ElementId {
                index: 4,
                generation: 2,
            },
            RectangleData {
                text_element_id: None,
                stroke_rendering_style: Default::default(),
                stroke_rendering_seed: 0,
                rectangle_kind: snow_draw_engine_document::RectangleElementKind::Rectangle,
                highlight_shape: snow_draw_engine_document::HighlightShape::Rectangle,
                center: Point::default(),
                width: 80.0,
                height: 60.0,
                rotation: 0.0,
                fill: ColorRgba8::default(),
                fill_style: FillStyle::CrossLine,
                stroke: ColorRgba8::default(),
                stroke_width: 2.0,
                stroke_style: StrokeStyle::Dotted,
                corner_radii: CornerRadii::default(),
                opacity: 0.6,
            },
        );

        let SceneDisplayItem::Rectangle(rectangle) = item else {
            panic!("expected a rectangle display item");
        };
        assert_eq!(rectangle.fill_style, DisplayFillStyle::CrossLine);
        assert_eq!(rectangle.stroke_style, StrokeStyle::Dotted);
        assert_eq!(rectangle.opacity, 0.6);
    }

    #[test]
    fn ui_rectangle_display_item_preserves_fill_style() {
        let item = ui_rect_item(
            UiShapeKind::SelectionCandidateFrame,
            RectangleData {
                text_element_id: None,
                stroke_rendering_style: Default::default(),
                stroke_rendering_seed: 0,
                rectangle_kind: snow_draw_engine_document::RectangleElementKind::Rectangle,
                highlight_shape: snow_draw_engine_document::HighlightShape::Rectangle,
                center: Point::default(),
                width: 80.0,
                height: 60.0,
                rotation: 0.0,
                fill: ColorRgba8::default(),
                fill_style: FillStyle::Line,
                stroke: ColorRgba8::default(),
                stroke_width: 2.0,
                stroke_style: StrokeStyle::Solid,
                corner_radii: CornerRadii::default(),
                opacity: 1.0,
            },
        );

        assert_eq!(item.fill_style, DisplayFillStyle::Line);
    }

    #[test]
    fn closed_line_display_geometry_is_marked_closed() {
        let closed_line = ArrowData::from_global_points(
            &[
                Point::new(10.0, 10.0),
                Point::new(90.0, 10.0),
                Point::new(50.0, 90.0),
                Point::new(10.0, 10.0),
            ],
            ColorRgba8::default(),
            2.0,
            StrokeStyle::Solid,
            ArrowType::Curve,
            None,
            None,
        )
        .unwrap()
        .into_line(
            ColorRgba8 {
                r: 255,
                g: 0,
                b: 0,
                a: 255,
            },
            FillStyle::Line,
        );

        let SceneDisplayItem::Arrow(item) = scene_item_from_arrow_revision(
            ElementId {
                index: 7,
                generation: 3,
            },
            closed_line,
            41,
        ) else {
            panic!("expected a line display item");
        };

        assert!(item.geometry.closed);
        assert_eq!(item.geometry.revision, 41);
        assert_eq!(item.fill_style, DisplayFillStyle::Line);
    }

    #[test]
    fn rectangle_highlight_display_item_uses_multiply_blending() {
        let highlight = RectangleData {
            text_element_id: None,
            stroke_rendering_style: Default::default(),
            stroke_rendering_seed: 0,
            rectangle_kind: snow_draw_engine_document::RectangleElementKind::Rectangle,
            highlight_shape: snow_draw_engine_document::HighlightShape::Rectangle,
            center: Point::default(),
            width: 80.0,
            height: 60.0,
            rotation: 0.0,
            fill: ColorRgba8::default(),
            fill_style: FillStyle::Solid,
            stroke: ColorRgba8::default(),
            stroke_width: 0.0,
            stroke_style: StrokeStyle::Solid,
            corner_radii: CornerRadii::default(),
            opacity: 1.0,
        }
        .into_highlight(snow_draw_engine_document::HighlightShape::Rectangle);
        let SceneDisplayItem::Rectangle(item) = scene_item_from_rect(
            ElementId {
                index: 8,
                generation: 1,
            },
            highlight,
        ) else {
            panic!("expected rectangle-backed highlight");
        };
        assert_eq!(
            item.shape,
            snow_draw_engine_display::DisplayRectangleShape::Rectangle
        );
        assert_eq!(
            item.blend_mode,
            snow_draw_engine_display::DisplayBlendMode::Multiply
        );
    }

    #[test]
    fn pen_highlight_display_item_uses_multiply_blending() {
        let pen = ArrowData::from_global_points(
            &[Point::new(10.0, 20.0), Point::new(50.0, 60.0)],
            ColorRgba8::default(),
            30.0,
            StrokeStyle::Solid,
            ArrowType::Straight,
            None,
            None,
        )
        .unwrap()
        .into_pen_highlight();
        let SceneDisplayItem::Arrow(item) = scene_item_from_arrow(
            ElementId {
                index: 9,
                generation: 1,
            },
            pen,
        ) else {
            panic!("expected arrow-backed pen highlight");
        };
        assert_eq!(
            item.blend_mode,
            snow_draw_engine_display::DisplayBlendMode::Multiply
        );
    }

    #[test]
    fn filter_display_item_preserves_effect_and_normalizes_strength() {
        let filter = FilterData {
            auto_region_id: None,
            center: Point::new(12.0, 18.0),
            width: 80.0,
            height: 40.0,
            rotation: 0.25,
            filter_type: CanvasFilterType::GaussianBlur,
            strength: f64::NAN,
            opacity: 0.65,
        };
        let SceneDisplayItem::Filter(item) = scene_item_from_filter(
            ElementId {
                index: 9,
                generation: 3,
            },
            filter,
        ) else {
            panic!("expected a filter display item");
        };

        assert_eq!(item.filter.filter_type, DisplayFilterType::GaussianBlur);
        assert_eq!(item.filter.strength, 1.0);
        assert_eq!(item.filter.blur_sigma, 36.5);
        assert_eq!(item.filter.sampling_radius, 110.5);
        assert_eq!(item.opacity, 0.65);
        assert_eq!((item.center_x, item.center_y), (12.0, 18.0));
        assert_eq!((item.width, item.height), (80.0, 40.0));
        assert_eq!(item.rotation, 0.25);
    }

    #[test]
    fn color_filter_display_items_ignore_strength() {
        for filter_type in [CanvasFilterType::Grayscale, CanvasFilterType::Inversion] {
            let filter = FilterData {
                filter_type,
                strength: 0.0,
                ..FilterData::default()
            };
            let SceneDisplayItem::Filter(item) = scene_item_from_filter(
                ElementId {
                    index: 9,
                    generation: 4,
                },
                filter,
            ) else {
                panic!("expected a filter display item");
            };

            assert_eq!(item.filter.strength, 1.0);
            assert_eq!(item.filter.sampling_radius, 0.0);
        }
    }

    #[test]
    fn emboss_display_items_preserve_strength_and_spatial_support() {
        let filter = FilterData {
            filter_type: CanvasFilterType::Emboss,
            strength: 0.5,
            ..FilterData::default()
        };
        let SceneDisplayItem::Filter(item) = scene_item_from_filter(
            ElementId {
                index: 9,
                generation: 5,
            },
            filter,
        ) else {
            panic!("expected an emboss display item");
        };

        assert_eq!(item.filter.filter_type, DisplayFilterType::Emboss);
        assert_eq!(item.filter.strength, 0.5);
        assert_eq!(item.filter.sampling_radius, 1.0);

        let pen_filter = PenFilterData::from_global_points(
            &[Point::new(1.0, 2.0), Point::new(8.0, 13.0)],
            CanvasFilterType::Emboss,
            0.25,
            6.0,
            0.8,
        )
        .unwrap();
        let SceneDisplayItem::Filter(pen_item) = scene_item_from_pen_filter(
            ElementId {
                index: 10,
                generation: 5,
            },
            pen_filter,
        ) else {
            panic!("expected an emboss pen-filter display item");
        };
        assert_eq!(pen_item.filter.filter_type, DisplayFilterType::Emboss);
        assert_eq!(pen_item.filter.strength, 0.25);
        assert_eq!(pen_item.filter.sampling_radius, 1.0);

        let preview = PenFilterPreview {
            global_points: vec![Point::new(2.0, 3.0), Point::new(9.0, 14.0)],
            filter_type: CanvasFilterType::Emboss,
            strength: 0.75,
            stroke_width: 7.0,
            opacity: 0.6,
        };
        let Some((SceneDisplayItem::Filter(preview_item), _)) = scene_item_from_pen_filter_preview(
            ElementId {
                index: 11,
                generation: 5,
            },
            &preview,
        ) else {
            panic!("expected an emboss pen-filter preview display item");
        };
        assert_eq!(preview_item.filter.filter_type, DisplayFilterType::Emboss);
        assert_eq!(preview_item.filter.strength, 0.75);
        assert_eq!(preview_item.filter.sampling_radius, 1.0);
    }
}

pub(crate) fn scene_item_from_filter(id: ElementId, filter: FilterData) -> SceneDisplayItem {
    SceneDisplayItem::Filter(FilterDisplayItem {
        id: display_item_id(id),
        center_x: filter.center.x,
        center_y: filter.center.y,
        width: filter.width,
        height: filter.height,
        rotation: filter.rotation,
        points: Vec::new().into(),
        stroke_width: 0.0,
        is_pen_filter: false,
        filter: FilterRenderSpec::resolve(
            match filter.filter_type {
                CanvasFilterType::Mosaic => DisplayFilterType::Mosaic,
                CanvasFilterType::GaussianBlur => DisplayFilterType::GaussianBlur,
                CanvasFilterType::Grayscale => DisplayFilterType::Grayscale,
                CanvasFilterType::Inversion => DisplayFilterType::Inversion,
                CanvasFilterType::Emboss => DisplayFilterType::Emboss,
                CanvasFilterType::Brightness => DisplayFilterType::Brightness,
                CanvasFilterType::RestoreBackground => DisplayFilterType::RestoreBackground,
                CanvasFilterType::SmartErase => DisplayFilterType::SmartErase,
            },
            FilterData::normalized_strength(filter.strength),
        ),
        opacity: filter.opacity,
    })
}

pub(crate) fn scene_item_from_pen_filter(id: ElementId, filter: PenFilterData) -> SceneDisplayItem {
    SceneDisplayItem::Filter(FilterDisplayItem {
        id: display_item_id(id),
        center_x: filter.center().x,
        center_y: filter.center().y,
        width: filter.width,
        height: filter.height,
        rotation: filter.rotation,
        points: filter
            .global_points()
            .iter()
            .map(|point| [point.x, point.y])
            .collect::<Vec<_>>()
            .into(),
        stroke_width: filter.stroke_width,
        is_pen_filter: true,
        filter: FilterRenderSpec::resolve(
            match filter.filter_type {
                CanvasFilterType::Mosaic => DisplayFilterType::Mosaic,
                CanvasFilterType::GaussianBlur => DisplayFilterType::GaussianBlur,
                CanvasFilterType::Grayscale => DisplayFilterType::Grayscale,
                CanvasFilterType::Inversion => DisplayFilterType::Inversion,
                CanvasFilterType::Emboss => DisplayFilterType::Emboss,
                CanvasFilterType::Brightness => DisplayFilterType::Brightness,
                CanvasFilterType::RestoreBackground => DisplayFilterType::RestoreBackground,
                CanvasFilterType::SmartErase => DisplayFilterType::SmartErase,
            },
            FilterData::normalized_strength(filter.strength),
        ),
        opacity: filter.opacity,
    })
}

pub(crate) fn scene_item_from_pen_filter_preview(
    id: ElementId,
    preview: &PenFilterPreview,
) -> Option<(SceneDisplayItem, DrawRect)> {
    if preview.global_points.is_empty()
        || (preview.global_points.len() < 2
            && !matches!(
                preview.filter_type,
                CanvasFilterType::SmartErase | CanvasFilterType::RestoreBackground
            ))
        || !preview.stroke_width.is_finite()
        || preview.stroke_width <= 0.0
        || !preview.opacity.is_finite()
    {
        return None;
    }
    let mut min_x = f64::INFINITY;
    let mut min_y = f64::INFINITY;
    let mut max_x = f64::NEG_INFINITY;
    let mut max_y = f64::NEG_INFINITY;
    let mut points = Vec::with_capacity(preview.global_points.len());
    for point in &preview.global_points {
        if !point.x.is_finite() || !point.y.is_finite() {
            return None;
        }
        min_x = min_x.min(point.x);
        min_y = min_y.min(point.y);
        max_x = max_x.max(point.x);
        max_y = max_y.max(point.y);
        points.push([point.x, point.y]);
    }
    if points.len() == 1 {
        points.push(points[0]);
    }
    let width = max_x - min_x;
    let height = max_y - min_y;
    let center_x = (min_x + max_x) / 2.0;
    let center_y = (min_y + max_y) / 2.0;
    let half_stroke = preview.stroke_width / 2.0;
    let bounds = DrawRect::new(
        min_x - half_stroke,
        min_y - half_stroke,
        max_x + half_stroke,
        max_y + half_stroke,
    );
    Some((
        SceneDisplayItem::Filter(FilterDisplayItem {
            id: display_item_id(id),
            center_x,
            center_y,
            width,
            height,
            rotation: 0.0,
            points: points.into(),
            stroke_width: preview.stroke_width,
            is_pen_filter: true,
            filter: FilterRenderSpec::resolve(
                match preview.filter_type {
                    CanvasFilterType::Mosaic => DisplayFilterType::Mosaic,
                    CanvasFilterType::GaussianBlur => DisplayFilterType::GaussianBlur,
                    CanvasFilterType::Grayscale => DisplayFilterType::Grayscale,
                    CanvasFilterType::Inversion => DisplayFilterType::Inversion,
                    CanvasFilterType::Emboss => DisplayFilterType::Emboss,
                    CanvasFilterType::Brightness => DisplayFilterType::Brightness,
                    CanvasFilterType::RestoreBackground => DisplayFilterType::RestoreBackground,
                    CanvasFilterType::SmartErase => DisplayFilterType::SmartErase,
                },
                FilterData::normalized_strength(preview.strength),
            ),
            opacity: preview.opacity,
        }),
        bounds,
    ))
}

#[cfg(test)]
mod shaft_tests {
    use super::*;
    use snow_draw_engine_core::arrow::ArrowShaftType;

    #[test]
    fn tapered_arrow_scene_and_hover_share_contours_and_fallback() {
        let mut arrow = ArrowData::from_global_points(
            &[Point::new(0.0, 0.0), Point::new(100.0, 0.0)],
            ColorRgba8::default(),
            2.0,
            StrokeStyle::Solid,
            ArrowType::Straight,
            None,
            Some(snow_draw_engine_core::arrow::Arrowhead::TriangleOutline),
        )
        .unwrap();
        arrow.arrow_shaft_type = ArrowShaftType::Tapered;
        let expected = snow_draw_engine_document::tapered_arrow_geometry(&arrow)
            .unwrap()
            .path_commands();
        let SceneDisplayItem::Arrow(scene) = scene_item_from_arrow(
            ElementId {
                index: 0,
                generation: 0,
            },
            arrow.clone(),
        ) else {
            panic!("expected arrow")
        };
        assert_eq!(scene.path_commands, expected);
        assert_eq!(scene.geometry.flattened_commands(), expected);
        assert!(
            scene.arrowhead_primitives.is_empty(),
            "joined head is already in the contour"
        );
        let hover = hover_arrow_item(&arrow, 2.0);
        assert_eq!(hover.path_commands, expected);
        let frame = snow_draw_engine_display::FrameView::default();
        let bounds = crate::item_bounds::overlay_display_item_bounds(
            &snow_draw_engine_display::OverlayDisplayItem::FocusConnection(hover),
            frame,
        )
        .unwrap();
        assert!(
            bounds.min_y <= scene.geometry.canvas_bounds[1] + frame.surface.height as f64 * 0.5
        );
        assert!(
            bounds.max_y >= scene.geometry.canvas_bounds[3] + frame.surface.height as f64 * 0.5
        );

        arrow.start_arrowhead = Some(snow_draw_engine_core::arrow::Arrowhead::Arrow);
        arrow.end_arrowhead = Some(snow_draw_engine_core::arrow::Arrowhead::Arrow);
        let expected = snow_draw_engine_document::tapered_arrow_geometry(&arrow)
            .unwrap()
            .path_commands();
        let SceneDisplayItem::Arrow(scene) = scene_item_from_arrow(
            ElementId {
                index: 0,
                generation: 0,
            },
            arrow.clone(),
        ) else {
            panic!("expected arrow")
        };
        assert_eq!(scene.path_commands, expected);
        assert_eq!(scene.arrow_shaft_type, ArrowShaftType::Tapered);
        assert!(
            scene.arrowhead_primitives.is_empty(),
            "both filled widening heads belong to the same contour"
        );

        arrow.end_arrowhead = Some(snow_draw_engine_core::arrow::Arrowhead::Circle);
        let SceneDisplayItem::Arrow(scene) = scene_item_from_arrow(
            ElementId {
                index: 0,
                generation: 0,
            },
            arrow.clone(),
        ) else {
            panic!("expected arrow")
        };
        assert_eq!(scene.arrow_shaft_type, ArrowShaftType::Plain);
        assert_eq!(scene.path_commands, arrow.path_commands());
        assert_eq!(arrow.arrow_shaft_type, ArrowShaftType::Tapered);
    }
}

pub(crate) fn scene_item_from_speech_bubble(
    id: ElementId,
    bubble: &snow_draw_engine_document::SpeechBubbleData,
) -> SceneDisplayItem {
    let mut proxy = snow_draw_engine_document::speech_bubble_body_proxy(bubble);
    // This rectangle carries placement and paint attributes only. The bubble
    // contour below is authoritative, including its disconnected circle trails.
    if proxy.highlight_shape == snow_draw_engine_document::HighlightShape::ThoughtBubble {
        proxy.highlight_shape = snow_draw_engine_document::HighlightShape::Rectangle;
    }
    let SceneDisplayItem::Rectangle(body) = scene_item_from_rect(id, proxy) else {
        unreachable!()
    };
    let geometry = Arc::new(snow_draw_engine_document::speech_bubble_path_geometry(
        bubble,
    ));
    let path_commands = geometry
        .chunks
        .iter()
        .flat_map(|chunk| chunk.commands.iter().copied())
        .collect();
    let path = ArrowDisplayItem {
        arrow_outline_color: snow_draw_engine_core::arrow::default_arrow_outline_color(),
        arrow_outline_width: 0.0,
        stroke_rendering_style: body.stroke_rendering_style,
        stroke_rendering_seed: body.stroke_rendering_seed,
        brush_mode: Default::default(),
        pressure_geometry: None,
        id: display_item_id(id),
        bound_text_id: bubble.text_element_id.map(display_item_id),
        label_bounds: None,
        bound_text_overlay: false,
        points: Vec::new(),
        path_commands,
        geometry,
        arrow_type: ArrowType::Straight,
        arrow_shaft_type: Default::default(),
        arrow_ratio: 1.0,
        start_arrowhead: None,
        end_arrowhead: None,
        stroke: body.stroke,
        stroke_width: body.stroke_width,
        stroke_style: body.stroke_style,
        fill: body.fill,
        fill_style: body.fill_style,
        arrowhead_primitives: Vec::new(),
        opacity: body.opacity,
        is_free_draw: false,
        blend_mode: Default::default(),
    };
    SceneDisplayItem::SpeechBubble(snow_draw_engine_display::SpeechBubbleDisplayItem { body, path })
}
