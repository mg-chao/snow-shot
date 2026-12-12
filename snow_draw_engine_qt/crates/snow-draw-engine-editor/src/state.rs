use serde::{Deserialize, Deserializer, Serialize, Serializer};
use snow_draw_engine_core::{CornerRadii, ErrorCode, Point, SnapGuide, arrow::ArrowEndpointEdge};
use snow_draw_engine_document::{
    ArrowData, ArrowSuggestedBinding, ElementId, ElementKind, FilterData, MagnifierData,
    PenFilterData, RectangleData, SerialNumberData, SerialNumberNumericType, TextData,
};
use snow_draw_engine_interaction::{CursorStyle, PointerButton};
use snow_draw_engine_model::DocumentModel;
use std::collections::{HashMap, HashSet};

use super::{
    ActiveTextDraftPresentation, ActiveTool, ArrowStyle, ElementCreationPreview,
    RectangleShapeStyle, SelectionArrowState, SelectionBounds, SelectionRectState, ShapeStyle,
};
use crate::defaults::EditorStyleDefaults;
use crate::style::normalized_line_arrow_type;
use crate::text::TextResizeLayoutOverride;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum ToolSelectionScope {
    None,
    All,
    RectangleOnly,
    SpeechBubbleOnly,
    ArrowOnly,
    DistanceOnly,
    AngleOnly,
    BracketOnly,
    MagnifierOnly,
    LineOnly,
    FreeDrawOnly,
    RectangleHighlightOnly,
    SpotlightOnly,
    PenHighlightOnly,
    FilterOnly,
    PenFilterOnly,
    TextOnly,
    SerialNumberOnly,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum ToolEmptyCanvasAction {
    Configure,
    MarqueeSelect,
    CreateRectangle,
    CreateArrow,
    CreateFreeDraw,
    CreateHighlight,
    CreatePenHighlight,
    CreatePenFilter,
    CreateText,
    CreateSerialNumber,
}

impl ToolEmptyCanvasAction {
    /// Creation actions clear an idle selection and start from the same press.
    pub(crate) fn starts_creation(self) -> bool {
        match self {
            Self::Configure | Self::MarqueeSelect => false,
            Self::CreateRectangle
            | Self::CreateArrow
            | Self::CreateFreeDraw
            | Self::CreateHighlight
            | Self::CreatePenHighlight
            | Self::CreatePenFilter
            | Self::CreateText
            | Self::CreateSerialNumber => true,
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) struct ToolPolicy {
    pub(crate) selection_scope: ToolSelectionScope,
    pub(crate) quick_selection_enabled: bool,
    pub(crate) clear_selection_on_activate: bool,
    pub(crate) empty_canvas_action: ToolEmptyCanvasAction,
    pub(crate) allow_shift_toggle: bool,
    pub(crate) default_cursor: CursorStyle,
}

#[derive(Clone, Debug, Default, PartialEq)]
pub(crate) struct SelectionState {
    pub(crate) ids: Vec<ElementId>,
    pub(crate) primary: Option<ElementId>,
    pub(crate) bounds: Option<SelectionBounds>,
    pub(crate) elements: Vec<SelectionRectState>,
    pub(crate) arrows: Vec<SelectionArrowState>,
}

#[derive(Clone, Debug, Default, PartialEq)]
pub(crate) struct UiState {
    pub(crate) marquee: Option<RectangleData>,
    pub(crate) snap_guides: Vec<SnapGuide>,
    pub(crate) hovered_element: Option<ElementId>,
    pub(crate) hovered_arrow_handle: Option<ArrowHitTarget>,
    pub(crate) endpoint_snap_marker: Option<crate::snapping::EndpointSnap>,
}

#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub(crate) struct CreateRectangleState {
    pub(crate) stroke_rendering_seed: u32,
    pub(crate) pointer_id: u32,
    pub(crate) start_canvas_position: Point<f64>,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub(crate) enum ArrowCreationPhase {
    #[default]
    InitialPress,
    AwaitingEndpoint,
    EndpointPress,
}

#[derive(Clone, Debug, Default, PartialEq)]
pub(crate) struct CreateArrowState {
    pub(crate) arrow_styles: Option<crate::creation_styles::GestureArrowStyles>,
    /// A sequence-number gesture always finishes on release and keeps this tail binding.
    pub(crate) serial_number_source: Option<ElementId>,
    pub(crate) stroke_rendering_seed: u32,
    pub(crate) pointer_id: u32,
    pub(crate) committed_points: Vec<Point<f64>>,
    pub(crate) line_start_snapped: bool,
    /// Raw click position for confirming a snapped terminal point after releasing Ctrl.
    pub(crate) line_last_snap_pointer: Option<Point<f64>>,
    pub(crate) press_view_position: Point<f64>,
    pub(crate) phase: ArrowCreationPhase,
    pub(crate) distance_pixel_scale: Point<f64>,
    /// Raw symbol drag input lets type and style changes rebuild the same preview as release.
    pub(crate) symbol_drag_input: Option<(Point<f64>, snow_draw_engine_interaction::Modifiers)>,
    pub(crate) angle_last_view_position: Option<Point<f64>>,
    pub(crate) angle_wheel_lock: Option<(Point<f64>, f64)>,
    pub(crate) suggested_binding: Option<ArrowSuggestedBinding>,
}

#[derive(Clone, Debug, Default, PartialEq)]
pub(crate) struct EraserState {
    pub(crate) active_pointers: HashMap<u32, Point<f64>>,
    pub(crate) pending_ids: Vec<ElementId>,
}

#[derive(Clone, Debug, Default, PartialEq)]
pub(crate) struct CreateFreeDrawState {
    pub(crate) pointer_id: u32,
    pub(crate) builder: crate::free_draw_workflow::StreamingFreeDrawBuilder,
    pub(crate) continuation: Option<crate::free_draw_workflow::FreeDrawContinuation>,
}

#[derive(Clone, Debug, Default, PartialEq)]
pub(crate) struct CreatePenFilterState {
    pub(crate) pointer_id: u32,
    /// Creation styles are latched for this gesture.
    pub(crate) style: Option<crate::FilterStyle>,
    pub(crate) committed_points: Vec<Point<f64>>,
    pub(crate) pending_simplified_points: Vec<Point<f64>>,
    pub(crate) pending_raw_points: Vec<Point<f64>>,
    pub(crate) preview_committed_points: Vec<Point<f64>>,
    pub(crate) epsilon: f64,
    pub(crate) straight_anchor: Option<Point<f64>>,
    pub(crate) straight_endpoint: Option<Point<f64>>,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum SerialNumberDragMode {
    Text,
    NewArrow,
    ExistingArrow,
}

#[derive(Clone, Debug, PartialEq)]
pub(crate) struct CreateSerialNumberState {
    pub(crate) pointer_id: u32,
    pub(crate) serial_id: ElementId,
    pub(crate) start_view_position: Point<f64>,
    pub(crate) text: Option<(ElementId, TextData)>,
    pub(crate) label_measured: bool,
    pub(crate) mode: SerialNumberDragMode,
}

#[derive(Clone, Debug, Default, PartialEq)]
pub(crate) struct MarqueeSelectionState {
    pub(crate) pointer_id: u32,
    pub(crate) start_canvas_position: Point<f64>,
    pub(crate) additive: bool,
    pub(crate) base_selection: SelectionState,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum RectCorner {
    TopLeft,
    TopRight,
    BottomRight,
    BottomLeft,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum ResizeHandle {
    TopLeft,
    Top,
    TopRight,
    Right,
    BottomRight,
    Bottom,
    BottomLeft,
    Left,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum SelectionHitTarget {
    Move,
    Resize(ResizeHandle),
    Rotate,
    CornerRadius(RectCorner),
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub(crate) struct AxisAlignedBounds {
    pub(crate) left: f64,
    pub(crate) top: f64,
    pub(crate) right: f64,
    pub(crate) bottom: f64,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub(crate) enum SelectionEditMode {
    Move {
        start_canvas_position: Point<f64>,
    },
    Resize {
        handle: ResizeHandle,
        handle_offset_canvas: Point<f64>,
        frame_padding: f64,
        corner_handle_outset: f64,
        scale_from_center: bool,
        text_layout_override: Option<TextResizeLayoutOverride>,
    },
    Rotate {
        start_pointer_angle: f64,
    },
    CornerRadius {
        corner: RectCorner,
    },
}

#[derive(Clone, Debug, PartialEq)]
pub(crate) struct EditSelectionState {
    pub(crate) original_magnifiers: HashMap<ElementId, MagnifierData>,
    pub(crate) last_magnifier_corner_input:
        Option<(Point<f64>, snow_draw_engine_interaction::Modifiers)>,
    pub(crate) magnifier_corner_input_offset: Point<f64>,
    pub(crate) duplicate: bool,
    pub(crate) pointer_id: u32,
    pub(crate) button: PointerButton,
    pub(crate) original_elements: Vec<SelectionRectState>,
    pub(crate) preview_elements: Vec<SelectionRectState>,
    pub(crate) original_arrows: Vec<SelectionArrowState>,
    pub(crate) preview_arrows: Vec<SelectionArrowState>,
    pub(crate) original_bounds: SelectionBounds,
    pub(crate) preview_bounds: SelectionBounds,
    pub(crate) preview_transform: crate::geometry::SelectionTransform,
    pub(crate) mode: SelectionEditMode,
}

pub(crate) struct BeginSelectionEditRequest {
    pub(crate) original_magnifiers: HashMap<ElementId, MagnifierData>,
    pub(crate) pointer_id: u32,
    pub(crate) button: PointerButton,
    pub(crate) original_elements: Vec<SelectionRectState>,
    pub(crate) original_arrows: Vec<SelectionArrowState>,
    pub(crate) original_bounds: SelectionBounds,
    pub(crate) target: SelectionHitTarget,
    pub(crate) canvas_point: Point<f64>,
}

pub(crate) struct BeginSelectionInteractionRequest {
    pub(crate) pointer_id: u32,
    pub(crate) button: PointerButton,
    pub(crate) start_view_position: Point<f64>,
    pub(crate) original_elements: Vec<SelectionRectState>,
    pub(crate) original_arrows: Vec<SelectionArrowState>,
    pub(crate) original_bounds: SelectionBounds,
    pub(crate) target: SelectionHitTarget,
    pub(crate) canvas_point: Point<f64>,
}

#[derive(Clone, Debug, PartialEq)]
pub(crate) struct PendingSelectionMoveState {
    pub(crate) original_magnifiers: HashMap<ElementId, MagnifierData>,
    pub(crate) duplicate: bool,
    pub(crate) pointer_id: u32,
    pub(crate) button: PointerButton,
    pub(crate) original_elements: Vec<SelectionRectState>,
    pub(crate) original_arrows: Vec<SelectionArrowState>,
    pub(crate) original_bounds: SelectionBounds,
    pub(crate) start_canvas_position: Point<f64>,
    pub(crate) start_view_position: Point<f64>,
}

#[derive(Clone, Debug, PartialEq)]
pub(crate) struct PendingArrowMoveState {
    pub(crate) pointer_id: u32,
    pub(crate) arrow_id: ElementId,
    pub(crate) original_arrow: ArrowData,
    pub(crate) label: bool,
    pub(crate) start_canvas_position: Point<f64>,
    pub(crate) start_view_position: Point<f64>,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum ArrowHitTarget {
    Move,
    Label,
    AngleArc,
    BracketGuide,
    Endpoint(ArrowEndpointEdge),
    Point(usize),
    FocusPoint(ArrowEndpointEdge),
    Segment(usize),
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum ArrowEditMode {
    Move,
    Label,
    AngleArc,
    BracketGuide,
    Endpoint(ArrowEndpointEdge),
    Point(usize),
    FocusPoint(ArrowEndpointEdge),
    Segment(usize),
}

#[derive(Clone, Debug, PartialEq)]
pub(crate) struct EditArrowState {
    pub(crate) pointer_id: u32,
    pub(crate) arrow_id: ElementId,
    pub(crate) original_arrow: ArrowData,
    pub(crate) preview_arrow: ArrowData,
    pub(crate) mode: ArrowEditMode,
    pub(crate) start_canvas_position: Point<f64>,
    pub(crate) drag_offset: Point<f64>,
    pub(crate) suggested_binding: Option<ArrowSuggestedBinding>,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum CanvasHit {
    MagnifierLens(ElementId),
    SelectionHandle(SelectionHitTarget),
    ArrowHandle(ArrowHitTarget),
    EligibleElement(ElementId, ElementKind),
    Empty,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub(crate) enum PrimaryPointerIntent {
    BeginSnappedLine { point: Point<f64> },
    BeginSerialNumberArrow { id: ElementId },
    BeginMagnifierLens { id: ElementId },
    ToggleSelection { id: ElementId },
    BeginSelectionInteraction { target: SelectionHitTarget },
    BeginSelectedArrowInteraction { target: ArrowHitTarget },
    BeginArrowElementInteraction { id: ElementId },
    BeginElementSelectionMove { id: ElementId },
    TextEditCandidate { id: ElementId },
    DistanceValueEdit { id: ElementId },
    EmptyCanvas,
}

impl RectCorner {
    pub(crate) fn x_sign(self) -> f64 {
        match self {
            Self::TopLeft | Self::BottomLeft => -1.0,
            Self::TopRight | Self::BottomRight => 1.0,
        }
    }

    pub(crate) fn y_sign(self) -> f64 {
        match self {
            Self::TopLeft | Self::TopRight => -1.0,
            Self::BottomRight | Self::BottomLeft => 1.0,
        }
    }
}

impl ResizeHandle {
    pub(crate) fn from_corner(corner: RectCorner) -> Self {
        match corner {
            RectCorner::TopLeft => Self::TopLeft,
            RectCorner::TopRight => Self::TopRight,
            RectCorner::BottomRight => Self::BottomRight,
            RectCorner::BottomLeft => Self::BottomLeft,
        }
    }

    pub(crate) fn x_sign(self) -> f64 {
        match self {
            Self::TopLeft | Self::BottomLeft | Self::Left => -1.0,
            Self::TopRight | Self::BottomRight | Self::Right => 1.0,
            Self::Top | Self::Bottom => 0.0,
        }
    }

    pub(crate) fn y_sign(self) -> f64 {
        match self {
            Self::TopLeft | Self::TopRight | Self::Top => -1.0,
            Self::BottomRight | Self::BottomLeft | Self::Bottom => 1.0,
            Self::Left | Self::Right => 0.0,
        }
    }

    pub(crate) fn is_corner(self) -> bool {
        matches!(
            self,
            Self::TopLeft | Self::TopRight | Self::BottomRight | Self::BottomLeft
        )
    }

    pub(crate) fn local_point(self, width: f64, height: f64) -> Point<f64> {
        Point {
            x: self.x_sign() * width / 2.0,
            y: self.y_sign() * height / 2.0,
        }
    }

    pub(crate) fn anchor_local_point(
        self,
        width: f64,
        height: f64,
        scale_from_center: bool,
    ) -> Point<f64> {
        Point {
            x: if scale_from_center || self.x_sign().abs() <= f64::EPSILON {
                0.0
            } else {
                -self.x_sign() * width / 2.0
            },
            y: if scale_from_center || self.y_sign().abs() <= f64::EPSILON {
                0.0
            } else {
                -self.y_sign() * height / 2.0
            },
        }
    }
}

impl SelectionState {
    pub(crate) fn is_empty(&self) -> bool {
        self.ids.is_empty()
    }

    pub(crate) fn contains(&self, id: ElementId) -> bool {
        self.ids.contains(&id)
    }

    pub(crate) fn has_cached_members(&self) -> bool {
        !self.elements.is_empty() || !self.arrows.is_empty()
    }
}

// The arrow edit state carries the original and preview arrow payloads; the
// size difference to the other variants is intentional and the state is
// short-lived, so keep it inline instead of boxing.
#[allow(clippy::large_enum_variant)]
#[derive(Clone, Debug, Default, PartialEq)]
pub(crate) enum InteractionState {
    #[default]
    Idle,
    CreatingRectangle(CreateRectangleState),
    CreatingPenHighlight(CreateRectangleState),
    CreatingArrow(CreateArrowState),
    PlacedSymbol(u32),
    CreatingFreeDraw(CreateFreeDrawState),
    CreatingPenFilter(CreatePenFilterState),
    CreatingSerialNumber(CreateSerialNumberState),
    MarqueeSelection(MarqueeSelectionState),
    PendingSelectionMove(PendingSelectionMoveState),
    PendingArrowMove(PendingArrowMoveState),
    EditingSelection(EditSelectionState),
    EditingArrow(EditArrowState),
    EditingMagnifier(EditMagnifierState),
}

impl InteractionState {
    /// A gesture cannot replay an obsolete target snapshot on release.
    pub(crate) fn has_invalid_document_target(&self, document: &DocumentModel) -> bool {
        let invalid_arrow = |id, original: &ArrowData| {
            !document.arrow(id).is_ok_and(|arrow| {
                if original.is_fixed_symbol() {
                    // A wheel edit can resize the symbol while its pointer drag is active.
                    arrow == original
                } else {
                    arrow.linear_kind == original.linear_kind
                }
            })
        };
        let invalid_selection = |elements: &[SelectionRectState],
                                 arrows: &[SelectionArrowState]| {
            elements
                .iter()
                .any(|element| document.element(element.id).is_err())
                || arrows
                    .iter()
                    .any(|member| invalid_arrow(member.id, &member.arrow))
        };
        match self {
            Self::CreatingSerialNumber(state) => {
                document.serial_number(state.serial_id).is_err()
                    || state
                        .text
                        .as_ref()
                        .is_some_and(|(id, _)| document.text(*id).is_err())
            }
            Self::PendingSelectionMove(state) => {
                invalid_selection(&state.original_elements, &state.original_arrows)
            }
            Self::EditingSelection(state) => {
                invalid_selection(&state.original_elements, &state.original_arrows)
            }
            Self::PendingArrowMove(state) => invalid_arrow(state.arrow_id, &state.original_arrow),
            Self::EditingArrow(state) => invalid_arrow(state.arrow_id, &state.original_arrow),
            Self::EditingMagnifier(state) => document.magnifier(state.id).is_err(),
            Self::Idle
            | Self::PlacedSymbol(_)
            | Self::CreatingRectangle(_)
            | Self::CreatingPenHighlight(_)
            | Self::CreatingArrow(_)
            | Self::CreatingFreeDraw(_)
            | Self::CreatingPenFilter(_)
            | Self::MarqueeSelection(_) => false,
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub(crate) struct EditMagnifierState {
    pub pointer_id: u32,
    pub button: PointerButton,
    pub id: ElementId,
    pub original: snow_draw_engine_document::MagnifierData,
    pub preview: snow_draw_engine_document::MagnifierData,
    pub start: Point<f64>,
}

#[derive(Clone, Debug, PartialEq)]
pub(crate) struct EditorState {
    pub auto_filter: crate::auto_filter_workflow::AutoFilterInteraction,
    pub(crate) active_tool: ActiveTool,
    pub(crate) selection: SelectionState,
    pub(crate) creation_preview: Option<ElementCreationPreview>,
    pub(crate) creation_colors: Option<crate::creation_colors::CreationColors>,
    pub(crate) ui: UiState,
    pub(crate) interaction: InteractionState,
    pub(crate) active_text_draft: Option<ActiveTextDraftPresentation>,
    pub(crate) active_distance_value_owner: Option<ElementId>,
    pub(crate) shape_text_drag: Option<crate::shape_text::ShapeTextDrag>,
    pub(crate) shape_text_generation: u32,
    pub(crate) pending_text_edit: Option<ElementId>,
    pub(crate) pending_distance_value_edit: Option<ElementId>,
    pub(crate) pending_speech_bubble_text_edit: Option<ElementId>,
    pub(crate) default_speech_bubble_style: RectangleShapeStyle,
    pub(crate) pending_new_text_draft: bool,
    pub(crate) arrow_text_measurements: HashMap<ElementId, crate::arrow_text::ArrowTextMeasurement>,
    pub(crate) arrow_text_measurement_generation: u64,
    pub(crate) default_rectangle_shape_style: RectangleShapeStyle,
    pub(crate) default_spotlight_shape: snow_draw_engine_document::HighlightShape,
    pub(crate) default_spotlight_corner_radii: CornerRadii,
    pub(crate) bound_styles: std::sync::Arc<crate::BoundCreationStyles>,
    pub(crate) default_arrow_style: ArrowStyle,
    pub(crate) default_distance_style: crate::DistanceStyle,
    pub(crate) default_angle_style: crate::AngleStyle,
    pub(crate) default_bracket_style: crate::BracketStyle,
    pub(crate) default_magnifier_style: crate::MagnifierStyle,
    pub(crate) distance_creation_generation: u32,
    pub(crate) default_line_style: ShapeStyle,
    pub(crate) default_free_draw_style: ShapeStyle,
    pub(crate) default_rectangle_highlight_style: ShapeStyle,
    pub(crate) default_pen_highlight_style: ShapeStyle,
    pub(crate) default_filter: FilterData,
    pub(crate) default_filter_stroke_width: f64,
    pub(crate) default_pen_filter: PenFilterData,
    pub(crate) default_brush_eraser: crate::BrushEraserStyle,
    pub(crate) default_text: TextData,
    pub(crate) default_serial_number: SerialNumberData,
    // Inactive numeric types retain their own creation values. The active type's
    // authoritative value lives in default_serial_number, including explicit edits.
    pub(crate) serial_number_values_by_numeric_type: [i64; 5],
    // Explicit value edits keep incrementing independently of existing canvas numbers.
    pub(crate) serial_number_sequence_overridden: [bool; 5],
    pub(crate) eraser: EraserState,
    pub(crate) stroke_cursor_active: bool,
}

impl Default for EditorState {
    fn default() -> Self {
        Self::with_style_defaults(&EditorStyleDefaults::default())
    }
}

impl EditorState {
    pub(crate) fn serial_number_values(&self) -> [i64; 5] {
        let mut values = self.serial_number_values_by_numeric_type;
        values[self.default_serial_number.numeric_type as usize] =
            self.default_serial_number.number;
        values
    }

    pub(crate) fn set_serial_number_value(
        &mut self,
        numeric_type: SerialNumberNumericType,
        number: i64,
    ) {
        self.serial_number_values_by_numeric_type[numeric_type as usize] = number;
        if self.default_serial_number.numeric_type == numeric_type {
            self.default_serial_number.number = number;
        }
    }

    pub(crate) fn with_style_defaults(default_styles: &EditorStyleDefaults) -> Self {
        let default_filter = FilterData {
            filter_type: default_styles.rectangle_filter.filter_type,
            strength: if default_styles.rectangle_filter.filter_type
                == snow_draw_engine_document::CanvasFilterType::SmartErase
            {
                0.5
            } else {
                default_styles.rectangle_filter.strength
            },
            opacity: default_styles.rectangle_filter.opacity,
            ..FilterData::default()
        };
        let default_pen_filter = PenFilterData {
            filter_type: default_styles.pen_filter.filter_type,
            strength: if default_styles.pen_filter.filter_type
                == snow_draw_engine_document::CanvasFilterType::SmartErase
            {
                0.5
            } else {
                default_styles.rectangle_filter.strength
            },
            opacity: default_styles.pen_filter.opacity,
            stroke_width: default_styles.pen_filter.stroke_width,
            ..PenFilterData::default()
        };
        let default_text = TextData {
            color: default_styles.text.color,
            font_size: default_styles.text.font_size,
            bold: default_styles.text.bold,
            italic: default_styles.text.italic,
            font_family: default_styles.text.font_family.clone(),
            fill: default_styles.text.fill,
            fill_style: default_styles.text.fill_style,
            stroke: default_styles.text.stroke,
            stroke_width: default_styles.text.stroke_width,
            corner_radii: default_styles.text.corner_radii,
            horizontal_align: default_styles.text.horizontal_align,
            vertical_align: default_styles.text.vertical_align,
            opacity: default_styles.text.opacity,
            ..TextData::default()
        };
        let default_serial_number = SerialNumberData {
            number: default_styles.serial_number.number,
            serial_number_type: default_styles.serial_number.serial_number_type,
            numeric_type: default_styles.serial_number.numeric_type,
            color: default_styles.serial_number.color,
            fill: default_styles.serial_number.fill,
            fill_style: default_styles.serial_number.fill_style,
            font_size: default_styles.serial_number.font_size,
            font_family: default_styles.serial_number.font_family.clone(),
            stroke_width: default_styles.serial_number.stroke_width,
            stroke_style: default_styles.serial_number.stroke_style,
            opacity: default_styles.serial_number.opacity,
            ..SerialNumberData::default()
        };

        Self {
            auto_filter: Default::default(),
            active_tool: ActiveTool::default(),
            selection: SelectionState::default(),
            creation_preview: None,
            creation_colors: None,
            ui: UiState::default(),
            interaction: InteractionState::default(),
            active_text_draft: None,
            active_distance_value_owner: None,
            shape_text_drag: None,
            shape_text_generation: 0,
            pending_text_edit: None,
            pending_distance_value_edit: None,
            pending_speech_bubble_text_edit: None,
            default_speech_bubble_style: default_styles.speech_bubble,
            pending_new_text_draft: false,
            arrow_text_measurements: HashMap::new(),
            arrow_text_measurement_generation: 0,
            default_rectangle_shape_style: default_styles.rectangle,
            default_spotlight_shape: default_styles.spotlight_shape,
            default_spotlight_corner_radii: default_styles.spotlight_corner_radii,
            default_distance_style: default_styles.distance,
            default_angle_style: default_styles.angle,
            default_bracket_style: default_styles.bracket,
            default_magnifier_style: default_styles.magnifier,
            distance_creation_generation: 0,
            bound_styles: std::sync::Arc::new(crate::BoundCreationStyles::from_standalone(
                &default_styles.text,
                default_styles.arrow,
            )),
            default_arrow_style: ArrowStyle {
                arrow_ratio: snow_draw_engine_core::arrow::normalize_arrow_ratio(
                    default_styles.arrow.arrow_ratio,
                ),
                ..default_styles.arrow
            },
            default_line_style: ShapeStyle {
                brush_mode: Default::default(),
                arrow_type: normalized_line_arrow_type(default_styles.line.arrow_type),
                arrow_shaft_type: Default::default(),
                arrow_ratio: 1.0,
                ..default_styles.line
            },
            default_free_draw_style: default_styles.free_draw,
            default_rectangle_highlight_style: default_styles.rectangle_highlight,
            default_pen_highlight_style: default_styles.pen_highlight,
            default_filter,
            default_filter_stroke_width: default_styles.rectangle_filter.stroke_width,
            default_pen_filter,
            default_brush_eraser: default_styles.brush_eraser,
            default_text,
            default_serial_number,
            serial_number_values_by_numeric_type: [1; 5],
            serial_number_sequence_overridden: [false; 5],
            eraser: EraserState::default(),
            stroke_cursor_active: false,
        }
    }
}

#[derive(Clone, Debug, PartialEq)]
pub struct DocumentSyncSnapshot {
    pub(crate) selection: SelectionState,
}

impl DocumentSyncSnapshot {
    pub fn validate_session(&self, document: &DocumentModel) -> Result<(), ErrorCode> {
        if self.selection.ids.iter().any(|id| {
            document
                .document()
                .element(*id)
                .map_or(true, |element| element.data.is_background_restore())
        }) {
            return Err(ErrorCode::InvalidArgument);
        }
        Ok(())
    }
}

impl Serialize for DocumentSyncSnapshot {
    fn serialize<S>(&self, serializer: S) -> Result<S::Ok, S::Error>
    where
        S: Serializer,
    {
        #[derive(Serialize)]
        #[serde(rename_all = "camelCase")]
        struct Snapshot<'a> {
            selected_ids: &'a [ElementId],
            primary_id: Option<ElementId>,
        }
        Snapshot {
            selected_ids: &self.selection.ids,
            primary_id: self.selection.primary,
        }
        .serialize(serializer)
    }
}

impl<'de> Deserialize<'de> for DocumentSyncSnapshot {
    fn deserialize<D>(deserializer: D) -> Result<Self, D::Error>
    where
        D: Deserializer<'de>,
    {
        #[derive(Deserialize)]
        #[serde(rename_all = "camelCase", deny_unknown_fields)]
        struct Snapshot {
            selected_ids: Vec<ElementId>,
            primary_id: Option<ElementId>,
        }
        let snapshot = Snapshot::deserialize(deserializer)?;
        let unique_ids: HashSet<_> = snapshot.selected_ids.iter().copied().collect();
        if snapshot.selected_ids.len() > 1_000_000
            || unique_ids.len() != snapshot.selected_ids.len()
            || snapshot
                .primary_id
                .is_some_and(|id| !snapshot.selected_ids.contains(&id))
        {
            return Err(serde::de::Error::custom("invalid selection snapshot"));
        }
        Ok(Self {
            selection: SelectionState {
                ids: snapshot.selected_ids,
                primary: snapshot.primary_id,
                ..SelectionState::default()
            },
        })
    }
}
