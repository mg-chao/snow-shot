use crate::{
    ElementData, ElementRecord, FillStyle, FilterData, HighlightShape, PenFilterData,
    RectangleData, SerialNumberData, SerialNumberTextConnection, SerialNumberType, StrokeStyle,
    TextData, TextHorizontalAlign, TextLayoutRect, TextLayoutSize, TextVerticalAlign,
    arrow_is_degenerate, validate_arrow, validate_free_draw,
};
use snow_draw_engine_core::{
    ColorRgba8, CornerRadii, DrawRect, ErrorCode, Point, rotated_rect_extents,
};

pub const MIN_TEXT_FONT_SIZE: f64 = 6.0;
pub const MIN_SERIAL_NUMBER_FONT_SIZE: f64 = MIN_TEXT_FONT_SIZE;
pub(crate) const SHAPE_CONNECTOR_GAP: f64 = 8.0;
const MIN_SERIAL_NUMBER_BOUND_TEXT_GAP: f64 = 18.0;
const SERIAL_NUMBER_BOUND_TEXT_GAP_PER_FONT_SIZE: f64 = MIN_SERIAL_NUMBER_BOUND_TEXT_GAP / 21.0;
const SERIAL_NUMBER_CANONICAL_FONT_SIZE: f64 = 16.0;
const SERIAL_NUMBER_DIAMETER_PADDING_PER_LINE_HEIGHT: f64 = 0.20;
const SERIAL_NUMBER_STROKE_REFERENCE_FONT_SIZE: f64 = 20.0;
const SERIAL_NUMBER_SQUARE_CORNER_RADIUS_PER_FONT_SIZE: f64 = 0.20;
const TEXT_BACKGROUND_HORIZONTAL_PADDING_PER_LINE_HEIGHT: f64 = 0.32;
const TEXT_BACKGROUND_VERTICAL_PADDING_PER_LINE_HEIGHT: f64 = 0.1;

pub fn validate_rectangle(rect: &RectangleData) -> Result<(), ErrorCode> {
    if rect.highlight_shape == crate::HighlightShape::ThoughtBubble {
        return Err(ErrorCode::InvalidArgument);
    }
    validate_rectangle_properties(rect)
}

pub(crate) fn validate_rectangle_properties(rect: &RectangleData) -> Result<(), ErrorCode> {
    if rect.text_element_id.is_some()
        && rect.rectangle_kind != crate::RectangleElementKind::Rectangle
    {
        return Err(ErrorCode::InvalidArgument);
    }
    let scalar_fields = [
        rect.center.x,
        rect.center.y,
        rect.width,
        rect.height,
        rect.rotation,
        rect.stroke_width,
        rect.corner_radii.top_left,
        rect.corner_radii.top_right,
        rect.corner_radii.bottom_right,
        rect.corner_radii.bottom_left,
        rect.opacity,
    ];
    if scalar_fields.iter().any(|value| !value.is_finite()) {
        return Err(ErrorCode::InvalidArgument);
    }
    if rect.width < 0.0
        || rect.height < 0.0
        || rect.stroke_width < 0.0
        || rect.corner_radii.top_left < 0.0
        || rect.corner_radii.top_right < 0.0
        || rect.corner_radii.bottom_right < 0.0
        || rect.corner_radii.bottom_left < 0.0
        || rect.opacity < 0.0
        || rect.opacity > 1.0
    {
        return Err(ErrorCode::InvalidArgument);
    }
    if rect.is_spotlight()
        && (rect.opacity != 1.0
            || rect.fill.a != 0
            || rect.stroke.a != 0
            || rect.stroke_width != 0.0)
    {
        return Err(ErrorCode::InvalidArgument);
    }
    // A diamond's tip order exchanges the legacy width and height pairs under reflection.
    if !(corner_radii_fit_within_rect(rect.width, rect.height, rect.corner_radii)
        || (rect.highlight_shape == HighlightShape::Diamond
            && corner_radii_fit_within_rect(rect.height, rect.width, rect.corner_radii)))
    {
        return Err(ErrorCode::InvalidArgument);
    }
    Ok(())
}

pub fn validate_element_data(data: &ElementData) -> Result<(), ErrorCode> {
    match data {
        ElementData::Rectangle(rect) => validate_rectangle(rect),
        ElementData::SpeechBubble(value) => crate::validate_speech_bubble(value),
        ElementData::Magnifier(value) => crate::validate_magnifier(value),
        ElementData::Filter(filter) => validate_filter(filter),
        ElementData::PenFilter(filter) => validate_pen_filter(filter),
        ElementData::Arrow(arrow) => validate_arrow(arrow),
        ElementData::FreeDraw(free_draw) => validate_free_draw(free_draw),
        ElementData::Text(text) => validate_text(text),
        ElementData::SerialNumber(serial) => validate_serial_number(serial),
    }
}

pub fn normalize_corner_radii(width: f64, height: f64, radii: CornerRadii) -> CornerRadii {
    if width <= 0.0 || height <= 0.0 {
        return CornerRadii::default();
    }

    radii.scaled(corner_radii_scale(width, height, radii))
}

pub(crate) fn corner_radii_scale(width: f64, height: f64, radii: CornerRadii) -> f64 {
    let constraints = [
        scale_constraint(width, radii.top_left + radii.top_right),
        scale_constraint(width, radii.bottom_left + radii.bottom_right),
        scale_constraint(height, radii.top_left + radii.bottom_left),
        scale_constraint(height, radii.top_right + radii.bottom_right),
    ];
    constraints.into_iter().fold(1.0, f64::min).clamp(0.0, 1.0)
}

pub fn corner_radii_fit_within_rect(width: f64, height: f64, radii: CornerRadii) -> bool {
    let epsilon = 1e-9;
    radii.top_left + radii.top_right <= width + epsilon
        && radii.bottom_left + radii.bottom_right <= width + epsilon
        && radii.top_left + radii.bottom_left <= height + epsilon
        && radii.top_right + radii.bottom_right <= height + epsilon
}

/// Reflect a shape's corner radii in its local axes.
pub fn flipped_corner_radii(
    shape: HighlightShape,
    mut radii: CornerRadii,
    flip_x: bool,
    flip_y: bool,
) -> CornerRadii {
    if shape == HighlightShape::Diamond {
        if flip_x {
            std::mem::swap(&mut radii.top_right, &mut radii.bottom_left);
        }
        if flip_y {
            std::mem::swap(&mut radii.top_left, &mut radii.bottom_right);
        }
        return radii;
    }
    if flip_x {
        std::mem::swap(&mut radii.top_left, &mut radii.top_right);
        std::mem::swap(&mut radii.bottom_left, &mut radii.bottom_right);
    }
    if flip_y {
        std::mem::swap(&mut radii.top_left, &mut radii.bottom_left);
        std::mem::swap(&mut radii.top_right, &mut radii.bottom_right);
    }
    radii
}

fn scale_constraint(limit: f64, sum: f64) -> f64 {
    if sum <= 0.0 {
        1.0
    } else {
        (limit.max(0.0) / sum).min(1.0)
    }
}

/// Conservative ink bounds; logical frames and snapping continue using rect_bounds.
pub fn rect_paint_bounds(rect: &RectangleData) -> DrawRect {
    let bounds = rect_bounds(rect);
    let outset = rectangle_stroke_rendering_outset(rect);
    DrawRect::new(
        bounds.min_x - outset,
        bounds.min_y - outset,
        bounds.max_x + outset,
        bounds.max_y + outset,
    )
}

fn rectangle_stroke_rendering_outset(rect: &RectangleData) -> f64 {
    if rect.is_highlight() || rect.is_spotlight() || rect.stroke.a == 0 || rect.stroke_width <= 0.0
    {
        return 0.0;
    }
    snow_draw_engine_core::arrow::stroke_rendering_outset(rect.stroke_rendering_style, f64::MAX)
}

pub fn rect_bounds(rect: &RectangleData) -> DrawRect {
    let (extent_x, extent_y) =
        rotated_rect_extents(rect.width, rect.height, rect.rotation, rect.stroke_width);
    DrawRect::new(
        rect.center.x - extent_x,
        rect.center.y - extent_y,
        rect.center.x + extent_x,
        rect.center.y + extent_y,
    )
}

impl Default for TextData {
    fn default() -> Self {
        Self {
            mirrored: false,
            center: Point::default(),
            layout: TextLayoutSize::new(1.0, 36.0),
            rotation: 0.0,
            text: String::new(),
            text_ink_reserve: 0.0,
            color: ColorRgba8 {
                r: 0xf4,
                g: 0x21,
                b: 0x2c,
                a: 0xff,
            },
            font_size: 30.0,
            font_family: None,
            bold: false,
            italic: false,
            fill: ColorRgba8::default(),
            fill_style: FillStyle::Solid,
            stroke: ColorRgba8 {
                r: 0xff,
                g: 0xcc,
                b: 0xc7,
                a: 0xff,
            },
            stroke_width: 0.0,
            corner_radii: CornerRadii::splat(6.0),
            horizontal_align: TextHorizontalAlign::Left,
            vertical_align: TextVerticalAlign::Center,
            auto_resize: true,
            opacity: 1.0,
        }
    }
}

impl Default for SerialNumberData {
    fn default() -> Self {
        Self {
            mirrored: false,
            center: Point::default(),
            diameter: 21.0,
            rotation: 0.0,
            number: 1,
            serial_number_type: crate::SerialNumberType::OutlinedCircle,
            numeric_type: crate::SerialNumberNumericType::Arabic,
            color: ColorRgba8 {
                r: 0xf4,
                g: 0x21,
                b: 0x2c,
                a: 0xff,
            },
            fill: ColorRgba8::default(),
            fill_style: FillStyle::Solid,
            font_size: 24.0,
            font_family: None,
            stroke_width: 2.0,
            stroke_style: StrokeStyle::Solid,
            stroke_rendering_style: Default::default(),
            stroke_rendering_seed: 0,
            opacity: 1.0,
            text_element_id: None,
        }
    }
}

pub fn normalize_font_family(font_family: Option<String>) -> Option<String> {
    font_family
        .map(|value| value.trim().to_owned())
        .filter(|value| !value.is_empty())
}

pub fn text_line_height(font_size: f64) -> f64 {
    sanitize_non_negative(font_size).max(1.0) * 1.2
}

pub fn validate_text_layout_size(layout: TextLayoutSize) -> Result<TextLayoutSize, ErrorCode> {
    // Ink cannot be invalid here: `TextLayoutSize` normalizes any host report
    // into "measured" or "unmeasured" at construction.
    if !layout.width().is_finite()
        || !layout.height().is_finite()
        || layout.width() <= 0.0
        || layout.height() <= 0.0
    {
        return Err(ErrorCode::InvalidArgument);
    }
    Ok(layout)
}

pub fn resolve_text_layout_rect(text: &TextData) -> TextLayoutRect {
    TextLayoutRect {
        center: text.center,
        width: sanitize_positive(text.width(), 1.0),
        height: sanitize_positive(text.height(), text_line_height(text.font_size)),
        rotation: text.rotation,
    }
}

// A host-measured `TextLayoutSize` is one wrap rectangle plus one painted ink
// box. `TextData.layout` stores that value as a whole, so call sites cannot
// copy wrap size and leave the previous text's ink behind.

/// Stores a host-measured layout on an element the host has already
/// positioned (creation, draft commit, measurement overlays): the wrap
/// rectangle and ink box replace whatever the element carried before.
pub fn text_with_measured_layout(
    text: &TextData,
    layout: TextLayoutSize,
) -> Result<TextData, ErrorCode> {
    let layout = validate_text_layout_size(layout)?;
    let mut updated = text.clone();
    updated.layout = layout;
    Ok(updated)
}

/// Center shift that holds an element's pinned edges still while its measured
/// size changes: horizontally per the alignment, vertically the top edge.
/// One definition, shared by every layout application that pins an edge.
fn pinned_alignment_deltas(text: &TextData, width: f64, height: f64) -> (f64, f64) {
    let delta_x = match text.horizontal_align {
        TextHorizontalAlign::Left => (width - text.width()) / 2.0,
        TextHorizontalAlign::Center => 0.0,
        TextHorizontalAlign::Right => -(width - text.width()) / 2.0,
    };
    (delta_x, (height - text.height()) / 2.0)
}

/// The center after moving by the pinned-edge deltas, rotated into document
/// space so rotated elements pin the same edges.
fn center_shifted_by(text: &TextData, delta_x: f64, delta_y: f64) -> Point<f64> {
    let cos = text.rotation.cos();
    let sin = text.rotation.sin();
    Point::new(
        text.center.x + cos * delta_x - sin * delta_y,
        text.center.y + sin * delta_x + cos * delta_y,
    )
}

/// Stores a host-measured layout on a label whose alignment edge is pinned by
/// an ongoing placement (the serial drag holds the label's aligned edge under
/// the pointer): the measured wrap rectangle and ink box always replace the
/// stored geometry — including for labels that do not auto-resize, whose
/// placeholder would otherwise silently survive — and the center shifts so the
/// pinned edge holds still.
pub fn text_with_pinned_alignment_layout(
    text: &TextData,
    layout: TextLayoutSize,
) -> Result<TextData, ErrorCode> {
    let layout = validate_text_layout_size(layout)?;
    let mut updated = text.clone();
    let (delta_x, delta_y) = pinned_alignment_deltas(&updated, layout.width(), layout.height());
    updated.center = center_shifted_by(&updated, delta_x, delta_y);
    updated.layout = layout;
    Ok(updated)
}

/// Stores only the painted ink of a host measurement, for fixed-width elements
/// that keep their configured wrap rectangle (creation from style defaults).
pub fn text_with_measured_ink(
    text: &TextData,
    layout: TextLayoutSize,
) -> Result<TextData, ErrorCode> {
    let layout = validate_text_layout_size(layout)?;
    let mut updated = text.clone();
    updated.layout = updated.layout.with_ink(layout.ink());
    Ok(updated)
}

/// Re-fits a fixed-width element to a re-measured layout: the wrap width
/// stays, the measured height and ink box replace the stored ones, and the
/// center follows the vertical growth so the painted top edge holds still.
pub fn text_with_wrapped_layout(
    text: &TextData,
    layout: TextLayoutSize,
) -> Result<TextData, ErrorCode> {
    let layout = validate_text_layout_size(layout)?;
    let mut updated = text.clone();
    let (_, delta_y) = pinned_alignment_deltas(&updated, layout.width(), layout.height());
    updated.center = center_shifted_by(&updated, 0.0, delta_y);
    updated.layout = updated
        .layout
        .with_wrapped_height(layout.height(), layout.ink());
    Ok(updated)
}

/// Applies a host-measured layout under the element's resize policy: an
/// auto-resizing label pins its aligned edges exactly like an ongoing
/// placement; a fixed-width label keeps its configured wrap rectangle.
pub fn text_with_auto_resize_layout(
    text: &TextData,
    layout: TextLayoutSize,
) -> Result<TextData, ErrorCode> {
    if text.auto_resize {
        text_with_pinned_alignment_layout(text, layout)
    } else {
        validate_text_layout_size(layout)?;
        Ok(text.clone())
    }
}

pub fn text_with_content_and_layout(
    text: &TextData,
    content: impl Into<String>,
    layout: TextLayoutSize,
) -> Result<TextData, ErrorCode> {
    let mut updated = if text.auto_resize {
        text_with_auto_resize_layout(text, layout)?
    } else {
        // Fixed-width text keeps its wrap rectangle; the re-measured height
        // and ink box still apply, otherwise the stored rectangle would no
        // longer describe what the frame paints.
        text_with_wrapped_layout(text, layout)?
    };
    updated.text = content.into();
    Ok(updated)
}

pub fn serial_number_bound_text_rect(
    serial: &SerialNumberData,
    text: &TextData,
    layout: TextLayoutSize,
) -> Result<TextLayoutRect, ErrorCode> {
    let layout = validate_text_layout_size(layout)?;
    let gap = (text.font_size.max(0.0) * SERIAL_NUMBER_BOUND_TEXT_GAP_PER_FONT_SIZE)
        .max(MIN_SERIAL_NUMBER_BOUND_TEXT_GAP)
        .max(resolve_serial_number_stroke_width(serial) * 2.0);
    Ok(TextLayoutRect {
        center: Point {
            x: serial.center.x + serial.diameter.max(0.0) / 2.0 + gap + layout.width() / 2.0,
            y: serial.center.y,
        },
        width: layout.width(),
        height: layout.height(),
        rotation: 0.0,
    })
}

/// Geometry the frame actually paints for a text item. Serial connectors and
/// host dirty regions must derive from this, not from a parallel reconstruction
/// of the document element, so drafts and live previews cannot drift.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct TextPaintGeometry {
    pub center: Point<f64>,
    pub width: f64,
    pub height: f64,
    pub rotation: f64,
    /// Painted ink size (widest line × laid-out height), resolved to at least
    /// the item size when the host has not measured it. The painter paints the
    /// background pill per line inside this box, aligned per the fields below.
    pub content_width: f64,
    pub content_height: f64,
    pub horizontal_align: TextHorizontalAlign,
    pub vertical_align: TextVerticalAlign,
    pub has_text: bool,
    pub font_size: f64,
    pub fill: ColorRgba8,
    pub fill_style: FillStyle,
    pub stroke: ColorRgba8,
    pub stroke_width: f64,
    pub text_ink_reserve: f64,
}

impl TextPaintGeometry {
    pub fn from_text(text: &TextData) -> Self {
        let (content_width, content_height) = text.layout.ink_or_wrap();
        Self {
            center: text.center,
            width: text.width(),
            height: text.height(),
            rotation: text.rotation,
            content_width,
            content_height,
            horizontal_align: text.horizontal_align.in_canvas(text.mirrored),
            vertical_align: text.vertical_align,
            has_text: !text.text.is_empty(),
            font_size: text.font_size,
            fill: text.fill,
            fill_style: text.fill_style,
            stroke: text.stroke,
            stroke_width: text.stroke_width,
            text_ink_reserve: text.text_ink_reserve,
        }
    }
}

/// Center of the painted content box, offset from the item center by the
/// alignment slack. Mirrors how the host painter positions the text document
/// inside the item rectangle (`verticalTextOffsetForItem`, QTextOption
/// alignment): the content hugs the aligned edge, the item rectangle keeps the
/// wrap width and the stored layout height.
pub fn text_content_center(text: &TextPaintGeometry) -> Point<f64> {
    let width_slack = text.width - text.content_width;
    let height_slack = text.height - text.content_height;
    let offset_x = match text.horizontal_align {
        TextHorizontalAlign::Left => -width_slack / 2.0,
        TextHorizontalAlign::Center => 0.0,
        TextHorizontalAlign::Right => width_slack / 2.0,
    };
    let offset_y = match text.vertical_align {
        TextVerticalAlign::Top => -height_slack / 2.0,
        TextVerticalAlign::Center => 0.0,
        TextVerticalAlign::Bottom => height_slack / 2.0,
    };
    let cos = text.rotation.cos();
    let sin = text.rotation.sin();
    Point {
        x: text.center.x + cos * offset_x - sin * offset_y,
        y: text.center.y + sin * offset_x + cos * offset_y,
    }
}

/// Geometry the frame actually paints for a serial badge. `stroke_width` and
/// `corner_radius` are the resolved paint values, not the document storage
/// values; converting a display item back into `SerialNumberData` and resolving
/// again would double-scale the stroke.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct SerialPaintGeometry {
    pub center: Point<f64>,
    pub diameter: f64,
    pub rotation: f64,
    pub serial_number_type: SerialNumberType,
    pub stroke_width: f64,
    pub corner_radius: f64,
}

impl SerialPaintGeometry {
    pub fn from_serial(serial: &SerialNumberData) -> Self {
        Self {
            center: serial.center,
            diameter: serial.diameter,
            rotation: serial.rotation,
            serial_number_type: serial.serial_number_type,
            stroke_width: resolve_serial_number_stroke_width(serial),
            corner_radius: resolve_serial_number_square_corner_radius(serial),
        }
    }
}

pub fn resolve_serial_number_text_connection(
    serial: &SerialNumberData,
    text: &TextData,
) -> Option<SerialNumberTextConnection> {
    resolve_serial_paint_text_connection(
        &SerialPaintGeometry::from_serial(serial),
        &TextPaintGeometry::from_text(text),
    )
}

pub fn resolve_shape_text_connection(
    shape: &RectangleData,
    text: &TextData,
) -> Option<SerialNumberTextConnection> {
    resolve_shape_paint_text_connection(shape, &TextPaintGeometry::from_text(text))
}

/// Resolve an external label against the actual rotated, stroked shape contour.
/// The text attachment follows the same ink-box and underline rules as serial labels.
pub fn resolve_shape_paint_text_connection(
    shape: &RectangleData,
    text: &TextPaintGeometry,
) -> Option<SerialNumberTextConnection> {
    if shape.rectangle_kind != crate::RectangleElementKind::Rectangle
        || shape.stroke_width <= 0.0
        || shape.width <= 0.0
        || shape.height <= 0.0
        || text.width <= 0.0
        || text.height <= 0.0
    {
        return None;
    }
    let text_bounds = text_bounds_with_outset(text, 0.0, 0.0);
    if draw_rect_width(text_bounds) <= 0.0 || draw_rect_height(text_bounds) <= 0.0 {
        return None;
    }
    let attachment = serial_text_attachment(rect_bounds(shape), text_bounds, shape.center.x);
    let dx = attachment.anchor.x - shape.center.x;
    let dy = attachment.anchor.y - shape.center.y;
    let distance = dx.hypot(dy);
    let half_line_width = shape.stroke_width / 2.0;
    if distance <= half_line_width {
        return None;
    }
    let (sin, cos) = shape.rotation.sin_cos();
    let ux = dx / distance;
    let uy = dy / distance;
    let local_x = ux * cos + uy * sin;
    let local_y = -ux * sin + uy * cos;
    let edge = shape_stroke_ray_edge_distance(shape, Point::new(local_x, local_y));
    // The connector has a round cap; its painted end must clear the contour.
    let start_offset = edge + SHAPE_CONNECTOR_GAP + half_line_width;
    if distance <= start_offset + half_line_width {
        return None;
    }
    Some(SerialNumberTextConnection {
        start: Point::new(
            shape.center.x + ux * start_offset,
            shape.center.y + uy * start_offset,
        ),
        end: Point::new(
            attachment.anchor.x - ux * half_line_width,
            attachment.anchor.y - uy * half_line_width,
        ),
        text_baseline_start: attachment.text_baseline_start,
        text_baseline_end: attachment.text_baseline_end,
    })
}

fn ray_exit_distance(
    direction: Point<f64>,
    mut high: f64,
    contains: impl Fn(Point<f64>) -> bool,
) -> f64 {
    let mut low = 0.0;
    for _ in 0..48 {
        let middle = f64::midpoint(low, high);
        if contains(Point::new(direction.x * middle, direction.y * middle)) {
            low = middle;
        } else {
            high = middle;
        }
    }
    high
}

fn shape_stroke_ray_edge_distance(shape: &RectangleData, direction: Point<f64>) -> f64 {
    use crate::HighlightShape;
    let a = shape.width / 2.0;
    let b = shape.height / 2.0;
    let outset = shape.stroke_width / 2.0;
    let radii = crate::normalize_shape_corner_radii(
        shape.highlight_shape,
        shape.width,
        shape.height,
        shape.corner_radii,
    );
    if shape.highlight_shape == HighlightShape::Ellipse
        || shape.stroke_rendering_style
            != snow_draw_engine_core::arrow::StrokeRenderingStyle::Architect
    {
        // Smooth ellipses and the sketch renderer's round joins use a normal
        // offset, unlike the architect renderer's sharp mitered corners.
        return ray_exit_distance(direction, a.hypot(b) + outset, |point| {
            crate::magnifier::contour_distance(shape.highlight_shape, a, b, radii, point.x, point.y)
                <= outset
        });
    }
    let expand_radius = |radius: f64| if radius > 0.0 { radius + outset } else { 0.0 };
    let outer_radii = CornerRadii {
        top_left: expand_radius(radii.top_left),
        top_right: expand_radius(radii.top_right),
        bottom_right: expand_radius(radii.bottom_right),
        bottom_left: expand_radius(radii.bottom_left),
    };
    if shape.highlight_shape == HighlightShape::Rectangle {
        let outer_a = a + outset;
        let outer_b = b + outset;
        return ray_exit_distance(direction, outer_a.hypot(outer_b), |point| {
            crate::magnifier::contour_distance(
                HighlightShape::Rectangle,
                outer_a,
                outer_b,
                outer_radii,
                point.x,
                point.y,
            ) == 0.0
        });
    }

    // Offsetting a rhombus preserves its edge directions. Existing circular
    // corners grow around the same centers; zero-radius tips stay sharp.
    let edge = a.hypot(b);
    let outer_a = a + outset * (edge / b);
    let outer_b = b + outset * (edge / a);
    let contour = crate::RoundedDiamond::new(outer_a * 2.0, outer_b * 2.0, outer_radii);
    // Qt::MiterJoin limits extension along each offset edge to two pen widths.
    // Acute, unrounded tips are clipped by the line between those endpoints.
    let tip_limit = |half_size: f64, sine: f64, cosine: f64, radius: f64| {
        if radius > 0.0 || cosine <= 4.0 * sine {
            half_size + outset / sine
        } else {
            half_size + outset * (sine + 4.0 * cosine)
        }
    };
    let left = tip_limit(a, b / edge, a / edge, radii.bottom_left);
    let right = tip_limit(a, b / edge, a / edge, radii.top_right);
    let top = tip_limit(b, a / edge, b / edge, radii.top_left);
    let bottom = tip_limit(b, a / edge, b / edge, radii.bottom_right);
    ray_exit_distance(direction, left.max(right).hypot(top.max(bottom)), |point| {
        point.x >= -left
            && point.x <= right
            && point.y >= -top
            && point.y <= bottom
            && contour.contains(point)
    })
}

pub fn resolve_serial_paint_text_connection(
    serial: &SerialPaintGeometry,
    text: &TextPaintGeometry,
) -> Option<SerialNumberTextConnection> {
    let line_width = serial.stroke_width;
    if line_width <= 0.0 || serial.diameter <= 0.0 || text.width <= 0.0 || text.height <= 0.0 {
        return None;
    }

    let serial_bounds = serial_paint_bounds(serial);
    // Connectors ignore the text background fill and stroke halo: the
    // underline always sits on the aligned ink box, the same geometry
    // unfilled text resolves to.
    let text_bounds = text_bounds_with_outset(text, 0.0, 0.0);
    if draw_rect_width(text_bounds) <= 0.0 || draw_rect_height(text_bounds) <= 0.0 {
        return None;
    }

    let center = serial.center;
    let attachment = serial_text_attachment(serial_bounds, text_bounds, center.x);
    let dx = attachment.anchor.x - center.x;
    let dy = attachment.anchor.y - center.y;
    let distance = (dx * dx + dy * dy).sqrt();
    let half_line_width = line_width / 2.0;
    if distance <= half_line_width {
        return None;
    }
    let ux = dx / distance;
    let uy = dy / distance;
    let shape_edge_offset = serial_paint_ray_edge_distance(serial, ux, uy);
    let start_offset = shape_edge_offset + SHAPE_CONNECTOR_GAP;
    if distance <= start_offset + half_line_width {
        return None;
    }

    Some(SerialNumberTextConnection {
        start: Point {
            x: center.x + ux * start_offset,
            y: center.y + uy * start_offset,
        },
        end: Point {
            x: attachment.anchor.x - ux * half_line_width,
            y: attachment.anchor.y - uy * half_line_width,
        },
        text_baseline_start: attachment.text_baseline_start,
        text_baseline_end: attachment.text_baseline_end,
    })
}

fn serial_paint_ray_edge_distance(serial: &SerialPaintGeometry, ux: f64, uy: f64) -> f64 {
    let solid_outset = if serial.serial_number_type.is_solid() {
        serial.stroke_width / 2.0
    } else {
        0.0
    };
    let half_extent = serial.diameter.max(0.0) / 2.0 + solid_outset;
    if !serial.serial_number_type.is_square() {
        return half_extent;
    }

    let cos_rotation = serial.rotation.cos();
    let sin_rotation = serial.rotation.sin();
    let local_x = cos_rotation * ux + sin_rotation * uy;
    let local_y = -sin_rotation * ux + cos_rotation * uy;
    let radius = (serial.corner_radius + solid_outset).min(half_extent);
    let inner_extent = half_extent - radius;
    let inside = |distance: f64| {
        let x = (local_x * distance).abs();
        let y = (local_y * distance).abs();
        let corner_x = (x - inner_extent).max(0.0);
        let corner_y = (y - inner_extent).max(0.0);
        x <= half_extent
            && y <= half_extent
            && corner_x * corner_x + corner_y * corner_y <= radius * radius + 1e-9
    };
    let mut low = 0.0;
    let mut high = half_extent * std::f64::consts::SQRT_2;
    for _ in 0..48 {
        let middle = (low + high) / 2.0;
        if inside(middle) {
            low = middle;
        } else {
            high = middle;
        }
    }
    low
}

#[derive(Clone, Copy, Debug, PartialEq)]
struct SerialTextAttachment {
    anchor: Point<f64>,
    text_baseline_start: Option<Point<f64>>,
    text_baseline_end: Option<Point<f64>>,
}

fn serial_text_attachment(
    serial_bounds: DrawRect,
    text_bounds: DrawRect,
    serial_center_x: f64,
) -> SerialTextAttachment {
    let is_above = text_bounds.max_y < serial_bounds.min_y;
    let is_below = text_bounds.min_y > serial_bounds.max_y;
    let centered_horizontally =
        serial_center_x >= text_bounds.min_x && serial_center_x <= text_bounds.max_x;
    if centered_horizontally && is_above {
        return SerialTextAttachment {
            anchor: Point {
                x: serial_center_x,
                y: text_bounds.max_y,
            },
            text_baseline_start: None,
            text_baseline_end: None,
        };
    }
    if centered_horizontally && is_below {
        return SerialTextAttachment {
            anchor: Point {
                x: serial_center_x,
                y: text_bounds.min_y,
            },
            text_baseline_start: None,
            text_baseline_end: None,
        };
    }

    let anchor_x = serial_center_x.clamp(text_bounds.min_x, text_bounds.max_x);
    let baseline_y = text_bounds.max_y;
    SerialTextAttachment {
        anchor: Point {
            x: anchor_x,
            y: baseline_y,
        },
        text_baseline_start: Some(Point {
            x: text_bounds.min_x,
            y: baseline_y,
        }),
        text_baseline_end: Some(Point {
            x: text_bounds.max_x,
            y: baseline_y,
        }),
    }
}

/// Padding the painter draws around every text line for the background fill.
/// This is the published paint contract: the host painter consumes it through
/// `snow_scene_text_fill_outset` instead of measuring its own padding. One
/// definition, so the painted pill and the dirty regions cannot drift apart.
pub fn text_fill_outset(text: &TextPaintGeometry) -> (f64, f64) {
    if text.fill_style.is_visible(text.fill) && text.font_size > 0.0 {
        let line_height = text_line_height(text.font_size);
        (
            line_height * TEXT_BACKGROUND_HORIZONTAL_PADDING_PER_LINE_HEIGHT,
            line_height * TEXT_BACKGROUND_VERTICAL_PADDING_PER_LINE_HEIGHT,
        )
    } else {
        (0.0, 0.0)
    }
}

/// Conservative ink outset combining the fill padding with the text stroke
/// halo. Dirty regions and visibility culling must use this, because they have
/// to cover everything the frame paints; edge decorations must not.
pub fn text_paint_outset(text: &TextPaintGeometry) -> (f64, f64) {
    let can_paint_text = text.has_text && text.font_size > 0.0;
    let stroke_outset = if can_paint_text && text.stroke.a != 0 {
        text.stroke_width.max(0.0) / 2.0
    } else {
        0.0
    };
    let (fill_outset_x, fill_outset_y) = text_fill_outset(text);
    (
        stroke_outset.max(fill_outset_x) + text.text_ink_reserve.max(0.0),
        stroke_outset.max(fill_outset_y) + text.text_ink_reserve.max(0.0),
    )
}

pub fn text_paint_bounds(text: &TextPaintGeometry) -> DrawRect {
    let (paint_outset_x, paint_outset_y) = text_paint_outset(text);
    text_bounds_with_outset(text, paint_outset_x, paint_outset_y)
}

fn text_bounds_with_outset(text: &TextPaintGeometry, outset_x: f64, outset_y: f64) -> DrawRect {
    let center = text_content_center(text);
    let (extent_x, extent_y) = rotated_rect_extents(
        text.content_width + outset_x * 2.0,
        text.content_height + outset_y * 2.0,
        text.rotation,
        0.0,
    );
    DrawRect::new(
        center.x - extent_x,
        center.y - extent_y,
        center.x + extent_x,
        center.y + extent_y,
    )
}

pub fn text_bounds(text: &TextData) -> DrawRect {
    text_paint_bounds(&TextPaintGeometry::from_text(text))
}

pub fn serial_paint_bounds(serial: &SerialPaintGeometry) -> DrawRect {
    let diameter = sanitize_non_negative(serial.diameter);
    let (extent_x, extent_y) =
        rotated_rect_extents(diameter, diameter, serial.rotation, serial.stroke_width);
    DrawRect::new(
        serial.center.x - extent_x,
        serial.center.y - extent_y,
        serial.center.x + extent_x,
        serial.center.y + extent_y,
    )
}

pub fn serial_number_bounds(serial: &SerialNumberData) -> DrawRect {
    serial_paint_bounds(&SerialPaintGeometry::from_serial(serial))
}

fn serial_number_stroke_rendering_outset(serial: &SerialNumberData) -> f64 {
    if !matches!(
        serial.serial_number_type,
        SerialNumberType::OutlinedCircle | SerialNumberType::OutlinedSquare
    ) || serial.color.a == 0
        || resolve_serial_number_stroke_width(serial) <= 0.0
    {
        return 0.0;
    }
    snow_draw_engine_core::arrow::stroke_rendering_outset(serial.stroke_rendering_style, f64::MAX)
}

pub fn serial_number_paint_bounds(serial: &SerialNumberData) -> DrawRect {
    let bounds = serial_number_bounds(serial);
    let outset = serial_number_stroke_rendering_outset(serial);
    DrawRect::new(
        bounds.min_x - outset,
        bounds.min_y - outset,
        bounds.max_x + outset,
        bounds.max_y + outset,
    )
}

pub fn serial_number_rect_proxy(serial: &SerialNumberData) -> RectangleData {
    RectangleData {
        text_element_id: None,
        stroke_rendering_seed: 0,
        stroke_rendering_style: Default::default(),
        rectangle_kind: crate::RectangleElementKind::Rectangle,
        highlight_shape: crate::HighlightShape::Rectangle,
        center: serial.center,
        width: serial.diameter,
        height: serial.diameter,
        rotation: serial.rotation,
        fill: serial.fill,
        fill_style: serial.fill_style,
        stroke: serial.color,
        stroke_width: resolve_serial_number_stroke_width(serial),
        stroke_style: serial.stroke_style,
        corner_radii: CornerRadii::splat(if serial.serial_number_type.is_square() {
            resolve_serial_number_square_corner_radius(serial)
        } else {
            serial.diameter.max(0.0) / 2.0
        }),
        opacity: serial.opacity,
    }
}

pub fn serial_number_minimum_selection_scale(serial: &SerialNumberData) -> f64 {
    if serial.font_size.is_finite() && serial.font_size > f64::EPSILON {
        MIN_SERIAL_NUMBER_FONT_SIZE / serial.font_size
    } else {
        1.0
    }
}

pub fn serial_number_with_selection_rect(
    serial: &SerialNumberData,
    rect: RectangleData,
) -> SerialNumberData {
    let mut updated = serial.clone();
    updated.center = rect.center;
    let requested_diameter = rect.width.min(rect.height).max(0.0);
    let mut next_diameter = requested_diameter;
    if serial.diameter.is_finite()
        && serial.diameter > f64::EPSILON
        && requested_diameter.is_finite()
        && requested_diameter > f64::EPSILON
    {
        let scale = (requested_diameter / serial.diameter)
            .max(serial_number_minimum_selection_scale(serial));
        if scale.is_finite() && scale > f64::EPSILON {
            updated.font_size = serial.font_size * scale;
            next_diameter = serial.diameter * scale;
        }
    }
    updated.diameter = next_diameter;
    updated.rotation = rect.rotation;
    updated
}

pub fn resolve_serial_number_stroke_width(serial: &SerialNumberData) -> f64 {
    let scale = sanitize_non_negative(serial.font_size) / SERIAL_NUMBER_STROKE_REFERENCE_FONT_SIZE;
    let multiplier = if serial.serial_number_type.supports_number() {
        1.0
    } else {
        1.5
    };
    sanitize_non_negative(serial.stroke_width * scale * multiplier)
}

pub fn resolve_serial_number_data_diameter(serial: &SerialNumberData, min_diameter: f64) -> f64 {
    if serial.serial_number_type.supports_number() {
        resolve_serial_number_badge_diameter(serial.font_size, min_diameter)
    } else {
        sanitize_non_negative(serial.font_size) * 0.5
    }
}

pub fn resolve_serial_number_square_corner_radius(serial: &SerialNumberData) -> f64 {
    sanitize_non_negative(serial.font_size) * SERIAL_NUMBER_SQUARE_CORNER_RADIUS_PER_FONT_SIZE
}

pub fn resolve_serial_number_style_diameter(_number: i64, font_size: f64) -> f64 {
    resolve_serial_number_badge_diameter(font_size, SerialNumberData::default().diameter)
}

pub fn serial_number_with_label_style(
    serial: &SerialNumberData,
    number: i64,
    font_size: f64,
) -> SerialNumberData {
    let mut updated = serial.clone();
    if updated.serial_number_type.supports_number() {
        updated.number = number.max(0);
    }
    updated.font_size = font_size;
    // Content changes keep the stored geometry, including manually resized
    // and legacy badges. Only an explicit font-size change resets the size.
    if serial.font_size != font_size {
        updated.diameter =
            resolve_serial_number_data_diameter(&updated, SerialNumberData::default().diameter);
    }
    updated
}

pub fn resolve_serial_number_diameter(_number: i64, font_size: f64, min_diameter: f64) -> f64 {
    resolve_serial_number_badge_diameter(font_size, min_diameter)
}

pub fn resolve_serial_number_formatted_diameter(
    _number: i64,
    _numeric_type: crate::SerialNumberNumericType,
    font_size: f64,
    min_diameter: f64,
) -> f64 {
    resolve_serial_number_badge_diameter(font_size, min_diameter)
}

/// Numbered badges follow the single-digit line-height baseline. The host
/// renderer fits measured glyphs into this size without changing geometry.
pub fn resolve_serial_number_badge_diameter(font_size: f64, min_diameter: f64) -> f64 {
    let line_height = text_line_height(SERIAL_NUMBER_CANONICAL_FONT_SIZE);
    let padding = line_height * SERIAL_NUMBER_DIAMETER_PADDING_PER_LINE_HEIGHT;
    let scale = sanitize_non_negative(font_size).max(1.0) / SERIAL_NUMBER_CANONICAL_FONT_SIZE;
    sanitize_positive((line_height + padding * 2.0) * scale, min_diameter.max(0.0))
        .max(min_diameter.max(0.0))
}

pub fn text_hit_test(text: &TextData, point: Point<f64>, hit_tolerance: f64) -> bool {
    let width = sanitize_non_negative(text.width());
    let height = sanitize_non_negative(text.height());
    if width <= 0.0 || height <= 0.0 {
        return false;
    }
    let tolerance = hit_tolerance.max(0.0) + text.text_ink_reserve.max(0.0);
    let local = canvas_to_rect_local(text.center, text.rotation, point);
    local.x >= -width / 2.0 - tolerance
        && local.x <= width / 2.0 + tolerance
        && local.y >= -height / 2.0 - tolerance
        && local.y <= height / 2.0 + tolerance
}

pub fn serial_number_hit_test(
    serial: &SerialNumberData,
    point: Point<f64>,
    hit_tolerance: f64,
) -> bool {
    let radius = sanitize_non_negative(serial.diameter) / 2.0;
    if radius <= 0.0 {
        return false;
    }
    let outset = resolve_serial_number_stroke_width(serial) / 2.0
        + hit_tolerance.max(0.0)
        + serial_number_stroke_rendering_outset(serial);
    let effective_radius = radius + outset;
    if effective_radius <= 0.0 {
        return false;
    }
    let local = canvas_to_rect_local(serial.center, serial.rotation, point);
    if serial.serial_number_type.is_square() {
        let corner_radius =
            (resolve_serial_number_square_corner_radius(serial) + outset).min(effective_radius);
        let inner_extent = effective_radius - corner_radius;
        let corner_x = (local.x.abs() - inner_extent).max(0.0);
        let corner_y = (local.y.abs() - inner_extent).max(0.0);
        return local.x.abs() <= effective_radius
            && local.y.abs() <= effective_radius
            && corner_x * corner_x + corner_y * corner_y <= corner_radius * corner_radius + 1e-9;
    }
    local.x * local.x + local.y * local.y <= effective_radius * effective_radius + 1e-9
}

fn draw_rect_width(rect: DrawRect) -> f64 {
    rect.max_x - rect.min_x
}

fn draw_rect_height(rect: DrawRect) -> f64 {
    rect.max_y - rect.min_y
}

pub fn validate_text(text: &TextData) -> Result<(), ErrorCode> {
    let scalar_fields = [
        text.center.x,
        text.center.y,
        text.width(),
        text.height(),
        text.rotation,
        text.font_size,
        text.stroke_width,
        text.corner_radii.top_left,
        text.corner_radii.top_right,
        text.corner_radii.bottom_right,
        text.corner_radii.bottom_left,
        text.opacity,
        text.text_ink_reserve,
    ];
    if scalar_fields.iter().any(|value| !value.is_finite()) {
        return Err(ErrorCode::InvalidArgument);
    }
    if text.width() < 0.0
        || text.height() < 0.0
        || text.font_size < MIN_TEXT_FONT_SIZE
        || text.stroke_width < 0.0
        || text.corner_radii.top_left < 0.0
        || text.corner_radii.top_right < 0.0
        || text.corner_radii.bottom_right < 0.0
        || text.corner_radii.bottom_left < 0.0
        || text.opacity < 0.0
        || text.opacity > 1.0
        || text.text_ink_reserve < 0.0
    {
        return Err(ErrorCode::InvalidArgument);
    }
    if normalize_font_family(text.font_family.clone()) != text.font_family {
        return Err(ErrorCode::InvalidArgument);
    }
    Ok(())
}

pub fn validate_serial_number(serial: &SerialNumberData) -> Result<(), ErrorCode> {
    let scalar_fields = [
        serial.center.x,
        serial.center.y,
        serial.diameter,
        serial.rotation,
        serial.font_size,
        serial.stroke_width,
        serial.opacity,
    ];
    if scalar_fields.iter().any(|value| !value.is_finite()) {
        return Err(ErrorCode::InvalidArgument);
    }
    if serial.diameter < 0.0
        || serial.number < 0
        || serial.font_size < MIN_SERIAL_NUMBER_FONT_SIZE
        || serial.stroke_width < 0.0
        || serial.opacity < 0.0
        || serial.opacity > 1.0
    {
        return Err(ErrorCode::InvalidArgument);
    }
    if normalize_font_family(serial.font_family.clone()) != serial.font_family {
        return Err(ErrorCode::InvalidArgument);
    }
    Ok(())
}

fn sanitize_non_negative(value: f64) -> f64 {
    if value.is_finite() {
        value.max(0.0)
    } else {
        0.0
    }
}

fn sanitize_positive(value: f64, fallback: f64) -> f64 {
    if value.is_finite() && value > 0.0 {
        value
    } else {
        fallback.max(0.0)
    }
}

pub fn rectangle_hit_test(rect: &RectangleData, point: Point<f64>, hit_tolerance: f64) -> bool {
    if rect.highlight_shape == crate::HighlightShape::ThoughtBubble {
        return !rect.is_highlight()
            && !rect.is_spotlight()
            && crate::speech_bubble_hit_test(
                &crate::SpeechBubbleData::new(*rect),
                point,
                hit_tolerance,
            );
    }
    let hit_tolerance = hit_tolerance.max(0.0) + rectangle_stroke_rendering_outset(rect);
    if rect.highlight_shape == crate::HighlightShape::Diamond
        && !rect.is_highlight()
        && [
            rect.corner_radii.top_left,
            rect.corner_radii.top_right,
            rect.corner_radii.bottom_right,
            rect.corner_radii.bottom_left,
        ]
        .iter()
        .any(|radius| *radius > 0.0)
    {
        let local = canvas_to_rect_local(rect.center, rect.rotation, point);
        let contour = crate::RoundedDiamond::new(rect.width, rect.height, rect.corner_radii);
        if rect.is_spotlight() {
            return contour.exterior_distance(local) <= hit_tolerance.max(0.0);
        }
        return (rect.fill_style.is_visible(rect.fill) && contour.contains(local))
            || (rect.stroke.a != 0
                && rect.stroke_width > 0.0
                && contour.outline_distance(local)
                    <= rect.stroke_width / 2.0 + hit_tolerance.max(0.0));
    }
    if rect.is_spotlight() {
        let local = canvas_to_rect_local(rect.center, rect.rotation, point);
        let half_width = rect.width / 2.0 + hit_tolerance.max(0.0);
        let half_height = rect.height / 2.0 + hit_tolerance.max(0.0);
        if half_width <= 0.0 || half_height <= 0.0 {
            return false;
        }
        return match rect.highlight_shape {
            crate::HighlightShape::Rectangle => {
                let outset = hit_tolerance.max(0.0);
                let radii = CornerRadii {
                    top_left: rect.corner_radii.top_left + outset,
                    top_right: rect.corner_radii.top_right + outset,
                    bottom_right: rect.corner_radii.bottom_right + outset,
                    bottom_left: rect.corner_radii.bottom_left + outset,
                };
                rounded_rect_contains_local_point(
                    half_width * 2.0,
                    half_height * 2.0,
                    normalize_corner_radii(half_width * 2.0, half_height * 2.0, radii),
                    local,
                )
            }
            crate::HighlightShape::Ellipse => {
                (local.x / half_width).powi(2) + (local.y / half_height).powi(2) <= 1.0
            }
            crate::HighlightShape::ThoughtBubble => false,
            crate::HighlightShape::Diamond => {
                local.x.abs() / half_width + local.y.abs() / half_height <= 1.0
            }
        };
    }
    if rect.is_highlight() {
        return highlight_hit_test(rect, point, hit_tolerance);
    }
    let local = canvas_to_rect_local(rect.center, rect.rotation, point);
    let hit_tolerance = hit_tolerance.max(0.0);
    if rect.highlight_shape != crate::HighlightShape::Rectangle {
        let half_width = rect.width / 2.0;
        let half_height = rect.height / 2.0;
        let contains = |outset: f64| {
            let x = half_width + outset;
            let y = half_height + outset;
            if x <= 0.0 || y <= 0.0 {
                return false;
            }
            match rect.highlight_shape {
                crate::HighlightShape::Ellipse => {
                    local.x * local.x / (x * x) + local.y * local.y / (y * y) <= 1.0
                }
                crate::HighlightShape::Diamond => local.x.abs() / x + local.y.abs() / y <= 1.0,
                crate::HighlightShape::ThoughtBubble => unreachable!(),
                crate::HighlightShape::Rectangle => unreachable!(),
            }
        };
        if rect.fill_style.is_visible(rect.fill) && contains(0.0) {
            return true;
        }
        if rect.stroke.a == 0 || rect.stroke_width <= 0.0 {
            return false;
        }
        let band = rect.stroke_width / 2.0 + hit_tolerance;
        return contains(band) && !contains(-band);
    }
    let fill_hit = rect.fill_style.is_visible(rect.fill)
        && rounded_rect_contains_local_point(rect.width, rect.height, rect.corner_radii, local);
    fill_hit || rectangle_stroke_hit_test(rect, local, hit_tolerance)
}

pub fn filter_rect_proxy(filter: &FilterData) -> RectangleData {
    RectangleData {
        text_element_id: None,
        stroke_rendering_seed: 0,
        stroke_rendering_style: Default::default(),
        rectangle_kind: crate::RectangleElementKind::Rectangle,
        highlight_shape: crate::HighlightShape::Rectangle,
        center: filter.center,
        width: filter.width,
        height: filter.height,
        rotation: filter.rotation,
        fill: ColorRgba8::default(),
        fill_style: FillStyle::Solid,
        stroke: ColorRgba8::default(),
        stroke_width: 0.0,
        stroke_style: StrokeStyle::Solid,
        corner_radii: CornerRadii::default(),
        opacity: filter.opacity,
    }
}

pub fn filter_bounds(filter: &FilterData) -> DrawRect {
    rect_bounds(&filter_rect_proxy(filter))
}

pub fn filter_hit_test(filter: &FilterData, point: Point<f64>, hit_tolerance: f64) -> bool {
    let local = canvas_to_rect_local(filter.center, filter.rotation, point);
    let hit_tolerance = hit_tolerance.max(0.0);
    local.x.abs() <= filter.width / 2.0 + hit_tolerance
        && local.y.abs() <= filter.height / 2.0 + hit_tolerance
}

pub fn validate_filter(filter: &FilterData) -> Result<(), ErrorCode> {
    if filter.filter_type == crate::CanvasFilterType::RestoreBackground
        && (filter.opacity != 1.0 || filter.strength != 1.0 || filter.auto_region_id.is_some())
    {
        return Err(ErrorCode::InvalidArgument);
    }
    let scalar_fields = [
        filter.center.x,
        filter.center.y,
        filter.width,
        filter.height,
        filter.rotation,
        filter.opacity,
    ];
    if scalar_fields.iter().any(|value| !value.is_finite())
        || filter.width < 0.0
        || filter.height < 0.0
        || !(0.0..=1.0).contains(&filter.opacity)
    {
        return Err(ErrorCode::InvalidArgument);
    }
    Ok(())
}

pub fn pen_filter_bounds(filter: &PenFilterData) -> DrawRect {
    rect_bounds(&pen_filter_rect_proxy(filter))
}

/// Returns the rectangle used to represent a pen filter in selection and
/// interaction geometry. Unlike the persisted filter rectangle, this proxy is
/// the boundary of the painted outer contour, including the stroke width.
pub fn pen_filter_rect_proxy(filter: &PenFilterData) -> RectangleData {
    RectangleData {
        text_element_id: None,
        stroke_rendering_seed: 0,
        stroke_rendering_style: Default::default(),
        rectangle_kind: crate::RectangleElementKind::Rectangle,
        highlight_shape: crate::HighlightShape::Rectangle,
        center: filter.center(),
        width: filter.width + filter.stroke_width.max(0.0),
        height: filter.height + filter.stroke_width.max(0.0),
        rotation: filter.rotation,
        fill: ColorRgba8::default(),
        fill_style: FillStyle::Solid,
        stroke: ColorRgba8::default(),
        stroke_width: 0.0,
        stroke_style: StrokeStyle::Solid,
        corner_radii: CornerRadii::default(),
        opacity: filter.opacity,
    }
}

pub fn pen_filter_hit_test(filter: &PenFilterData, point: Point<f64>, hit_tolerance: f64) -> bool {
    let center = filter.center();
    let cosine = (-filter.rotation).cos();
    let sine = (-filter.rotation).sin();
    let dx = point.x - center.x;
    let dy = point.y - center.y;
    let local = Point::new(
        center.x + dx * cosine - dy * sine,
        center.y + dx * sine + dy * cosine,
    );
    let threshold = filter.stroke_width / 2.0 + hit_tolerance.max(0.0);
    filter.points.windows(2).any(|segment| {
        let start = Point::new(
            filter.x + segment[0][0] * filter.width,
            filter.y + segment[0][1] * filter.height,
        );
        let end = Point::new(
            filter.x + segment[1][0] * filter.width,
            filter.y + segment[1][1] * filter.height,
        );
        let vx = end.x - start.x;
        let vy = end.y - start.y;
        let length_squared = vx * vx + vy * vy;
        let t = if length_squared > 0.0 {
            (((local.x - start.x) * vx + (local.y - start.y) * vy) / length_squared).clamp(0.0, 1.0)
        } else {
            0.0
        };
        let nearest_x = start.x + vx * t;
        let nearest_y = start.y + vy * t;
        (local.x - nearest_x).hypot(local.y - nearest_y) <= threshold
    })
}

pub fn validate_pen_filter(filter: &PenFilterData) -> Result<(), ErrorCode> {
    if filter.filter_type == crate::CanvasFilterType::RestoreBackground
        && (filter.opacity != 1.0 || filter.strength != 1.0)
    {
        return Err(ErrorCode::InvalidArgument);
    }
    let scalars = [
        filter.x,
        filter.y,
        filter.width,
        filter.height,
        filter.rotation,
        filter.strength,
        filter.stroke_width,
        filter.opacity,
    ];
    if scalars.into_iter().any(|value| !value.is_finite())
        || filter.width < 0.0
        || filter.height < 0.0
        || !(0.0..=1.0).contains(&filter.strength)
        || !(1.0..=72.0).contains(&filter.stroke_width)
        || !(0.0..=1.0).contains(&filter.opacity)
        || filter.points.is_empty()
        || (filter.points.len() < 2
            && filter.filter_type != crate::CanvasFilterType::RestoreBackground)
        || filter.points.iter().any(|point| {
            point
                .iter()
                .any(|value| !value.is_finite() || !(0.0..=1.0).contains(value))
        })
        || (filter.filter_type != crate::CanvasFilterType::RestoreBackground
            && !filter.global_points().windows(2).any(|segment| {
                (segment[1].x - segment[0].x).hypot(segment[1].y - segment[0].y) > 0.0
            }))
    {
        return Err(ErrorCode::InvalidArgument);
    }
    Ok(())
}

pub fn highlight_hit_test(rect: &RectangleData, point: Point<f64>, hit_tolerance: f64) -> bool {
    if !rect.is_highlight() {
        return false;
    }
    let local = canvas_to_rect_local(rect.center, rect.rotation, point);
    let dx = local.x.abs();
    let dy = local.y.abs();
    let half_width = rect.width / 2.0;
    let half_height = rect.height / 2.0;
    match rect.highlight_shape {
        crate::HighlightShape::Rectangle => {
            dx <= half_width + rect.stroke_width / 2.0 + hit_tolerance
                && dy <= half_height + rect.stroke_width / 2.0 + hit_tolerance
        }
        crate::HighlightShape::Ellipse => {
            if half_width <= 0.0 || half_height <= 0.0 {
                return false;
            }
            let expanded_x = half_width + rect.stroke_width / 2.0 + hit_tolerance;
            let expanded_y = half_height + rect.stroke_width / 2.0 + hit_tolerance;
            dx * dx / (expanded_x * expanded_x) + dy * dy / (expanded_y * expanded_y) <= 1.0
        }
        crate::HighlightShape::Diamond | crate::HighlightShape::ThoughtBubble => false,
    }
}

fn rectangle_stroke_hit_test(
    rect: &RectangleData,
    local_point: Point<f64>,
    hit_tolerance: f64,
) -> bool {
    if rect.stroke.a == 0 || rect.stroke_width <= 0.0 {
        return false;
    }

    // Expand the selectable band around the visible stroke without changing
    // the rendered geometry. This keeps hairline outlines selectable.
    let hit_outset = rect.stroke_width / 2.0 + hit_tolerance;
    let outer_width = rect.width + hit_outset * 2.0;
    let outer_height = rect.height + hit_outset * 2.0;
    let outer_radii = normalize_corner_radii(
        outer_width,
        outer_height,
        CornerRadii {
            top_left: rect.corner_radii.top_left + hit_outset,
            top_right: rect.corner_radii.top_right + hit_outset,
            bottom_right: rect.corner_radii.bottom_right + hit_outset,
            bottom_left: rect.corner_radii.bottom_left + hit_outset,
        },
    );
    if !rounded_rect_contains_local_point(outer_width, outer_height, outer_radii, local_point) {
        return false;
    }

    let inner_width = (rect.width - hit_outset * 2.0).max(0.0);
    let inner_height = (rect.height - hit_outset * 2.0).max(0.0);
    if inner_width <= 0.0 || inner_height <= 0.0 {
        return true;
    }

    let inner_radii = normalize_corner_radii(
        inner_width,
        inner_height,
        CornerRadii {
            top_left: (rect.corner_radii.top_left - hit_outset).max(0.0),
            top_right: (rect.corner_radii.top_right - hit_outset).max(0.0),
            bottom_right: (rect.corner_radii.bottom_right - hit_outset).max(0.0),
            bottom_left: (rect.corner_radii.bottom_left - hit_outset).max(0.0),
        },
    );
    !rounded_rect_contains_local_point(inner_width, inner_height, inner_radii, local_point)
}

fn rounded_rect_contains_local_point(
    width: f64,
    height: f64,
    radii: CornerRadii,
    local_point: Point<f64>,
) -> bool {
    if width <= 0.0 || height <= 0.0 {
        return false;
    }

    let half_width = width / 2.0;
    let half_height = height / 2.0;
    if local_point.x.abs() > half_width || local_point.y.abs() > half_height {
        return false;
    }

    let (radius, corner_center) = if local_point.x <= 0.0 && local_point.y <= 0.0 {
        (
            radii.top_left,
            Point {
                x: -half_width + radii.top_left,
                y: -half_height + radii.top_left,
            },
        )
    } else if local_point.x >= 0.0 && local_point.y <= 0.0 {
        (
            radii.top_right,
            Point {
                x: half_width - radii.top_right,
                y: -half_height + radii.top_right,
            },
        )
    } else if local_point.x >= 0.0 && local_point.y >= 0.0 {
        (
            radii.bottom_right,
            Point {
                x: half_width - radii.bottom_right,
                y: half_height - radii.bottom_right,
            },
        )
    } else {
        (
            radii.bottom_left,
            Point {
                x: -half_width + radii.bottom_left,
                y: half_height - radii.bottom_left,
            },
        )
    };

    let in_corner_region_x = if local_point.x < 0.0 {
        local_point.x < -half_width + radius
    } else {
        local_point.x > half_width - radius
    };
    let in_corner_region_y = if local_point.y < 0.0 {
        local_point.y < -half_height + radius
    } else {
        local_point.y > half_height - radius
    };
    if !in_corner_region_x || !in_corner_region_y || radius <= 0.0 {
        return true;
    }

    let dx = local_point.x - corner_center.x;
    let dy = local_point.y - corner_center.y;
    dx * dx + dy * dy <= radius * radius + 1e-9
}

fn canvas_to_rect_local(center: Point<f64>, rotation: f64, point: Point<f64>) -> Point<f64> {
    let theta = -rotation;
    let dx = point.x - center.x;
    let dy = point.y - center.y;
    Point {
        x: dx * theta.cos() - dy * theta.sin(),
        y: dx * theta.sin() + dy * theta.cos(),
    }
}

pub(crate) fn element_visible_bounds(element: &ElementRecord) -> Option<DrawRect> {
    if !element.meta.visible {
        return None;
    }

    match &element.data {
        ElementData::Rectangle(rect) if rect.width > 0.0 && rect.height > 0.0 => {
            Some(rect_paint_bounds(rect))
        }
        ElementData::Magnifier(value) => Some(crate::magnifier_bounds(value)),
        ElementData::Arrow(arrow) if !arrow_is_degenerate(arrow) => {
            Some(crate::arrow_paint_bounds(arrow))
        }
        ElementData::FreeDraw(free_draw) => Some(crate::free_draw_bounds(free_draw)),
        ElementData::Text(text) if text.width() > 0.0 && text.height() > 0.0 => {
            Some(text_bounds(text))
        }
        ElementData::SerialNumber(serial) if serial.diameter > 0.0 => {
            Some(serial_number_paint_bounds(serial))
        }
        _ => None,
    }
}

#[cfg(test)]
mod shape_text_connection_tests {
    use super::*;

    #[test]
    fn shape_text_connection_clears_sharp_miters_and_round_line_caps() {
        let mut shape = crate::MagnifierData::default().magnified_rect();
        shape.center = Point::new(0.0, 0.0);
        shape.width = 100.0;
        shape.height = 100.0;
        shape.corner_radii = CornerRadii::default();
        shape.stroke_width = 72.0;
        let mut text = TextData {
            center: Point::new(350.0, 285.0),
            layout: TextLayoutSize::new(100.0, 30.0),
            ..Default::default()
        };
        let connection = resolve_shape_text_connection(&shape, &text).unwrap();
        let expected = 86.0 * std::f64::consts::SQRT_2 + 36.0 + SHAPE_CONNECTOR_GAP;
        assert!((connection.start.x.hypot(connection.start.y) - expected).abs() < 1e-7);
        shape.highlight_shape = crate::HighlightShape::Diamond;
        text.center = Point::new(0.0, -300.0);
        let connection = resolve_shape_text_connection(&shape, &text).unwrap();
        let expected = 50.0 + 36.0 * std::f64::consts::SQRT_2 + 36.0 + SHAPE_CONNECTOR_GAP;
        assert!((-connection.start.y - expected).abs() < 1e-7);
    }

    #[test]
    fn shape_text_connection_tracks_rotated_stroked_contours_and_ink() {
        for kind in [
            crate::HighlightShape::Rectangle,
            crate::HighlightShape::Ellipse,
            crate::HighlightShape::Diamond,
        ] {
            for rotation in [0.0, 0.7] {
                for radius in [0.0, 12.0] {
                    let mut shape = crate::MagnifierData::default().magnified_rect();
                    shape.center = Point::new(0.0, 0.0);
                    shape.width = 100.0;
                    shape.height = 60.0;
                    shape.rotation = rotation;
                    shape.stroke_width = 6.0;
                    shape.highlight_shape = kind;
                    shape.corner_radii = CornerRadii::splat(radius);
                    let text = TextData {
                        center: Point::new(180.0, 130.0),
                        layout: TextLayoutSize::new(80.0, 24.0),
                        text: "label".into(),
                        ..TextData::default()
                    };
                    let connection = resolve_shape_text_connection(&shape, &text).unwrap();
                    let length = connection.start.x.hypot(connection.start.y);
                    let contour_scale = (length - SHAPE_CONNECTOR_GAP - 3.0) / length;
                    let edge = Point::new(
                        connection.start.x * contour_scale,
                        connection.start.y * contour_scale,
                    );
                    let (sin, cos) = rotation.sin_cos();
                    let exterior = crate::magnifier::contour_distance(
                        kind,
                        50.0,
                        30.0,
                        crate::normalize_shape_corner_radii(kind, 100.0, 60.0, shape.corner_radii),
                        edge.x * cos + edge.y * sin,
                        -edge.x * sin + edge.y * cos,
                    );
                    assert!(
                        (exterior - 3.0).abs() < 1e-7,
                        "{kind:?} {rotation} {radius}"
                    );
                    assert!(connection.text_baseline_start.is_some());
                    let mut filled = text.clone();
                    filled.fill = ColorRgba8 {
                        r: 0,
                        g: 255,
                        b: 0,
                        a: 255,
                    };
                    filled.stroke_width = 20.0;
                    assert_eq!(
                        resolve_shape_text_connection(&shape, &filled),
                        Some(connection)
                    );
                }
            }
        }
    }

    #[test]
    fn shape_text_connection_uses_top_edge_below_owner_and_omits_overlap() {
        let mut shape = crate::MagnifierData::default().magnified_rect();
        shape.center = Point::new(0.0, 0.0);
        shape.width = 100.0;
        shape.height = 60.0;
        shape.stroke_width = 4.0;
        let mut text = TextData {
            center: Point::new(0.0, 120.0),
            layout: TextLayoutSize::new(80.0, 24.0),
            ..TextData::default()
        };
        let connection = resolve_shape_text_connection(&shape, &text).unwrap();
        assert!((connection.start.y - 42.0).abs() < 1e-7);
        assert_eq!(connection.end, Point::new(0.0, 106.0));
        assert!(connection.text_baseline_start.is_none());
        text.center = shape.center;
        assert!(resolve_shape_text_connection(&shape, &text).is_none());
        shape.stroke_width = 0.0;
        assert!(resolve_shape_text_connection(&shape, &text).is_none());
    }
}

#[cfg(test)]
mod tests {

    #[test]
    fn border_fill_has_no_interior_hits_or_text_background_padding() {
        let color = ColorRgba8 {
            r: 255,
            g: 204,
            b: 199,
            a: 255,
        };
        for shape in [
            crate::HighlightShape::Rectangle,
            crate::HighlightShape::Ellipse,
            crate::HighlightShape::Diamond,
        ] {
            for radius in [0.0, 6.0] {
                let mut rect = RectangleData {
                    text_element_id: None,
                    stroke_rendering_style: Default::default(),
                    stroke_rendering_seed: 0,
                    rectangle_kind: crate::RectangleElementKind::Rectangle,
                    highlight_shape: shape,
                    center: Point::default(),
                    width: 100.0,
                    height: 80.0,
                    rotation: 0.0,
                    fill: color,
                    fill_style: FillStyle::Border,
                    stroke: color,
                    stroke_width: 2.0,
                    stroke_style: StrokeStyle::Solid,
                    corner_radii: CornerRadii::splat(radius),
                    opacity: 1.0,
                };
                assert!(!rectangle_hit_test(&rect, Point::default(), 0.0));
                let edge = if shape == crate::HighlightShape::Diamond {
                    Point::new(25.0, -20.0)
                } else {
                    Point::new(0.0, -40.0)
                };
                assert!(rectangle_hit_test(&rect, edge, 0.0));
                rect.fill_style = FillStyle::Solid;
                assert!(rectangle_hit_test(&rect, Point::default(), 0.0));
            }
        }
        let mut text = centered_text_geometry(0.0, 0.0, 100.0, 40.0);
        assert!(text_fill_outset(&text).0 > 0.0);
        text.fill_style = FillStyle::Border;
        assert_eq!(text_fill_outset(&text), (0.0, 0.0));
        let bounds = text_paint_bounds(&text);
        text.fill_style = FillStyle::Solid;
        text.fill.a = 0;
        assert_eq!(text_paint_bounds(&text), bounds);
    }

    use super::*;
    use crate::InkBox;

    /// Paint geometry whose content fills the item rectangle, centered both
    /// ways — the state of a freshly measured auto-resize text.
    fn centered_text_geometry(
        center_x: f64,
        center_y: f64,
        width: f64,
        height: f64,
    ) -> TextPaintGeometry {
        TextPaintGeometry {
            center: Point::new(center_x, center_y),
            width,
            height,
            rotation: 0.0,
            content_width: width,
            content_height: height,
            text_ink_reserve: 0.0,
            horizontal_align: TextHorizontalAlign::Center,
            vertical_align: TextVerticalAlign::Center,
            has_text: true,
            font_size: 40.0,
            fill: ColorRgba8 {
                r: 0xff,
                g: 0xff,
                b: 0xff,
                a: 0xff,
            },
            fill_style: FillStyle::Solid,
            stroke: ColorRgba8::default(),
            stroke_width: 0.0,
        }
    }

    #[test]
    fn text_defaults_use_product_color_and_corner_radius() {
        let text = TextData::default();

        assert_eq!(
            text.color,
            ColorRgba8 {
                r: 0xf4,
                g: 0x21,
                b: 0x2c,
                a: 0xff,
            }
        );
        assert_eq!(
            text.stroke,
            ColorRgba8 {
                r: 0xff,
                g: 0xcc,
                b: 0xc7,
                a: 0xff,
            }
        );
        assert_eq!(text.corner_radii, CornerRadii::splat(6.0));
    }

    #[test]
    fn serial_number_defaults_use_product_color_and_font_size() {
        assert_eq!(SerialNumberData::default().font_size, 24.0);
        assert_eq!(
            SerialNumberData::default().serial_number_type,
            crate::SerialNumberType::OutlinedCircle
        );
        assert_eq!(
            SerialNumberData::default().color,
            ColorRgba8 {
                r: 0xf4,
                g: 0x21,
                b: 0x2c,
                a: 0xff,
            }
        );
    }

    #[test]
    fn serial_number_diameter_scales_from_canonical_line_height() {
        let font_size = 24.0;
        let line_height = text_line_height(SERIAL_NUMBER_CANONICAL_FONT_SIZE);
        let padding = line_height * SERIAL_NUMBER_DIAMETER_PADDING_PER_LINE_HEIGHT;
        let expected =
            (line_height + padding * 2.0) * (font_size / SERIAL_NUMBER_CANONICAL_FONT_SIZE);

        assert!((resolve_serial_number_style_diameter(1, font_size) - expected).abs() < 1e-9);
        assert!((expected - font_size * 1.68).abs() < 1e-9);
    }

    #[test]
    fn serial_number_diameter_is_independent_of_number_and_numeric_type() {
        use crate::SerialNumberNumericType;
        for font_size in [6.0_f64, 24.0, 48.0] {
            for min_diameter in [0.0_f64, 24.0, 100.0] {
                let expected = (font_size * 1.68).max(min_diameter);
                for number in [0, 1, 9, 10, 888, 3999, i64::MAX] {
                    assert!(
                        (resolve_serial_number_diameter(number, font_size, min_diameter)
                            - expected)
                            .abs()
                            < 1e-9
                    );
                    for numeric_type in [
                        SerialNumberNumericType::Arabic,
                        SerialNumberNumericType::Roman,
                        SerialNumberNumericType::Chinese,
                        SerialNumberNumericType::LowercaseLetters,
                        SerialNumberNumericType::UppercaseLetters,
                    ] {
                        assert!(
                            (resolve_serial_number_formatted_diameter(
                                number,
                                numeric_type,
                                font_size,
                                min_diameter,
                            ) - expected)
                                .abs()
                                < 1e-9
                        );
                    }
                }
            }
        }
    }

    #[test]
    fn serial_number_label_changes_preserve_manually_resized_geometry() {
        let serial = SerialNumberData {
            center: Point::new(123.0, 456.0),
            diameter: 97.0,
            rotation: 0.3,
            number: 9,
            ..SerialNumberData::default()
        };
        let mut expected = serial.clone();
        expected.number = 10;
        assert_eq!(
            serial_number_with_label_style(&serial, 10, serial.font_size),
            expected
        );
    }

    #[test]
    fn serial_number_stroke_width_is_one_tenth_of_font_size_at_default_stroke() {
        let serial = SerialNumberData {
            font_size: 24.0,
            stroke_width: 2.0,
            ..SerialNumberData::default()
        };

        assert!((resolve_serial_number_stroke_width(&serial) - 2.4).abs() < 1e-9);
    }

    #[test]
    fn circle_geometry_ignores_label_and_scales_with_font_size() {
        for font_size in [6.0, 24.0, 48.0, 512.0] {
            let circle = SerialNumberData {
                serial_number_type: crate::SerialNumberType::Circle,
                font_size,
                diameter: font_size * 0.5,
                number: 987654321,
                font_family: Some("Unused font".to_owned()),
                stroke_width: 2.0,
                ..SerialNumberData::default()
            };
            let sized = serial_number_with_label_style(&circle, 7, font_size);
            assert_eq!(sized.number, circle.number);
            assert_eq!(sized.font_family, circle.font_family);
            assert_eq!(sized.diameter, font_size * 0.5);
            let stroke = resolve_serial_number_stroke_width(&sized);
            assert!((stroke - font_size * 0.15).abs() < 1e-9);
            let bounds = serial_number_bounds(&sized);
            let outer_radius = sized.diameter / 2.0 + stroke / 2.0;
            assert!(bounds.max_x >= outer_radius);
            assert!(serial_number_hit_test(
                &sized,
                Point::new(outer_radius - 0.01, 0.0),
                0.0
            ));
            assert!(!serial_number_hit_test(
                &sized,
                Point::new(outer_radius + 0.01, 0.0),
                0.0
            ));
            assert!(!serial_number_hit_test(
                &sized,
                Point::new(outer_radius, outer_radius),
                0.0
            ));
            let mut rect = serial_number_rect_proxy(&sized);
            rect.width *= 2.0;
            rect.height *= 2.0;
            let resized = serial_number_with_selection_rect(&sized, rect);
            assert_eq!(resized.diameter, resized.font_size * 0.5);
            assert_eq!(resized.font_size, font_size * 2.0);
            assert!((resolve_serial_number_stroke_width(&resized) - stroke * 2.0).abs() < 1e-9);
        }
    }

    #[test]
    fn serial_number_square_corner_radius_scales_with_font_size() {
        let serial = SerialNumberData {
            font_size: 35.0,
            serial_number_type: crate::SerialNumberType::OutlinedSquare,
            ..SerialNumberData::default()
        };

        assert!((resolve_serial_number_square_corner_radius(&serial) - 7.0).abs() < 1e-9);
        assert_eq!(serial_number_rect_proxy(&serial).width, serial.diameter);
        assert_eq!(serial_number_rect_proxy(&serial).height, serial.diameter);
    }

    #[test]
    fn serial_number_square_hit_test_uses_rounded_outer_contour() {
        let square = SerialNumberData {
            diameter: 40.0,
            font_size: 20.0,
            stroke_width: 0.0,
            serial_number_type: crate::SerialNumberType::OutlinedSquare,
            ..SerialNumberData::default()
        };

        assert!(serial_number_hit_test(&square, Point::new(19.0, 0.0), 0.0));
        assert!(!serial_number_hit_test(
            &square,
            Point::new(19.0, 19.0),
            0.0
        ));
        assert!(serial_number_hit_test(&square, Point::new(17.0, 17.0), 0.0));

        let mut circle = square.clone();
        circle.serial_number_type = crate::SerialNumberType::OutlinedCircle;
        assert!(!serial_number_hit_test(
            &circle,
            Point::new(17.0, 17.0),
            0.0
        ));
    }

    #[test]
    fn square_connector_starts_at_square_edge_plus_existing_gap() {
        let text = TextData {
            center: Point::new(100.0, 100.0),
            layout: TextLayoutSize::new(40.0, 20.0),
            ..TextData::default()
        };
        let circle = SerialNumberData {
            center: Point::new(0.0, 0.0),
            diameter: 40.0,
            font_size: 20.0,
            ..SerialNumberData::default()
        };
        let mut square = circle.clone();
        square.serial_number_type = crate::SerialNumberType::OutlinedSquare;
        let mut solid_square = square.clone();
        solid_square.serial_number_type = crate::SerialNumberType::SolidSquare;

        let circle_connection = resolve_serial_number_text_connection(&circle, &text).unwrap();
        let square_connection = resolve_serial_number_text_connection(&square, &text).unwrap();
        let solid_square_connection =
            resolve_serial_number_text_connection(&solid_square, &text).unwrap();
        assert!(square_connection.start.x > circle_connection.start.x);
        assert!(square_connection.start.y > circle_connection.start.y);
        assert!(solid_square_connection.start.x > square_connection.start.x);
        assert!(solid_square_connection.start.y > square_connection.start.y);
    }

    #[test]
    fn connector_underline_ignores_text_fill() {
        let text = TextData {
            center: Point::new(120.0, 100.0),
            layout: TextLayoutSize::new(40.0, 20.0),
            text: "filled".to_owned(),
            font_size: 20.0,
            fill: ColorRgba8 {
                r: 0xff,
                g: 0xff,
                b: 0xff,
                a: 0xff,
            },
            ..TextData::default()
        };
        let serial = SerialNumberData {
            center: Point::new(0.0, 0.0),
            diameter: 40.0,
            font_size: 20.0,
            stroke_width: 2.0,
            ..SerialNumberData::default()
        };

        // The connector geometry must not depend on the background fill: a
        // filled label resolves exactly like the same label without a fill.
        // Occlusion by the fill is handled by paint order (the connector
        // renders above the text), never by moving this centerline.
        let mut unfilled = text.clone();
        unfilled.fill = ColorRgba8::default();
        assert_eq!(
            resolve_serial_number_text_connection(&serial, &text),
            resolve_serial_number_text_connection(&serial, &unfilled)
        );
        let connection = resolve_serial_number_text_connection(&serial, &text).unwrap();
        let baseline_start = connection.text_baseline_start.unwrap();
        let baseline_end = connection.text_baseline_end.unwrap();
        assert!((baseline_start.x - (120.0 - 20.0)).abs() < 1e-9);
        assert!((baseline_end.x - (120.0 + 20.0)).abs() < 1e-9);
        assert!((baseline_start.y - (100.0 + 10.0)).abs() < 1e-9);
        assert!((baseline_end.y - (100.0 + 10.0)).abs() < 1e-9);
    }

    #[test]
    fn text_paint_outset_follows_line_height_padding_contract() {
        let geometry = centered_text_geometry(130.0, 10.0, 80.0, 40.0);
        let line_height = 40.0_f64.max(1.0) * 1.2;
        let (outset_x, outset_y) = text_paint_outset(&geometry);
        assert!((outset_x - line_height * 0.32).abs() < 1e-9);
        assert!((outset_y - line_height * 0.1).abs() < 1e-9);

        let bounds = text_paint_bounds(&geometry);
        assert!((bounds.min_x - (130.0 - 40.0 - outset_x)).abs() < 1e-9);
        assert!((bounds.max_x - (130.0 + 40.0 + outset_x)).abs() < 1e-9);
        assert!((bounds.max_y - (10.0 + 20.0 + outset_y)).abs() < 1e-9);

        let (fill_x, fill_y) = text_fill_outset(&geometry);
        assert_eq!((fill_x, fill_y), (outset_x, outset_y));
    }

    #[test]
    fn fill_outset_stays_on_pill_edge_when_stroke_dominates() {
        let mut geometry = centered_text_geometry(130.0, 10.0, 80.0, 40.0);
        geometry.stroke = ColorRgba8 {
            r: 0,
            g: 0,
            b: 0,
            a: 0xff,
        };
        geometry.stroke_width = 40.0;
        let line_height = 40.0_f64.max(1.0) * 1.2;
        let (fill_x, fill_y) = text_fill_outset(&geometry);
        assert!((fill_x - line_height * 0.32).abs() < 1e-9);
        assert!((fill_y - line_height * 0.1).abs() < 1e-9);

        let (paint_x, paint_y) = text_paint_outset(&geometry);
        assert_eq!(paint_x, 20.0);
        assert_eq!(paint_y, 20.0);
        assert!(
            fill_y < paint_y,
            "the painted pill edge must stay below the stroke-inclusive bounds"
        );
    }

    #[test]
    fn serial_connector_ignores_dominant_text_stroke_and_fill() {
        let mut text = centered_text_geometry(120.0, 0.0, 80.0, 40.0);
        text.stroke = ColorRgba8 {
            r: 0,
            g: 0,
            b: 0,
            a: 0xff,
        };
        text.stroke_width = 40.0;
        let serial = SerialPaintGeometry {
            center: Point::new(0.0, 0.0),
            diameter: 24.0,
            rotation: 0.0,
            serial_number_type: SerialNumberType::OutlinedCircle,
            stroke_width: 4.0,
            corner_radius: 0.0,
        };
        let connection = resolve_serial_paint_text_connection(&serial, &text)
            .expect("dominant text stroke must not suppress the connector");
        let baseline_start = connection
            .text_baseline_start
            .expect("side attachment should emit a baseline");
        assert!((baseline_start.y - (0.0 + 20.0)).abs() < 1e-9);
    }

    #[test]
    fn serial_paint_geometry_uses_resolved_stroke_not_storage_width() {
        let serial = SerialNumberData {
            font_size: 40.0,
            stroke_width: 2.0,
            ..SerialNumberData::default()
        };
        let paint = SerialPaintGeometry::from_serial(&serial);
        assert!((paint.stroke_width - 4.0).abs() < 1e-9);

        let mut doubled = serial.clone();
        doubled.stroke_width = paint.stroke_width;
        assert!(
            (resolve_serial_number_stroke_width(&doubled) - 8.0).abs() < 1e-9,
            "feeding a display-item stroke back into SerialNumberData would double-scale"
        );
    }

    #[test]
    fn resolve_serial_paint_text_connection_matches_document_wrapper() {
        let text = TextData {
            center: Point::new(120.0, 0.0),
            layout: TextLayoutSize::new(80.0, 40.0),
            text: "note".to_owned(),
            font_size: 40.0,
            fill: ColorRgba8 {
                r: 0xff,
                g: 0xff,
                b: 0xff,
                a: 0xff,
            },
            ..TextData::default()
        };
        let serial = SerialNumberData {
            center: Point::new(0.0, 0.0),
            diameter: 24.0,
            font_size: 40.0,
            stroke_width: 2.0,
            ..SerialNumberData::default()
        };
        assert_eq!(
            resolve_serial_paint_text_connection(
                &SerialPaintGeometry::from_serial(&serial),
                &TextPaintGeometry::from_text(&text),
            ),
            resolve_serial_number_text_connection(&serial, &text)
        );
    }

    #[test]
    fn unmeasured_content_falls_back_to_item_rectangle() {
        let text = TextData {
            center: Point::new(50.0, 60.0),
            layout: TextLayoutSize::new(80.0, 40.0),
            ..TextData::default()
        };
        let geometry = TextPaintGeometry::from_text(&text);
        assert_eq!(geometry.content_width, 80.0);
        assert_eq!(geometry.content_height, 40.0);
    }

    #[test]
    fn content_box_follows_alignment_slack() {
        let mut geometry = centered_text_geometry(100.0, 100.0, 80.0, 40.0);
        geometry.content_width = 40.0;
        geometry.content_height = 20.0;

        geometry.horizontal_align = TextHorizontalAlign::Left;
        geometry.vertical_align = TextVerticalAlign::Top;
        let top_left = text_content_center(&geometry);
        assert!((top_left.x - (100.0 - 20.0)).abs() < 1e-9);
        assert!((top_left.y - (100.0 - 10.0)).abs() < 1e-9);

        geometry.horizontal_align = TextHorizontalAlign::Right;
        geometry.vertical_align = TextVerticalAlign::Bottom;
        let bottom_right = text_content_center(&geometry);
        assert!((bottom_right.x - (100.0 + 20.0)).abs() < 1e-9);
        assert!((bottom_right.y - (100.0 + 10.0)).abs() < 1e-9);

        geometry.horizontal_align = TextHorizontalAlign::Center;
        geometry.vertical_align = TextVerticalAlign::Center;
        let centered = text_content_center(&geometry);
        assert!((centered.x - 100.0).abs() < 1e-9);
        assert!((centered.y - 100.0).abs() < 1e-9);
    }

    #[test]
    fn pill_box_tracks_aligned_content_not_wrap_rectangle() {
        let mut geometry = centered_text_geometry(100.0, 100.0, 80.0, 40.0);
        // A wrapped label: the wrap rectangle is 80×40, the painted ink block
        // only 40×20, left- and top-aligned. No stroke, so the paint bounds are
        // the fill-padded pill around that block.
        geometry.content_width = 40.0;
        geometry.content_height = 20.0;
        geometry.horizontal_align = TextHorizontalAlign::Left;
        geometry.vertical_align = TextVerticalAlign::Top;
        let (_, fill_outset_y) = text_fill_outset(&geometry);

        let bounds = text_paint_bounds(&geometry);
        // Top-left aligned content: the pill hugs the top-left of the item
        // rectangle, so its bottom sits at item top + content height + padding.
        assert!((bounds.max_y - (100.0 - 20.0 + 20.0 + fill_outset_y)).abs() < 1e-9);
        assert!(bounds.max_y < 100.0 + 20.0 + fill_outset_y);
    }

    #[test]
    fn connector_underlines_wrapped_ink_block_not_wrap_rectangle() {
        let mut text = centered_text_geometry(120.0, 0.0, 80.0, 40.0);
        text.content_width = 40.0;
        text.content_height = 20.0;
        text.horizontal_align = TextHorizontalAlign::Left;
        let serial = SerialPaintGeometry {
            center: Point::new(0.0, 0.0),
            diameter: 24.0,
            rotation: 0.0,
            serial_number_type: SerialNumberType::OutlinedCircle,
            stroke_width: 4.0,
            corner_radius: 0.0,
        };

        let connection = resolve_serial_paint_text_connection(&serial, &text)
            .expect("wrapped ink must still emit a connector");
        let baseline_start = connection
            .text_baseline_start
            .expect("side attachment should emit a baseline");
        let baseline_end = connection.text_baseline_end.unwrap();
        // Left-aligned 40-wide ink inside an 80-wide wrap rectangle: the
        // underline spans the ink block on the left, not the wrap rectangle,
        // with no fill padding added.
        assert!((baseline_start.x - (120.0 - 40.0)).abs() < 1e-9);
        assert!((baseline_end.x - (120.0 - 40.0 + 40.0)).abs() < 1e-9);
        assert!((baseline_start.y - (0.0 + 10.0)).abs() < 1e-9);
        assert!((baseline_end.y - baseline_start.y).abs() < 1e-9);
    }

    #[test]
    fn rotated_content_center_rotates_the_alignment_offset() {
        let mut geometry = centered_text_geometry(0.0, 0.0, 80.0, 40.0);
        geometry.content_width = 40.0;
        geometry.rotation = std::f64::consts::FRAC_PI_2;
        // Right align on rotated text: the +20 local-x offset rotates to +20
        // on the world y axis (sin(90°) = 1).
        geometry.horizontal_align = TextHorizontalAlign::Right;
        let center = text_content_center(&geometry);
        assert!((center.x - 0.0).abs() < 1e-9);
        assert!((center.y - 20.0).abs() < 1e-9);
    }

    #[test]
    fn auto_resize_layout_stores_measured_ink() {
        let text = TextData {
            layout: TextLayoutSize::new(90.0, 48.0),
            ..TextData::default()
        };
        let updated = text_with_auto_resize_layout(
            &text,
            TextLayoutSize::with_content(84.0, 48.0, 79.0, 48.0),
        )
        .unwrap();
        assert_eq!(updated.layout.ink(), InkBox::new(79.0, 48.0));

        // Hosts that do not measure ink store `None`; a later true
        // measurement replaces it.
        let unmeasured =
            text_with_auto_resize_layout(&text, TextLayoutSize::new(84.0, 48.0)).unwrap();
        assert_eq!(unmeasured.layout.ink(), None);
    }

    #[test]
    fn pinned_alignment_layout_always_stores_the_measurement() {
        // The serial drag attaches its label with a placeholder and corrects it
        // with one host measurement. A label that does not auto-resize must
        // receive that measurement too — dropping it would leave the toolbar
        // path and the drag path with permanently different label geometry.
        let text = TextData {
            auto_resize: false,
            ..TextData::default()
        };
        let updated = text_with_pinned_alignment_layout(
            &text,
            TextLayoutSize::with_content(31.0, 36.0, 7.0, 36.0),
        )
        .unwrap();
        assert_eq!(updated.width(), 31.0);
        assert_eq!(updated.height(), 36.0);
        assert_eq!(updated.layout.ink(), InkBox::new(7.0, 36.0));

        // The pinned left edge of a left-aligned label holds still while the
        // measured layout replaces the placeholder.
        assert!((updated.center.x - (text.center.x + (31.0 - text.width()) / 2.0)).abs() < 1e-9);
        assert!(
            ((updated.center.x - updated.width() / 2.0) - (text.center.x - text.width() / 2.0))
                .abs()
                < 1e-9,
            "left edge stays at the pointer anchor"
        );
    }

    #[test]
    fn measured_layout_replaces_stale_rectangle_and_ink_together() {
        // Regression shape of the serial-label edit bug: the element carries
        // the ink of its creation-time text, the host re-measures after an
        // edit, and the stored geometry must follow as one unit.
        let text = TextData {
            layout: TextLayoutSize::with_content(31.0, 36.0, 6.0, 36.0),
            ..TextData::default()
        };
        let updated = text_with_measured_layout(
            &text,
            TextLayoutSize::with_content(200.0, 60.0, 188.0, 60.0),
        )
        .unwrap();
        assert_eq!((updated.width(), updated.height()), (200.0, 60.0));
        assert_eq!(updated.layout.ink(), InkBox::new(188.0, 60.0));
        assert_eq!(
            updated.center, text.center,
            "positioning stays with callers"
        );
        assert_eq!(updated.text, text.text);
    }

    #[test]
    fn measured_layout_rejects_invalid_host_size() {
        let text = TextData::default();
        assert_eq!(
            text_with_measured_layout(&text, TextLayoutSize::new(0.0, 10.0)),
            Err(ErrorCode::InvalidArgument)
        );
        assert_eq!(
            text_with_measured_ink(&text, TextLayoutSize::new(f64::NAN, 10.0)),
            Err(ErrorCode::InvalidArgument)
        );
    }

    #[test]
    fn layout_size_keeps_ink_when_replacing_wrap() {
        let layout = TextLayoutSize::with_content(80.0, 40.0, 44.0, 40.0);
        let resized = layout.with_wrap(120.0, 40.0);
        assert_eq!(resized.width(), 120.0);
        assert_eq!(resized.height(), 40.0);
        assert_eq!(resized.ink(), InkBox::new(44.0, 40.0));

        let scaled = layout.scaled_ink(2.0);
        assert_eq!((scaled.width(), scaled.height()), (80.0, 40.0));
        assert_eq!(scaled.ink(), InkBox::new(88.0, 80.0));
        assert_eq!(
            TextLayoutSize::new(80.0, 40.0).scaled_ink(2.0).ink(),
            None,
            "unmeasured ink stays unmeasured so consumers still fall back"
        );
    }

    #[test]
    fn measured_ink_keeps_the_configured_wrap_rectangle() {
        let text = TextData {
            auto_resize: false,
            layout: TextLayoutSize::with_content(160.0, 40.0, 120.0, 40.0),
            ..TextData::default()
        };
        let updated =
            text_with_measured_ink(&text, TextLayoutSize::with_content(90.0, 40.0, 84.0, 40.0))
                .unwrap();
        assert_eq!(
            (updated.width(), updated.height()),
            (160.0, 40.0),
            "fixed-width creation keeps the configured rectangle"
        );
        assert_eq!(updated.layout.ink(), InkBox::new(84.0, 40.0));
    }

    #[test]
    fn wrapped_layout_keeps_width_refits_height_and_ink_and_holds_the_top_edge() {
        let text = TextData {
            auto_resize: false,
            layout: TextLayoutSize::with_content(120.0, 40.0, 100.0, 40.0),
            center: Point::new(50.0, 70.0),
            ..TextData::default()
        };
        let updated =
            text_with_wrapped_layout(&text, TextLayoutSize::with_content(120.0, 60.0, 88.0, 60.0))
                .unwrap();
        assert_eq!(updated.width(), 120.0, "wrap rectangle must stay fixed");
        assert_eq!(updated.height(), 60.0);
        assert_eq!(updated.layout.ink(), InkBox::new(88.0, 60.0));
        // The center follows half the growth so the top edge holds still.
        assert_eq!(updated.center, Point::new(50.0, 80.0));
    }

    #[test]
    fn fixed_width_text_layout_still_refits_ink() {
        let text = TextData {
            auto_resize: false,
            layout: TextLayoutSize::with_content(120.0, 40.0, 100.0, 40.0),
            ..TextData::default()
        };
        let updated = text_with_content_and_layout(
            &text,
            "wrapped note",
            TextLayoutSize::with_content(120.0, 60.0, 88.0, 60.0),
        )
        .unwrap();
        assert_eq!(updated.width(), 120.0, "wrap rectangle must stay fixed");
        assert_eq!(updated.height(), 60.0);
        assert_eq!(updated.layout.ink(), InkBox::new(88.0, 60.0));
    }

    #[test]
    fn pen_filter_rect_proxy_includes_stroke_in_outer_contour_dimensions() {
        let filter = PenFilterData {
            x: 10.0,
            y: 20.0,
            width: 100.0,
            height: 40.0,
            stroke_width: 12.0,
            ..PenFilterData::default()
        };

        let proxy = pen_filter_rect_proxy(&filter);
        assert_eq!(proxy.center, Point::new(60.0, 40.0));
        assert_eq!(proxy.width, 112.0);
        assert_eq!(proxy.height, 52.0);
        assert_eq!(
            pen_filter_bounds(&filter),
            DrawRect::new(4.0, 14.0, 116.0, 66.0)
        );
    }

    #[test]
    fn text_font_size_accepts_minimum() {
        let text = TextData {
            font_size: MIN_TEXT_FONT_SIZE,
            ..TextData::default()
        };

        assert_eq!(validate_text(&text), Ok(()));
    }

    #[test]
    fn text_bounds_include_only_visible_stroke_paint() {
        let visible_stroke = TextData {
            center: Point::new(10.0, 20.0),
            layout: TextLayoutSize::new(100.0, 40.0),
            text: "outlined".to_owned(),
            fill: ColorRgba8::default(),
            stroke: ColorRgba8 {
                r: 0,
                g: 0,
                b: 0,
                a: 0xff,
            },
            stroke_width: 10.0,
            ..TextData::default()
        };

        assert_eq!(
            text_bounds(&visible_stroke),
            DrawRect::new(-45.0, -5.0, 65.0, 45.0)
        );

        let transparent_stroke = TextData {
            stroke: ColorRgba8::default(),
            ..visible_stroke
        };
        assert_eq!(
            text_bounds(&transparent_stroke),
            DrawRect::new(-40.0, 0.0, 60.0, 40.0)
        );
    }

    #[test]
    fn text_bounds_include_background_paint_padding() {
        let text = TextData {
            center: Point::new(0.0, 0.0),
            layout: TextLayoutSize::new(100.0, 40.0),
            text: "filled".to_owned(),
            font_size: 20.0,
            fill: ColorRgba8 {
                r: 0xff,
                g: 0xff,
                b: 0xff,
                a: 0xff,
            },
            stroke: ColorRgba8::default(),
            stroke_width: 0.0,
            ..TextData::default()
        };

        let bounds = text_bounds(&text);
        assert!((bounds.min_x + 57.68).abs() < 1e-9);
        assert!((bounds.max_x - 57.68).abs() < 1e-9);
        assert!((bounds.min_y + 22.4).abs() < 1e-9);
        assert!((bounds.max_y - 22.4).abs() < 1e-9);
    }

    #[test]
    fn text_font_size_rejects_below_minimum() {
        let text = TextData {
            font_size: MIN_TEXT_FONT_SIZE - 0.1,
            ..TextData::default()
        };

        assert_eq!(validate_text(&text), Err(ErrorCode::InvalidArgument));
    }

    #[test]
    fn serial_number_font_size_accepts_minimum() {
        let serial = SerialNumberData {
            font_size: MIN_SERIAL_NUMBER_FONT_SIZE,
            ..SerialNumberData::default()
        };

        assert_eq!(validate_serial_number(&serial), Ok(()));
    }

    #[test]
    fn serial_number_font_size_rejects_below_minimum() {
        let serial = SerialNumberData {
            font_size: MIN_SERIAL_NUMBER_FONT_SIZE - 0.1,
            ..SerialNumberData::default()
        };

        assert_eq!(
            validate_serial_number(&serial),
            Err(ErrorCode::InvalidArgument)
        );
    }

    #[test]
    fn serial_number_minimum_selection_scale_matches_font_size_limit() {
        let serial = SerialNumberData {
            font_size: 16.0,
            ..SerialNumberData::default()
        };

        assert_eq!(serial_number_minimum_selection_scale(&serial), 0.375);
    }

    #[test]
    fn serial_number_selection_rect_scales_font_from_diameter() {
        let updated = serial_number_with_selection_rect(
            &SerialNumberData {
                diameter: 40.0,
                font_size: 16.0,
                ..SerialNumberData::default()
            },
            RectangleData {
                text_element_id: None,
                stroke_rendering_style: Default::default(),
                stroke_rendering_seed: 0,
                rectangle_kind: crate::RectangleElementKind::Rectangle,
                highlight_shape: crate::HighlightShape::Rectangle,
                center: Point::default(),
                width: 80.0,
                height: 100.0,
                rotation: 0.0,
                fill: ColorRgba8::default(),
                fill_style: FillStyle::Solid,
                stroke: ColorRgba8::default(),
                stroke_width: 0.0,
                stroke_style: StrokeStyle::Solid,
                corner_radii: CornerRadii::default(),
                opacity: 1.0,
            },
        );

        assert_eq!(updated.diameter, 80.0);
        assert_eq!(updated.font_size, 32.0);
    }

    #[test]
    fn serial_number_selection_rect_clamps_font_size_at_minimum() {
        let updated = serial_number_with_selection_rect(
            &SerialNumberData {
                diameter: 40.0,
                font_size: 16.0,
                ..SerialNumberData::default()
            },
            RectangleData {
                text_element_id: None,
                stroke_rendering_style: Default::default(),
                stroke_rendering_seed: 0,
                rectangle_kind: crate::RectangleElementKind::Rectangle,
                highlight_shape: crate::HighlightShape::Rectangle,
                center: Point::default(),
                width: 2.0,
                height: 2.0,
                rotation: 0.0,
                fill: ColorRgba8::default(),
                fill_style: FillStyle::Solid,
                stroke: ColorRgba8::default(),
                stroke_width: 0.0,
                stroke_style: StrokeStyle::Solid,
                corner_radii: CornerRadii::default(),
                opacity: 1.0,
            },
        );

        assert_eq!(updated.font_size, MIN_SERIAL_NUMBER_FONT_SIZE);
        assert_eq!(updated.diameter, 15.0);
    }

    #[test]
    fn transparent_rotated_highlight_interior_is_hittable_for_both_shapes() {
        let base = RectangleData {
            text_element_id: None,
            stroke_rendering_style: Default::default(),
            stroke_rendering_seed: 0,
            rectangle_kind: crate::RectangleElementKind::RectangleHighlight,
            highlight_shape: crate::HighlightShape::Rectangle,
            center: Point::new(20.0, 30.0),
            width: 100.0,
            height: 40.0,
            rotation: std::f64::consts::FRAC_PI_2,
            fill: ColorRgba8::default(),
            fill_style: FillStyle::Solid,
            stroke: ColorRgba8::default(),
            stroke_width: 0.0,
            stroke_style: StrokeStyle::Solid,
            corner_radii: CornerRadii::default(),
            opacity: 0.0,
        };
        assert!(highlight_hit_test(&base, Point::new(20.0, 70.0), 0.0));

        let ellipse = RectangleData {
            highlight_shape: crate::HighlightShape::Ellipse,
            ..base
        };
        assert!(highlight_hit_test(&ellipse, Point::new(20.0, 30.0), 0.0));
        assert!(!highlight_hit_test(&ellipse, Point::new(38.0, 75.0), 0.0));
    }

    #[test]
    fn rotated_filter_hit_testing_uses_its_local_rectangle() {
        let filter = FilterData {
            center: Point::new(10.0, 20.0),
            width: 100.0,
            height: 20.0,
            rotation: std::f64::consts::FRAC_PI_4,
            ..FilterData::default()
        };
        assert!(filter_hit_test(&filter, filter.center, 0.0));
        assert!(!filter_hit_test(&filter, Point::new(60.0, 20.0), 0.0));
        assert!(filter_hit_test(&filter, Point::new(60.0, 20.0), 30.0));
    }

    #[test]
    fn spotlight_rounded_corners_hit_test_and_validate_like_shapes() {
        let rect = RectangleData {
            text_element_id: None,
            stroke_rendering_style: Default::default(),
            stroke_rendering_seed: 0,
            rectangle_kind: crate::RectangleElementKind::Rectangle,
            highlight_shape: crate::HighlightShape::Rectangle,
            center: Point::new(50.0, 50.0),
            width: 40.0,
            height: 40.0,
            rotation: 0.0,
            corner_radii: CornerRadii {
                top_left: 16.0,
                top_right: 0.0,
                bottom_right: 0.0,
                bottom_left: 0.0,
            },
            fill: ColorRgba8::default(),
            fill_style: FillStyle::Solid,
            stroke: ColorRgba8::default(),
            stroke_width: 0.0,
            stroke_style: StrokeStyle::Solid,
            opacity: 1.0,
        }
        .into_spotlight();
        assert!(validate_rectangle(&rect).is_ok());
        assert!(!rectangle_hit_test(&rect, Point::new(31.0, 31.0), 0.0));
        assert!(rectangle_hit_test(&rect, Point::new(36.0, 36.0), 0.0));
        assert!(rectangle_hit_test(&rect, Point::new(69.0, 31.0), 0.0));
        assert!(!rectangle_hit_test(&rect, Point::new(29.0, 50.0), 0.0));
        assert!(rectangle_hit_test(&rect, Point::new(29.0, 50.0), 2.0));
        for radius in [-1.0, f64::NAN, f64::INFINITY, 41.0] {
            let invalid = RectangleData {
                corner_radii: CornerRadii::splat(radius),
                ..rect
            };
            assert_eq!(
                validate_rectangle(&invalid),
                Err(ErrorCode::InvalidArgument)
            );
        }
    }

    #[test]
    fn spotlight_shapes_hit_the_transparent_interior_and_exclude_corners() {
        for shape in [
            crate::HighlightShape::Rectangle,
            crate::HighlightShape::Ellipse,
            crate::HighlightShape::Diamond,
        ] {
            let rect = RectangleData {
                text_element_id: None,
                stroke_rendering_style: Default::default(),
                stroke_rendering_seed: 0,
                rectangle_kind: crate::RectangleElementKind::Rectangle,
                highlight_shape: shape,
                center: Point::new(30.0, 40.0),
                width: 80.0,
                height: 40.0,
                rotation: std::f64::consts::FRAC_PI_2,
                fill: ColorRgba8::default(),
                fill_style: FillStyle::Solid,
                stroke: ColorRgba8::default(),
                stroke_width: 0.0,
                stroke_style: StrokeStyle::Solid,
                corner_radii: CornerRadii::default(),
                opacity: 1.0,
            }
            .into_spotlight();
            assert_eq!(rect.highlight_shape, shape);
            assert!(validate_rectangle(&rect).is_ok());
            assert!(rectangle_hit_test(&rect, rect.center, 0.0));
            let corner = Point::new(15.0, 75.0);
            assert_eq!(
                rectangle_hit_test(&rect, corner, 0.0),
                shape == crate::HighlightShape::Rectangle
            );
            let edge = Point::new(30.0, 81.0);
            assert!(!rectangle_hit_test(&rect, edge, 0.0));
            assert!(rectangle_hit_test(&rect, edge, 2.0));
        }
    }
}
