use crate::{ActiveTool, ApplyTransactionCommand, Editor, EditorCommand, ElementCreationPreview};
use serde::{Deserialize, Serialize};
use snow_draw_engine_core::{ColorRgba8, ErrorCode, Point, SnapGuide};
use snow_draw_engine_document::{
    ArrowData, SymbolType, Transaction, converted_symbol, new_symbol_bracket, new_symbol_mark,
};
use snow_draw_engine_model::DocumentModel;

pub const BRACKET_STYLE_PROPERTY_STROKE: u32 = 1;
pub const BRACKET_STYLE_PROPERTY_STROKE_WIDTH: u32 = 2;
pub const BRACKET_STYLE_PROPERTY_TYPE: u32 = 4;
pub const BRACKET_STYLE_PROPERTY_WIDTH: u32 = 8;
pub const BRACKET_STYLE_PROPERTY_ALL: u32 = 15;

const fn default_symbol_width() -> f64 {
    24.0
}

#[derive(Clone, Copy, Debug, PartialEq, Serialize, Deserialize)]
pub struct BracketStyle {
    #[serde(default)]
    pub symbol_type: SymbolType,
    #[serde(default = "default_symbol_width")]
    pub symbol_width: f64,
    pub stroke: ColorRgba8,
    pub stroke_width: f64,
}
impl Default for BracketStyle {
    fn default() -> Self {
        Self {
            symbol_type: SymbolType::Bracket,
            symbol_width: default_symbol_width(),
            stroke: ColorRgba8 {
                r: 245,
                g: 34,
                b: 45,
                a: 255,
            },
            stroke_width: 2.0,
        }
    }
}
pub fn validate_bracket_style(style: BracketStyle) -> Result<(), ErrorCode> {
    if !(6.0..=512.0).contains(&style.symbol_width)
        || !style.stroke_width.is_finite()
        || !(1.0..=72.0).contains(&style.stroke_width)
    {
        return Err(ErrorCode::InvalidArgument);
    }
    Ok(())
}
impl BracketStyle {
    pub fn from_arrow(arrow: &ArrowData) -> Option<Self> {
        Some(Self {
            symbol_type: arrow.symbol_type()?,
            symbol_width: arrow.symbol_width().unwrap_or(default_symbol_width()),
            stroke: arrow.stroke,
            stroke_width: arrow.stroke_width,
        })
    }
    pub fn merged(self, value: Self, properties: u32) -> Self {
        Self {
            symbol_width: if properties & BRACKET_STYLE_PROPERTY_WIDTH != 0 {
                value.symbol_width
            } else {
                self.symbol_width
            },
            symbol_type: if properties & BRACKET_STYLE_PROPERTY_TYPE != 0 {
                value.symbol_type
            } else {
                self.symbol_type
            },
            stroke: if properties & BRACKET_STYLE_PROPERTY_STROKE != 0 {
                value.stroke
            } else {
                self.stroke
            },
            stroke_width: if properties & BRACKET_STYLE_PROPERTY_STROKE_WIDTH != 0 {
                value.stroke_width
            } else {
                self.stroke_width
            },
        }
    }
    fn differences(self, other: Self) -> u32 {
        (u32::from((self.symbol_width - other.symbol_width).abs() > 1e-8) << 3)
            | u32::from(self.stroke != other.stroke)
            | (u32::from(self.stroke_width != other.stroke_width) << 1)
            | (u32::from(self.symbol_type != other.symbol_type) << 2)
    }
}
#[derive(Clone, Copy, Debug, PartialEq)]
pub(crate) struct SymbolHoverKey {
    point: Point<f64>,
    zoom: f64,
    modifiers: crate::Modifiers,
    quick_selection: bool,
    document: (u64, snow_draw_engine_document::DocumentRevision),
    scene_revision: u64,
    overlay_revision: u64,
}

#[derive(Clone, Copy, Debug)]
pub(crate) struct SymbolHover {
    pub(crate) key: SymbolHoverKey,
    pub(crate) cursor: crate::CursorStyle,
    pub(crate) empty_canvas: bool,
}

pub struct SymbolCursorPreview {
    pub cursor: crate::CursorStyle,
    pub mark: Option<ArrowData>,
}

impl Editor {
    pub(crate) fn has_symbol_only_selection(&self, document: &DocumentModel) -> bool {
        !self.state.selection.ids.is_empty()
            && self.state.selection.ids.iter().all(|id| {
                document
                    .arrow(*id)
                    .is_ok_and(|arrow| arrow.symbol_type().is_some())
            })
    }
    pub fn bracket_style(&self, document: &DocumentModel) -> BracketStyle {
        if !self.has_symbol_only_selection(document) {
            return self.state.default_bracket_style;
        }
        self.state
            .selection
            .primary
            .and_then(|id| document.arrow(id).ok())
            .and_then(BracketStyle::from_arrow)
            .or_else(|| {
                self.state
                    .selection
                    .ids
                    .iter()
                    .find_map(|id| document.arrow(*id).ok().and_then(BracketStyle::from_arrow))
            })
            .unwrap_or(self.state.default_bracket_style)
    }
    pub fn bracket_style_mixed(&self, document: &DocumentModel) -> u32 {
        if !self.has_symbol_only_selection(document) {
            return 0;
        }
        let mut styles = self
            .state
            .selection
            .ids
            .iter()
            .filter_map(|id| document.arrow(*id).ok().and_then(BracketStyle::from_arrow));
        let Some(first) = styles.next() else {
            return 0;
        };
        styles.fold(0, |mixed, style| mixed | first.differences(style))
    }
    pub fn set_bracket_style_patch(
        &mut self,
        document: &DocumentModel,
        style: BracketStyle,
        properties: u32,
    ) -> Result<Option<EditorCommand>, ErrorCode> {
        if properties & !BRACKET_STYLE_PROPERTY_ALL != 0 {
            return Err(ErrorCode::InvalidArgument);
        }
        let next_default = self.state.default_bracket_style.merged(style, properties);
        validate_bracket_style(next_default)?;
        let mut transaction = Transaction::new("update symbol annotation");
        let selected_ids = if self.has_symbol_only_selection(document) {
            self.state.selection.ids.as_slice()
        } else {
            &[]
        };
        for id in selected_ids.iter().copied() {
            let Ok(arrow) = document.arrow(id) else {
                continue;
            };
            let Some(current) = BracketStyle::from_arrow(arrow) else {
                continue;
            };
            let updated_style = current.merged(style, properties);
            let mut next = converted_symbol(arrow, updated_style.symbol_type)
                .ok_or(ErrorCode::InvalidArgument)?;
            if properties & BRACKET_STYLE_PROPERTY_WIDTH != 0
                && next
                    .symbol_width()
                    .is_some_and(|width| (width - style.symbol_width).abs() > 1e-8)
            {
                next = next
                    .with_symbol_width(style.symbol_width)
                    .ok_or(ErrorCode::InvalidArgument)?;
            }
            next.stroke = updated_style.stroke;
            next.stroke_width = updated_style.stroke_width;
            snow_draw_engine_document::validate_arrow(&next)?;
            if &next != arrow {
                transaction.update_arrow(id, next);
            }
        }
        self.state.default_bracket_style = next_default;
        self.edit_creation_colors(
            ActiveTool::Bracket,
            (properties & BRACKET_STYLE_PROPERTY_STROKE != 0).then_some(style.stroke),
            None,
        );
        if next_default.symbol_type != SymbolType::Bracket
            && self.state.active_tool == ActiveTool::Bracket
            && matches!(
                self.state.interaction,
                crate::InteractionState::CreatingArrow(_)
            )
        {
            self.cancel_interaction();
        }
        if self.state.active_tool == ActiveTool::Bracket
            && let crate::InteractionState::CreatingArrow(state) = &self.state.interaction
            && let Some((pointer, modifiers)) = state.symbol_drag_input
        {
            let (preview, guides) = self.symbol_creation_preview(
                document,
                state.committed_points[0],
                pointer,
                modifiers,
            );
            self.set_creation_preview(preview.map(ElementCreationPreview::Arrow), guides);
        }
        if transaction.is_empty() {
            return Ok(None);
        }
        let snapshot = self.capture_document_sync_snapshot(document);
        Ok(Some(EditorCommand::ApplyTransaction(
            ApplyTransactionCommand::with_history_undo_snapshot(transaction, snapshot),
        )))
    }

    pub(crate) fn placement_mark(
        &self,
        document: &DocumentModel,
        pointer: Point<f64>,
        modifiers: crate::Modifiers,
    ) -> Option<ArrowData> {
        let style = self.state.default_bracket_style;
        let (center, _) = self.snap_creation_point(document, pointer, modifiers);
        new_symbol_mark(
            style.symbol_type,
            center,
            style.symbol_width,
            0.0,
            self.creation_stroke(style.stroke),
            style.stroke_width,
        )
    }

    pub(crate) fn symbol_hover_key(
        &self,
        document: &DocumentModel,
        point: Point<f64>,
        modifiers: crate::Modifiers,
        policy: crate::ToolPolicy,
    ) -> SymbolHoverKey {
        SymbolHoverKey {
            point,
            zoom: self.camera().zoom,
            modifiers,
            quick_selection: policy.quick_selection_enabled,
            document: document.query_cache_key(),
            scene_revision: self.scene_input_revision(),
            overlay_revision: self.overlay_input_revision(),
        }
    }

    pub(crate) fn symbol_cursor_preview(
        &self,
        document: &DocumentModel,
        position: Point<f64>,
        modifiers: crate::Modifiers,
    ) -> Option<SymbolCursorPreview> {
        if self.state.active_tool != ActiveTool::Bracket
            || !matches!(self.state.interaction, crate::InteractionState::Idle)
        {
            return None;
        }
        let point = crate::view_to_canvas(position, &self.camera(), self.surface_size());
        let policy = self.tool_policy();
        let key = self.symbol_hover_key(document, point, modifiers, policy);
        let (cursor, empty_canvas) = match self.symbol_hover {
            Some(hover) if hover.key == key => (hover.cursor, hover.empty_canvas),
            _ => {
                let intent =
                    self.resolve_primary_pointer_intent(document, policy, point, modifiers);
                let (cursor, _) =
                    self.hover_feedback_for_primary_pointer_intent(document, policy, intent);
                (
                    cursor,
                    matches!(intent, crate::PrimaryPointerIntent::EmptyCanvas),
                )
            }
        };
        let mark = if empty_canvas
            && self.state.default_bracket_style.symbol_type != SymbolType::Bracket
            && !self.empty_canvas_press_deselects_first()
        {
            self.placement_mark(document, point, modifiers)
        } else {
            None
        };
        Some(SymbolCursorPreview { cursor, mark })
    }

    fn symbol_creation_preview(
        &self,
        document: &DocumentModel,
        start: Point<f64>,
        end: Point<f64>,
        modifiers: crate::Modifiers,
    ) -> (Option<ArrowData>, Vec<SnapGuide>) {
        let mut style = self.state.default_bracket_style;
        style.stroke = self.creation_stroke(style.stroke);
        let (end, guides) = self.snap_arrow_creation_point(document, end, modifiers);
        let preview = if (end.y - start.y).abs() > 1e-6 && (end.x - start.x).abs() > 1e-6 {
            new_symbol_bracket(
                [
                    Point::new(start.x, start.y.min(end.y)),
                    Point::new(end.x, f64::midpoint(start.y, end.y)),
                    Point::new(start.x, start.y.max(end.y)),
                ],
                style.stroke,
                style.stroke_width,
            )
        } else {
            None
        };
        (preview, guides)
    }

    pub(crate) fn process_symbol_creation_pointer_event(
        &mut self,
        document: &DocumentModel,
        event: crate::PointerEvent,
    ) -> Result<crate::InteractionOutput, ErrorCode> {
        use crate::{
            CursorCommand, CursorStyle, InteractionState, PointerButton, PointerCaptureCommand,
            PointerEventType,
        };
        let InteractionState::CreatingArrow(state) = &self.state.interaction else {
            return Ok(Default::default());
        };
        if state.pointer_id != event.pointer_id {
            return Ok(Default::default());
        }
        if event.event_type == PointerEventType::Cancel
            || event.button == Some(PointerButton::Secondary)
        {
            self.cancel_interaction();
            return Ok(crate::InteractionOutput {
                consumed: true,
                capture: self.release_capture_command(),
                cursor: CursorCommand::Set(CursorStyle::Crosshair),
            });
        }
        if !matches!(
            event.event_type,
            PointerEventType::Move | PointerEventType::Enter | PointerEventType::Up
        ) {
            return Ok(Default::default());
        }
        let start = state.committed_points[0];
        let moved = crate::pointer_drag_distance(state.press_view_position, event.position) >= 3.0;
        let end = crate::view_to_canvas(event.position, &self.camera(), self.surface_size());
        let (preview, guides) = self.symbol_creation_preview(document, start, end, event.modifiers);
        let capture = if event.event_type == PointerEventType::Up {
            self.cancel_interaction();
            if moved && let Some(arrow) = preview {
                self.queue_arrow_creation(document, arrow)?;
            }
            self.release_capture_command()
        } else {
            if let InteractionState::CreatingArrow(state) = &mut self.state.interaction {
                state.symbol_drag_input = Some((end, event.modifiers));
            }
            self.set_creation_preview(preview.map(ElementCreationPreview::Arrow), guides);
            PointerCaptureCommand::NoChange
        };
        Ok(crate::InteractionOutput {
            consumed: true,
            capture,
            cursor: CursorCommand::Set(CursorStyle::Crosshair),
        })
    }
}
