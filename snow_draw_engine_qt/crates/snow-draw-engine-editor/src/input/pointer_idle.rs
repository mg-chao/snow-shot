use super::*;

impl Editor {
    pub(crate) fn can_begin_selected_text_edit(
        &self,
        document: &DocumentModel,
        id: ElementId,
        shift_pressed: bool,
    ) -> bool {
        if shift_pressed || !self.state.selection.contains(id) {
            return false;
        }
        if self
            .state
            .selection
            .ids
            .iter()
            .filter(|selected_id| document.text(**selected_id).is_ok())
            .count()
            != 1
        {
            return false;
        }

        match self.state.active_tool {
            ActiveTool::Select | ActiveTool::Text => true,
            ActiveTool::SerialNumber => document.is_text_bound_to_serial_number(id),
            ActiveTool::Shape => !document.shapes_for_text(id).is_empty(),
            _ => false,
        }
    }

    pub(crate) fn can_begin_selected_text_edit_at(
        &self,
        document: &DocumentModel,
        id: ElementId,
        shift_pressed: bool,
        canvas_point: Point<f64>,
    ) -> bool {
        if !self.can_begin_selected_text_edit(document, id, shift_pressed) {
            return false;
        }
        let Some((text_id, rect)) = self.selected_single_text_rect_snapshot(document) else {
            return false;
        };
        text_id == id
            && point_in_rotated_rect(
                rect.center,
                rect.width,
                rect.height,
                rect.rotation,
                canvas_point,
            )
    }

    pub(crate) fn begin_selection_interaction(
        &mut self,
        document: &DocumentModel,
        request: BeginSelectionInteractionRequest,
    ) -> InteractionOutput {
        let original_magnifiers = request
            .original_elements
            .iter()
            .filter_map(|value| {
                document
                    .magnifier(value.id)
                    .ok()
                    .map(|magnifier| (value.id, *magnifier))
            })
            .collect();
        self.state.interaction = match request.target {
            SelectionHitTarget::Move => {
                InteractionState::PendingSelectionMove(PendingSelectionMoveState {
                    original_magnifiers,
                    duplicate: false,
                    pointer_id: request.pointer_id,
                    button: request.button,
                    original_elements: request.original_elements,
                    original_arrows: request.original_arrows,
                    original_bounds: request.original_bounds,
                    start_canvas_position: request.canvas_point,
                    start_view_position: request.start_view_position,
                })
            }
            _ => InteractionState::EditingSelection(self.begin_selection_edit_state(
                document,
                BeginSelectionEditRequest {
                    original_magnifiers,
                    pointer_id: request.pointer_id,
                    button: request.button,
                    original_elements: request.original_elements,
                    original_arrows: request.original_arrows,
                    original_bounds: request.original_bounds,
                    target: request.target,
                    canvas_point: request.canvas_point,
                },
            )),
        };

        InteractionOutput {
            consumed: true,
            capture: self.capture_command_for_start(request.pointer_id),
            cursor: CursorCommand::Set(active_cursor_for_selection_target(
                request.target,
                request.original_bounds.rotation,
            )),
        }
    }

    fn begin_arrow_interaction(
        &mut self,
        event: PointerEvent,
        arrow_id: ElementId,
        original_arrow: ArrowData,
        target: ArrowHitTarget,
        canvas_point: Point<f64>,
    ) -> InteractionOutput {
        let drag_offset = arrow_target_position(&original_arrow, target)
            .map(|position| Point::new(position.x - canvas_point.x, position.y - canvas_point.y))
            .unwrap_or(Point::new(0.0, 0.0));
        self.state.interaction = match target {
            ArrowHitTarget::Move | ArrowHitTarget::Label => {
                InteractionState::PendingArrowMove(PendingArrowMoveState {
                    pointer_id: event.pointer_id,
                    arrow_id,
                    original_arrow,
                    label: target == ArrowHitTarget::Label,
                    start_canvas_position: canvas_point,
                    start_view_position: event.position,
                })
            }
            ArrowHitTarget::BracketGuide => InteractionState::EditingArrow(EditArrowState {
                pointer_id: event.pointer_id,
                arrow_id,
                preview_arrow: original_arrow.clone(),
                original_arrow,
                mode: ArrowEditMode::BracketGuide,
                start_canvas_position: canvas_point,
                drag_offset: Point::new(0.0, 0.0),
                suggested_binding: None,
            }),
            ArrowHitTarget::AngleArc => InteractionState::EditingArrow(EditArrowState {
                pointer_id: event.pointer_id,
                arrow_id,
                preview_arrow: original_arrow.clone(),
                original_arrow,
                mode: ArrowEditMode::AngleArc,
                start_canvas_position: canvas_point,
                drag_offset: Point::new(0.0, 0.0),
                suggested_binding: None,
            }),
            ArrowHitTarget::Endpoint(edge) => InteractionState::EditingArrow(EditArrowState {
                pointer_id: event.pointer_id,
                arrow_id,
                preview_arrow: original_arrow.clone(),
                original_arrow,
                mode: ArrowEditMode::Endpoint(edge),
                start_canvas_position: canvas_point,
                drag_offset,
                suggested_binding: None,
            }),
            ArrowHitTarget::Point(index) => InteractionState::EditingArrow(EditArrowState {
                pointer_id: event.pointer_id,
                arrow_id,
                preview_arrow: original_arrow.clone(),
                original_arrow,
                mode: ArrowEditMode::Point(index),
                start_canvas_position: canvas_point,
                drag_offset,
                suggested_binding: None,
            }),
            ArrowHitTarget::FocusPoint(edge) => InteractionState::EditingArrow(EditArrowState {
                pointer_id: event.pointer_id,
                arrow_id,
                preview_arrow: original_arrow.clone(),
                original_arrow,
                mode: ArrowEditMode::FocusPoint(edge),
                start_canvas_position: canvas_point,
                drag_offset,
                suggested_binding: None,
            }),
            ArrowHitTarget::Segment(index) => InteractionState::EditingArrow(EditArrowState {
                pointer_id: event.pointer_id,
                arrow_id,
                preview_arrow: original_arrow.clone(),
                original_arrow,
                mode: ArrowEditMode::Segment(index),
                start_canvas_position: canvas_point,
                drag_offset,
                suggested_binding: None,
            }),
        };

        InteractionOutput {
            consumed: true,
            capture: self.capture_command_for_start(event.pointer_id),
            cursor: CursorCommand::Set(active_cursor_for_arrow_target(target)),
        }
    }

    pub(crate) fn begin_current_selection_interaction(
        &mut self,
        document: &DocumentModel,
        event: PointerEvent,
        target: SelectionHitTarget,
        canvas_point: Point<f64>,
    ) -> InteractionOutput {
        let original_elements = self.selected_elements_snapshot(document);
        let original_arrows = self.selected_arrows_snapshot(document);
        let Some(bounds) = self.selection_bounds_snapshot(document) else {
            return InteractionOutput::default();
        };
        if original_elements.is_empty() && original_arrows.is_empty() {
            return InteractionOutput::default();
        }
        self.begin_selection_interaction(
            document,
            BeginSelectionInteractionRequest {
                pointer_id: event.pointer_id,
                button: event.button.unwrap_or(PointerButton::Primary),
                start_view_position: event.position,
                original_elements,
                original_arrows,
                original_bounds: bounds,
                target,
                canvas_point,
            },
        )
    }

    fn begin_element_selection_move(
        &mut self,
        document: &DocumentModel,
        event: PointerEvent,
        id: ElementId,
        canvas_point: Point<f64>,
    ) -> InteractionOutput {
        if !self.state.selection.contains(id) || self.state.selection.ids.len() != 1 {
            self.set_selection_state_with_document(Some(document), vec![id], Some(id));
        }

        let original_elements = self.selected_elements_snapshot(document);
        let original_arrows = self.selected_arrows_snapshot(document);
        let Some(bounds) = selection_bounds_from_selection(&original_elements, &original_arrows)
        else {
            return InteractionOutput::default();
        };
        self.begin_selection_interaction(
            document,
            BeginSelectionInteractionRequest {
                pointer_id: event.pointer_id,
                button: event.button.unwrap_or(PointerButton::Primary),
                start_view_position: event.position,
                original_elements,
                original_arrows,
                original_bounds: bounds,
                target: SelectionHitTarget::Move,
                canvas_point,
            },
        )
    }

    fn begin_selected_arrow_interaction(
        &mut self,
        document: &DocumentModel,
        event: PointerEvent,
        target: ArrowHitTarget,
        canvas_point: Point<f64>,
    ) -> InteractionOutput {
        let Some((arrow_id, arrow)) = self.selected_single_arrow_snapshot(document) else {
            return InteractionOutput::default();
        };
        self.begin_arrow_interaction(event, arrow_id, arrow, target, canvas_point)
    }

    fn begin_arrow_element_interaction(
        &mut self,
        document: &DocumentModel,
        event: PointerEvent,
        id: ElementId,
        canvas_point: Point<f64>,
    ) -> InteractionOutput {
        if !self.state.selection.contains(id) || self.state.selection.ids.len() != 1 {
            self.set_selection_state_with_document(Some(document), vec![id], Some(id));
        }

        let Some(arrow) = self.arrow_snapshot(document, id) else {
            return InteractionOutput::default();
        };
        let target = if !arrow.is_generated_annotation()
            && self.arrow_label_hit(document, id, canvas_point)
        {
            ArrowHitTarget::Label
        } else {
            ArrowHitTarget::Move
        };
        self.begin_arrow_interaction(event, id, arrow, target, canvas_point)
    }

    fn handle_empty_canvas_pointer_down(
        &mut self,
        document: &DocumentModel,
        event: PointerEvent,
        policy: ToolPolicy,
        canvas_point: Point<f64>,
        snapped_line_start: Option<Point<f64>>,
    ) -> Result<InteractionOutput, ErrorCode> {
        if policy.empty_canvas_action.starts_creation() && !self.state.selection.is_empty() {
            self.clear_selection();
            self.clear_transient_visuals();
        }
        if self.empty_canvas_press_deselects_first() {
            return Ok(InteractionOutput {
                consumed: true,
                capture: PointerCaptureCommand::NoChange,
                cursor: CursorCommand::Set(policy.default_cursor),
            });
        }
        match policy.empty_canvas_action {
            ToolEmptyCanvasAction::Configure => Ok(InteractionOutput {
                consumed: true,
                capture: PointerCaptureCommand::NoChange,
                cursor: CursorCommand::Set(CursorStyle::Default),
            }),
            ToolEmptyCanvasAction::MarqueeSelect => {
                let additive = event.modifiers.shift && policy.allow_shift_toggle;
                let base_selection = self.state.selection.clone();
                if !additive {
                    self.clear_selection();
                }
                self.set_hovered_element(None);
                self.state.interaction =
                    InteractionState::MarqueeSelection(MarqueeSelectionState {
                        pointer_id: event.pointer_id,
                        start_canvas_position: canvas_point,
                        additive,
                        base_selection,
                    });
                self.clear_transient_visuals();
                Ok(InteractionOutput {
                    consumed: true,
                    capture: self.capture_command_for_start(event.pointer_id),
                    cursor: CursorCommand::Set(policy.default_cursor),
                })
            }
            ToolEmptyCanvasAction::CreateRectangle => {
                let start_canvas_position =
                    self.snap_creation_start_position(canvas_point, event.modifiers);
                self.state.interaction =
                    InteractionState::CreatingRectangle(CreateRectangleState {
                        stroke_rendering_seed: snow_draw_engine_core::arrow::stroke_rendering_seed(
                            document.peek_next_element_id().index,
                            document.peek_next_element_id().generation,
                        ),
                        pointer_id: event.pointer_id,
                        start_canvas_position,
                    });
                self.clear_transient_visuals();
                Ok(InteractionOutput {
                    consumed: true,
                    capture: self.capture_command_for_start(event.pointer_id),
                    cursor: CursorCommand::Set(policy.default_cursor),
                })
            }
            ToolEmptyCanvasAction::CreateArrow
                if self.state.active_tool == ActiveTool::Bracket
                    && self.state.default_bracket_style.symbol_type
                        != snow_draw_engine_document::SymbolType::Bracket =>
            {
                if let Some(mark) = self.placement_mark(document, canvas_point, event.modifiers) {
                    self.queue_arrow_creation(document, mark)?;
                    self.state.interaction = InteractionState::PlacedSymbol(event.pointer_id);
                    return Ok(InteractionOutput {
                        consumed: true,
                        capture: self.capture_command_for_start(event.pointer_id),
                        cursor: CursorCommand::Set(CursorStyle::Crosshair),
                    });
                }
                Ok(InteractionOutput::default())
            }
            ToolEmptyCanvasAction::CreateArrow => {
                let start_canvas_position = snapped_line_start.unwrap_or_else(|| {
                    self.snap_creation_start_position(canvas_point, event.modifiers)
                });
                self.begin_arrow_creation(
                    document,
                    event.pointer_id,
                    start_canvas_position,
                    event.position,
                );
                if let InteractionState::CreatingArrow(state) = &mut self.state.interaction {
                    state.line_start_snapped = snapped_line_start.is_some();
                    state.line_last_snap_pointer = snapped_line_start.map(|_| canvas_point);
                }
                Ok(InteractionOutput {
                    consumed: true,
                    capture: self.capture_command_for_start(event.pointer_id),
                    cursor: CursorCommand::Set(policy.default_cursor),
                })
            }
            ToolEmptyCanvasAction::CreateHighlight => {
                let start_canvas_position =
                    self.snap_creation_start_position(canvas_point, event.modifiers);
                self.state.interaction =
                    InteractionState::CreatingRectangle(CreateRectangleState {
                        stroke_rendering_seed: snow_draw_engine_core::arrow::stroke_rendering_seed(
                            document.peek_next_element_id().index,
                            document.peek_next_element_id().generation,
                        ),
                        pointer_id: event.pointer_id,
                        start_canvas_position,
                    });
                self.clear_transient_visuals();
                Ok(InteractionOutput {
                    consumed: true,
                    capture: self.capture_command_for_start(event.pointer_id),
                    cursor: CursorCommand::Set(policy.default_cursor),
                })
            }
            ToolEmptyCanvasAction::CreatePenHighlight => {
                let start_canvas_position =
                    self.snap_creation_start_position(canvas_point, event.modifiers);
                self.state.interaction =
                    InteractionState::CreatingPenHighlight(CreateRectangleState {
                        stroke_rendering_seed: 0,
                        pointer_id: event.pointer_id,
                        start_canvas_position,
                    });
                self.clear_transient_visuals();
                Ok(InteractionOutput {
                    consumed: true,
                    capture: self.capture_command_for_start(event.pointer_id),
                    cursor: CursorCommand::Set(policy.default_cursor),
                })
            }
            ToolEmptyCanvasAction::CreateFreeDraw => {
                let start_canvas_position =
                    self.snap_creation_start_position(canvas_point, event.modifiers);
                self.begin_free_draw_creation(event, start_canvas_position);
                Ok(InteractionOutput {
                    consumed: true,
                    capture: self.capture_command_for_start(event.pointer_id),
                    cursor: CursorCommand::Set(policy.default_cursor),
                })
            }
            ToolEmptyCanvasAction::CreatePenFilter => {
                self.begin_pen_filter_creation(event.pointer_id, canvas_point);
                Ok(InteractionOutput {
                    consumed: true,
                    capture: self.capture_command_for_start(event.pointer_id),
                    cursor: CursorCommand::Set(policy.default_cursor),
                })
            }
            ToolEmptyCanvasAction::CreateText => {
                self.set_hovered_element(None);
                self.state.pending_new_text_draft = true;
                Ok(InteractionOutput {
                    consumed: true,
                    capture: PointerCaptureCommand::NoChange,
                    cursor: CursorCommand::Set(CursorStyle::Text),
                })
            }
            ToolEmptyCanvasAction::CreateSerialNumber => {
                let (center, snap_guides) = self.snap_serial_number_creation_center(
                    document,
                    canvas_point,
                    event.modifiers,
                );
                let preview = self.serial_number_creation_preview(center)?;
                let serial_id = self.queue_serial_number_creation(document, preview)?;
                self.state.interaction =
                    InteractionState::CreatingSerialNumber(CreateSerialNumberState {
                        pointer_id: event.pointer_id,
                        serial_id,
                        start_view_position: event.position,
                        text: None,
                        label_measured: false,
                        mode: if event.modifiers.shift {
                            SerialNumberDragMode::NewArrow
                        } else {
                            SerialNumberDragMode::Text
                        },
                    });
                self.set_creation_preview(None, snap_guides);
                Ok(InteractionOutput {
                    consumed: true,
                    capture: self.capture_command_for_start(event.pointer_id),
                    cursor: CursorCommand::Set(CursorStyle::Default),
                })
            }
        }
    }

    fn try_begin_duplicate_drag(
        &mut self,
        document: &DocumentModel,
        event: PointerEvent,
        intent: PrimaryPointerIntent,
        canvas_point: Point<f64>,
    ) -> Option<InteractionOutput> {
        if !event.modifiers.alt || self.state.active_text_draft.is_some() {
            return None;
        }

        // Resolve the drag selection before starting the shared copy workflow.
        // Existing selections keep all members; a new hit becomes the selection.
        // Handles, Shift-toggle and empty-canvas intents keep their normal behavior.
        match intent {
            PrimaryPointerIntent::BeginSelectionInteraction {
                target: SelectionHitTarget::Move,
            }
            | PrimaryPointerIntent::BeginSelectedArrowInteraction {
                target: ArrowHitTarget::Move,
            }
            | PrimaryPointerIntent::BeginSelectedArrowInteraction {
                target: ArrowHitTarget::Label,
            } => {}
            PrimaryPointerIntent::BeginArrowElementInteraction { id }
            | PrimaryPointerIntent::BeginElementSelectionMove { id }
            | PrimaryPointerIntent::TextEditCandidate { id } => {
                if !self.state.selection.contains(id) {
                    self.set_selection_state_with_document(Some(document), vec![id], Some(id));
                }
            }
            _ => return None,
        }

        let output = self.begin_current_selection_interaction(
            document,
            event,
            SelectionHitTarget::Move,
            canvas_point,
        );
        if let InteractionState::PendingSelectionMove(state) = &mut self.state.interaction {
            state.duplicate = true;
        }
        Some(output)
    }

    pub(super) fn handle_idle_pointer_down(
        &mut self,
        document: &DocumentModel,
        event: PointerEvent,
    ) -> Result<InteractionOutput, ErrorCode> {
        if event.button != Some(PointerButton::Primary)
            || !matches!(&self.state.interaction, InteractionState::Idle)
        {
            return Ok(InteractionOutput::default());
        }

        let policy = self.tool_policy();
        let canvas_point = view_to_canvas(event.position, &self.camera(), self.surface_size());
        if let Some(target) =
            self.resolve_free_draw_endpoint(document, canvas_point, event.modifiers)
        {
            self.begin_free_draw_continuation(document, event, target);
            return Ok(InteractionOutput {
                consumed: true,
                capture: self.capture_command_for_start(event.pointer_id),
                cursor: CursorCommand::Set(CursorStyle::Crosshair),
            });
        }
        let intent =
            self.resolve_primary_pointer_intent(document, policy, canvas_point, event.modifiers);
        if let Some(output) = self.try_begin_duplicate_drag(document, event, intent, canvas_point) {
            return Ok(output);
        }
        match intent {
            PrimaryPointerIntent::BeginSerialNumberArrow { id } => {
                self.state.interaction =
                    InteractionState::CreatingSerialNumber(CreateSerialNumberState {
                        pointer_id: event.pointer_id,
                        serial_id: id,
                        start_view_position: event.position,
                        text: None,
                        label_measured: false,
                        mode: SerialNumberDragMode::ExistingArrow,
                    });
                self.clear_transient_visuals();
                Ok(InteractionOutput {
                    consumed: true,
                    capture: self.capture_command_for_start(event.pointer_id),
                    cursor: CursorCommand::Set(CursorStyle::Crosshair),
                })
            }
            PrimaryPointerIntent::BeginMagnifierLens { id } => {
                let original = *document.magnifier(id)?;
                if !self.state.selection.contains(id) {
                    self.set_selection_state_with_document(Some(document), vec![id], Some(id));
                }
                self.state.interaction = InteractionState::EditingMagnifier(EditMagnifierState {
                    pointer_id: event.pointer_id,
                    button: event.button.unwrap_or(PointerButton::Primary),
                    id,
                    original,
                    preview: original,
                    start: canvas_point,
                });
                Ok(InteractionOutput {
                    consumed: true,
                    capture: self.capture_command_for_start(event.pointer_id),
                    cursor: CursorCommand::Set(CursorStyle::Move),
                })
            }
            PrimaryPointerIntent::ToggleSelection { id } => {
                self.toggle_selection(document, id);
                Ok(InteractionOutput {
                    consumed: true,
                    capture: PointerCaptureCommand::NoChange,
                    cursor: CursorCommand::Set(self.hover_cursor_for_canvas_point(
                        document,
                        policy,
                        canvas_point,
                    )),
                })
            }
            PrimaryPointerIntent::BeginSelectionInteraction { target } => {
                Ok(self.begin_current_selection_interaction(document, event, target, canvas_point))
            }
            PrimaryPointerIntent::BeginSelectedArrowInteraction { target } => {
                Ok(self.begin_selected_arrow_interaction(document, event, target, canvas_point))
            }
            PrimaryPointerIntent::BeginArrowElementInteraction { id } => {
                Ok(self.begin_arrow_element_interaction(document, event, id, canvas_point))
            }
            PrimaryPointerIntent::BeginElementSelectionMove { id } => {
                Ok(self.begin_element_selection_move(document, event, id, canvas_point))
            }
            PrimaryPointerIntent::DistanceValueEdit { id } => {
                self.set_selection_state_with_document(Some(document), vec![id], Some(id));
                self.set_hovered_element(None);
                self.state.pending_distance_value_edit = Some(id);
                Ok(InteractionOutput {
                    consumed: true,
                    capture: PointerCaptureCommand::NoChange,
                    cursor: CursorCommand::Set(CursorStyle::Text),
                })
            }
            PrimaryPointerIntent::TextEditCandidate { id } => {
                if !self.state.selection.contains(id) || self.state.selection.ids.len() != 1 {
                    self.set_selection_state_with_document(Some(document), vec![id], Some(id));
                }
                self.set_hovered_element(None);
                // Hosts consume the accepted intent after input dispatch; selection
                // and cursor feedback alone do not open their native text editor.
                self.state.pending_text_edit = Some(id);
                Ok(InteractionOutput {
                    consumed: true,
                    capture: PointerCaptureCommand::NoChange,
                    cursor: CursorCommand::Set(CursorStyle::Text),
                })
            }
            PrimaryPointerIntent::BeginSnappedLine { point } => self
                .handle_empty_canvas_pointer_down(
                    document,
                    event,
                    policy,
                    canvas_point,
                    Some(point),
                ),
            PrimaryPointerIntent::EmptyCanvas => {
                self.handle_empty_canvas_pointer_down(document, event, policy, canvas_point, None)
            }
        }
    }

    pub(super) fn handle_idle_pointer_hover(
        &mut self,
        document: &DocumentModel,
        event: PointerEvent,
    ) -> Result<InteractionOutput, ErrorCode> {
        let policy = self.tool_policy();
        let canvas_point = view_to_canvas(event.position, &self.camera(), self.surface_size());
        if self
            .resolve_free_draw_endpoint(document, canvas_point, event.modifiers)
            .is_some()
        {
            self.set_hovered_element(None);
            self.set_hovered_arrow_handle(None);
            return Ok(InteractionOutput {
                cursor: CursorCommand::Set(CursorStyle::Crosshair),
                ..InteractionOutput::default()
            });
        }
        let intent =
            self.resolve_primary_pointer_intent(document, policy, canvas_point, event.modifiers);
        let cursor = self.update_hover_feedback_for_primary_pointer_intent(
            document,
            policy,
            intent,
            canvas_point,
        );
        if self.state.active_tool == ActiveTool::Bracket {
            self.symbol_hover = Some(crate::bracket::SymbolHover {
                key: self.symbol_hover_key(document, canvas_point, event.modifiers, policy),
                cursor,
                empty_canvas: matches!(intent, PrimaryPointerIntent::EmptyCanvas),
            });
        }
        Ok(InteractionOutput {
            consumed: false,
            capture: PointerCaptureCommand::NoChange,
            cursor: CursorCommand::Set(cursor),
        })
    }
}

#[cfg(test)]
mod empty_canvas_selection_tests {
    use super::*;
    use snow_draw_engine_core::{
        ColorRgba8, CornerRadii, EngineConfig,
        arrow::{ArrowType, StrokeStyle},
    };
    use snow_draw_engine_document::{ElementMeta, FillStyle, HighlightShape, RectangleElementKind};
    use snow_draw_engine_interaction::{PointerButtons, PointerDevice};

    fn document_with_rectangle() -> (DocumentModel, ElementId) {
        let mut document = DocumentModel::new();
        let id = document.allocate_element_id();
        let mut transaction = Transaction::new("insert rectangle");
        transaction.insert_rectangle(
            id,
            ElementMeta::default(),
            RectangleData {
                text_element_id: None,
                stroke_rendering_style: Default::default(),
                stroke_rendering_seed: 0,
                rectangle_kind: RectangleElementKind::Rectangle,
                highlight_shape: HighlightShape::Rectangle,
                center: Point::new(0.0, 0.0),
                width: 40.0,
                height: 40.0,
                rotation: 0.0,
                fill: ColorRgba8 {
                    r: 1,
                    g: 2,
                    b: 3,
                    a: 255,
                },
                fill_style: FillStyle::Solid,
                stroke: ColorRgba8::default(),
                stroke_width: 2.0,
                stroke_style: StrokeStyle::Solid,
                corner_radii: CornerRadii::default(),
                opacity: 1.0,
            },
        );
        document.apply_transaction(transaction).unwrap();
        (document, id)
    }

    fn document_with_arrow() -> (DocumentModel, ElementId) {
        let mut document = DocumentModel::new();
        let arrow = ArrowData::from_global_points(
            &[Point::new(-10.0, 0.0), Point::new(10.0, 0.0)],
            ColorRgba8::default(),
            2.0,
            StrokeStyle::Solid,
            ArrowType::Straight,
            None,
            None,
        )
        .unwrap();
        let id = document.allocate_element_id();
        let mut transaction = Transaction::new("insert arrow");
        transaction.insert_arrow(id, ElementMeta::default(), arrow);
        document.apply_transaction(transaction).unwrap();
        (document, id)
    }

    fn editor_with_tool_and_selection(
        document: &DocumentModel,
        id: ElementId,
        tool: ActiveTool,
    ) -> Editor {
        let mut editor = Editor::new(EngineConfig::default()).unwrap();
        editor.set_surface_size(200, 200).unwrap();
        editor.set_active_tool(tool).unwrap();
        editor.set_selection_state_with_document(Some(document), vec![id], Some(id));
        editor
    }

    fn pointer(event_type: PointerEventType, position: Point<f64>) -> InputEvent {
        InputEvent::Pointer(PointerEvent {
            pressure: None,
            timestamp_ms: 0,
            pointer_id: 1,
            event_type,
            device: PointerDevice::Mouse,
            position,
            button: matches!(event_type, PointerEventType::Down | PointerEventType::Up)
                .then_some(PointerButton::Primary),
            buttons: PointerButtons(PointerButtons::PRIMARY),
            modifiers: Modifiers::default(),
        })
    }

    #[test]
    fn symbol_preview_reuses_hover_until_the_hit_test_changes() {
        use snow_draw_engine_document::{SymbolType, new_symbol_mark};

        let mut document = DocumentModel::new();
        let mut editor = Editor::new(EngineConfig::default()).unwrap();
        editor.set_active_tool(ActiveTool::Bracket).unwrap();
        editor.set_surface_size(200, 200).unwrap();
        let position = Point::new(100.0, 100.0);
        let hover = pointer(PointerEventType::Move, position);
        editor.process_input(&document, hover).unwrap();
        let resolutions = editor.primary_intent_resolutions.get();
        assert_eq!(resolutions, 1);

        let preview = |editor: &Editor, document: &DocumentModel| {
            editor
                .symbol_cursor_preview(document, position, Modifiers::default())
                .unwrap()
        };
        assert!(preview(&editor, &document).mark.is_none());
        editor.state.default_bracket_style.symbol_type = SymbolType::Cross;
        editor.state.default_bracket_style.symbol_width = 48.0;
        assert_eq!(
            preview(&editor, &document).mark.unwrap().symbol_width(),
            Some(48.0)
        );
        assert_eq!(editor.primary_intent_resolutions.get(), resolutions);

        let mut tx = Transaction::new("insert cross under pointer");
        let mark = new_symbol_mark(
            SymbolType::Cross,
            Point::default(),
            48.0,
            0.0,
            editor.state.default_bracket_style.stroke,
            2.0,
        )
        .unwrap();
        tx.insert_arrow(
            document.peek_next_element_id(),
            ElementMeta::default(),
            mark,
        );
        document.apply_transaction(tx).unwrap();
        assert!(preview(&editor, &document).mark.is_none());
        assert_eq!(editor.primary_intent_resolutions.get(), resolutions + 1);
        editor.process_input(&document, hover).unwrap();
        assert!(preview(&editor, &document).mark.is_none());
        assert_eq!(editor.primary_intent_resolutions.get(), resolutions + 2);

        // Another viewport can query the same screen position with a different camera.
        let mut other_view = editor.view.get();
        other_view.camera.center.x = 100.0;
        assert!(editor.with_view(&other_view, |editor| {
            preview(editor, &document).mark.is_some()
        }));
        assert!(preview(&editor, &document).mark.is_none());

        editor.set_quick_selection_disabled_tools(ActiveTool::Bracket.policy_bit());
        assert!(preview(&editor, &document).mark.is_some());
        assert_eq!(editor.primary_intent_resolutions.get(), resolutions + 4);
    }

    // Blank canvas at view (170, 170); the fixtures keep their elements within
    // canvas (-50, -50)..(50, 50).
    fn blank_canvas_view_point() -> Point<f64> {
        Point::new(170.0, 170.0)
    }

    #[test]
    fn blank_press_with_selected_shape_starts_a_new_rectangle() {
        let (document, id) = document_with_rectangle();
        let mut editor = editor_with_tool_and_selection(&document, id, ActiveTool::Shape);

        let update = editor
            .process_input(
                &document,
                pointer(PointerEventType::Down, blank_canvas_view_point()),
            )
            .unwrap();
        assert!(update.interaction.consumed);
        assert!(update.command.is_none());
        assert!(editor.state.selection.ids.is_empty());
        assert!(matches!(
            editor.state.interaction,
            InteractionState::CreatingRectangle(_)
        ));
        editor
            .process_input(
                &document,
                pointer(PointerEventType::Move, Point::new(190.0, 190.0)),
            )
            .unwrap();
        let update = editor
            .process_input(
                &document,
                pointer(PointerEventType::Up, Point::new(190.0, 190.0)),
            )
            .unwrap();
        let Some(EditorCommand::ApplyTransaction(command)) = update.command else {
            panic!("the drag after deselecting should create a rectangle");
        };
        assert_eq!(command.transaction.label(), "create rectangle");
    }

    #[test]
    fn blank_press_with_selected_arrow_starts_a_new_arrow() {
        let (document, id) = document_with_arrow();
        let mut editor = editor_with_tool_and_selection(&document, id, ActiveTool::Arrow);

        let update = editor
            .process_input(
                &document,
                pointer(PointerEventType::Down, blank_canvas_view_point()),
            )
            .unwrap();
        assert!(update.interaction.consumed);
        assert!(update.command.is_none());
        assert!(editor.state.selection.ids.is_empty());
        assert!(matches!(
            editor.state.interaction,
            InteractionState::CreatingArrow(_)
        ));
    }

    #[test]
    fn select_tool_blank_press_still_starts_marquee_deselection() {
        let (document, id) = document_with_rectangle();
        let mut editor = editor_with_tool_and_selection(&document, id, ActiveTool::Select);

        editor
            .process_input(
                &document,
                pointer(PointerEventType::Down, blank_canvas_view_point()),
            )
            .unwrap();
        assert!(editor.state.selection.ids.is_empty());
        assert!(matches!(
            editor.state.interaction,
            InteractionState::MarqueeSelection(_)
        ));
    }

    #[test]
    fn marquee_ignores_secondary_release_and_cannot_be_promoted_by_shortcuts() {
        let (document, id) = document_with_rectangle();
        let mut editor = editor_with_tool_and_selection(&document, id, ActiveTool::Select);
        let start = blank_canvas_view_point();
        editor
            .process_input(&document, pointer(PointerEventType::Down, start))
            .unwrap();
        assert!(!editor.confirm_pending_drag(&document, 1));
        let InputEvent::Pointer(mut release) = pointer(PointerEventType::Up, start) else {
            unreachable!()
        };
        release.button = Some(PointerButton::Secondary);
        let ignored = editor
            .process_input(&document, InputEvent::Pointer(release))
            .unwrap();
        assert!(!ignored.interaction.consumed);
        assert_eq!(ignored.interaction.capture, PointerCaptureCommand::NoChange);
        let end = editor
            .process_input(&document, pointer(PointerEventType::Up, start))
            .unwrap();
        assert_eq!(end.interaction.capture, PointerCaptureCommand::Release);
        assert!(matches!(editor.state.interaction, InteractionState::Idle));
    }

    #[test]
    fn only_creation_actions_start_creation() {
        assert!(!ToolEmptyCanvasAction::Configure.starts_creation());
        assert!(!ToolEmptyCanvasAction::MarqueeSelect.starts_creation());
        for action in [
            ToolEmptyCanvasAction::CreateRectangle,
            ToolEmptyCanvasAction::CreateArrow,
            ToolEmptyCanvasAction::CreateFreeDraw,
            ToolEmptyCanvasAction::CreateHighlight,
            ToolEmptyCanvasAction::CreatePenHighlight,
            ToolEmptyCanvasAction::CreatePenFilter,
            ToolEmptyCanvasAction::CreateText,
            ToolEmptyCanvasAction::CreateSerialNumber,
        ] {
            assert!(action.starts_creation());
        }
    }

    #[test]
    fn active_arrow_label_edit_owns_the_blank_press() {
        let (document, id) = document_with_arrow();
        let mut editor = editor_with_tool_and_selection(&document, id, ActiveTool::Arrow);
        assert!(!editor.empty_canvas_press_deselects_first());
        editor
            .set_active_text_draft_presentation(
                &document,
                ActiveTextDraftPresentation {
                    target: ActiveTextDraftTarget::NewArrow(id),
                    revision: 1,
                    text: TextData::default(),
                },
            )
            .unwrap();
        assert!(editor.empty_canvas_press_deselects_first());
        let update = editor
            .process_input(
                &document,
                pointer(PointerEventType::Down, blank_canvas_view_point()),
            )
            .unwrap();
        assert!(update.interaction.consumed);
        assert!(editor.selected_ids().is_empty());
        assert!(matches!(editor.state.interaction, InteractionState::Idle));
        assert!(update.command.is_none());
    }

    #[test]
    fn text_tool_blank_press_with_selection_requests_one_new_draft() {
        let (document, id) = document_with_rectangle();
        let mut editor = editor_with_tool_and_selection(&document, id, ActiveTool::Text);

        editor
            .process_input(
                &document,
                pointer(PointerEventType::Down, blank_canvas_view_point()),
            )
            .unwrap();
        assert!(editor.state.selection.ids.is_empty());
        assert!(matches!(editor.state.interaction, InteractionState::Idle));
        assert!(editor.take_new_text_draft_request());
        assert!(!editor.take_new_text_draft_request());
    }

    #[test]
    fn text_tool_blank_press_requests_a_new_draft_when_unselected() {
        let document = DocumentModel::new();
        let mut editor = Editor::new(EngineConfig::default()).unwrap();
        editor.set_surface_size(200, 200).unwrap();
        editor.set_active_tool(ActiveTool::Text).unwrap();

        editor
            .process_input(
                &document,
                pointer(PointerEventType::Down, blank_canvas_view_point()),
            )
            .unwrap();
        assert!(matches!(editor.state.interaction, InteractionState::Idle));
        assert!(editor.take_new_text_draft_request());
        assert!(!editor.take_new_text_draft_request());
    }
}
