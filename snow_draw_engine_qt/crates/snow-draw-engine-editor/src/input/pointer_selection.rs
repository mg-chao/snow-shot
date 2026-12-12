use super::*;
use snow_draw_engine_interaction::PointerButtons;

// Derived from the interaction so the owner cannot get out of sync on activation or cancel.
struct SelectionPress {
    pointer_id: u32,
    button: PointerButton,
    pending_origin: Option<Point<f64>>,
}

impl SelectionPress {
    fn released_by(&self, event: &PointerEvent) -> bool {
        match event.button {
            Some(button) => button == self.button,
            // Hosts may omit the primary button on release. Qt also reports unmapped
            // buttons this way, in which case the primary button can still be held.
            None => {
                self.button == PointerButton::Primary
                    && !event.buttons.contains(PointerButtons::PRIMARY)
            }
        }
    }
}

impl Editor {
    fn selection_press(&self) -> Option<SelectionPress> {
        // Only selection moves support secondary-button quick selection. Arrow handles,
        // arrow labels and the marquee all originate in the primary press handler.
        let (pointer_id, button, pending_origin) = match &self.state.interaction {
            InteractionState::PendingSelectionMove(state) => (
                state.pointer_id,
                state.button,
                Some(state.start_view_position),
            ),
            InteractionState::EditingSelection(state) => (state.pointer_id, state.button, None),
            InteractionState::PendingArrowMove(state) => (
                state.pointer_id,
                PointerButton::Primary,
                Some(state.start_view_position),
            ),
            InteractionState::EditingArrow(state) => {
                (state.pointer_id, PointerButton::Primary, None)
            }
            InteractionState::MarqueeSelection(state) => {
                (state.pointer_id, PointerButton::Primary, None)
            }
            _ => return None,
        };
        Some(SelectionPress {
            pointer_id,
            button,
            pending_origin,
        })
    }

    pub(super) fn selection_pointer_button(&self) -> Option<PointerButton> {
        self.selection_press().map(|press| press.button)
    }

    // Promote only the current press. A coalesced move can arrive as the release itself.
    pub(crate) fn confirm_pending_drag(
        &mut self,
        document: &DocumentModel,
        pointer_id: u32,
    ) -> bool {
        if let Some(drag) = &mut self.state.shape_text_drag {
            return drag.confirm_move(pointer_id);
        }
        let Some(press) = self.selection_press() else {
            return false;
        };
        if press.pointer_id != pointer_id || press.pending_origin.is_none() {
            return false;
        }
        self.activate_pending_move(document);
        true
    }

    fn activate_pending_move(&mut self, document: &DocumentModel) {
        self.state.interaction = match std::mem::take(&mut self.state.interaction) {
            InteractionState::PendingSelectionMove(state) => {
                let mut edit = self.begin_selection_edit_state(
                    document,
                    BeginSelectionEditRequest {
                        original_magnifiers: state.original_magnifiers,
                        pointer_id: state.pointer_id,
                        button: state.button,
                        original_elements: state.original_elements,
                        original_arrows: state.original_arrows,
                        original_bounds: state.original_bounds,
                        target: SelectionHitTarget::Move,
                        canvas_point: state.start_canvas_position,
                    },
                );
                edit.duplicate = state.duplicate;
                InteractionState::EditingSelection(edit)
            }
            InteractionState::PendingArrowMove(state) => {
                InteractionState::EditingArrow(EditArrowState {
                    pointer_id: state.pointer_id,
                    arrow_id: state.arrow_id,
                    preview_arrow: state.original_arrow.clone(),
                    original_arrow: state.original_arrow,
                    mode: if state.label {
                        ArrowEditMode::Label
                    } else {
                        ArrowEditMode::Move
                    },
                    start_canvas_position: state.start_canvas_position,
                    drag_offset: Point::new(0.0, 0.0),
                    suggested_binding: None,
                })
            }
            other => other,
        };
    }

    pub(super) fn process_selection_pointer_event(
        &mut self,
        document: &DocumentModel,
        event: PointerEvent,
    ) -> Result<InteractionOutput, ErrorCode> {
        let Some(press) = self.selection_press() else {
            return Ok(InteractionOutput::default());
        };
        if event.pointer_id != press.pointer_id {
            return Ok(InteractionOutput::default());
        }
        match event.event_type {
            PointerEventType::Down => Ok(InteractionOutput::default()),
            PointerEventType::DoubleClick => self.handle_line_double_click(document, event),
            PointerEventType::Move => {
                if press.button == PointerButton::Secondary
                    && !event.buttons.contains(PointerButtons::SECONDARY)
                {
                    return Ok(self.cancel_selection_drag());
                }
                if let Some(start) = press.pending_origin {
                    if pointer_drag_distance(start, event.position) < POINTER_DRAG_THRESHOLD {
                        return Ok(InteractionOutput {
                            consumed: true,
                            capture: PointerCaptureCommand::NoChange,
                            cursor: CursorCommand::Set(CursorStyle::Move),
                        });
                    }
                    self.activate_pending_move(document);
                }
                Ok(self.update_selection_drag(document, event))
            }
            PointerEventType::Up if press.released_by(&event) => {
                self.finish_selection_drag(document, event)
            }
            PointerEventType::Up => Ok(InteractionOutput::default()),
            PointerEventType::Cancel => Ok(self.cancel_selection_drag()),
            PointerEventType::Enter => self.handle_select_pointer_hover(document, event),
            PointerEventType::Leave => {
                self.set_hovered_element(None);
                Ok(InteractionOutput {
                    consumed: false,
                    capture: PointerCaptureCommand::NoChange,
                    cursor: CursorCommand::Set(CursorStyle::Default),
                })
            }
        }
    }

    fn update_selection_drag(
        &mut self,
        document: &DocumentModel,
        event: PointerEvent,
    ) -> InteractionOutput {
        let cursor = match &self.state.interaction {
            InteractionState::MarqueeSelection(state) => {
                let canvas_point =
                    view_to_canvas(event.position, &self.camera(), self.surface_size());
                self.set_marquee(selection_marquee_rectangle(
                    state.start_canvas_position,
                    canvas_point,
                    self.camera().zoom,
                ));
                CursorStyle::Default
            }
            InteractionState::EditingSelection(_) => {
                self.update_selection_edit_preview(document, event);
                let InteractionState::EditingSelection(active) = &self.state.interaction else {
                    return InteractionOutput::default();
                };
                self.active_cursor_for_selection_state(active)
            }
            InteractionState::EditingArrow(state) => {
                let mode = state.mode;
                self.update_arrow_edit_preview(document, event);
                active_cursor_for_arrow_mode(mode)
            }
            _ => return InteractionOutput::default(),
        };
        InteractionOutput {
            consumed: true,
            capture: PointerCaptureCommand::NoChange,
            cursor: CursorCommand::Set(cursor),
        }
    }

    fn finish_selection_drag(
        &mut self,
        document: &DocumentModel,
        event: PointerEvent,
    ) -> Result<InteractionOutput, ErrorCode> {
        let canvas_point = view_to_canvas(event.position, &self.camera(), self.surface_size());
        match &mut self.state.interaction {
            InteractionState::MarqueeSelection(state) => {
                let state = std::mem::take(state);
                self.state.interaction = InteractionState::Idle;
                self.clear_transient_visuals();
                self.commit_marquee_selection(document, state, canvas_point);
            }
            InteractionState::PendingSelectionMove(_) | InteractionState::PendingArrowMove(_) => {
                self.state.interaction = InteractionState::Idle;
            }
            InteractionState::EditingSelection(_) => {
                self.update_selection_edit_preview(document, event);
                self.commit_selection_edit(document)?;
            }
            InteractionState::EditingArrow(_) => {
                self.update_arrow_edit_preview(document, event);
                self.commit_arrow_edit(document, event)?;
            }
            _ => return Ok(InteractionOutput::default()),
        }
        Ok(InteractionOutput {
            consumed: true,
            capture: self.release_capture_command(),
            cursor: CursorCommand::Set(self.hover_cursor_for_canvas_point(
                document,
                self.tool_policy(),
                canvas_point,
            )),
        })
    }

    fn cancel_selection_drag(&mut self) -> InteractionOutput {
        self.cancel_interaction();
        InteractionOutput {
            consumed: true,
            capture: self.release_capture_command(),
            cursor: CursorCommand::Set(CursorStyle::Default),
        }
    }

    fn handle_select_pointer_hover(
        &mut self,
        document: &DocumentModel,
        event: PointerEvent,
    ) -> Result<InteractionOutput, ErrorCode> {
        let canvas_point = view_to_canvas(event.position, &self.camera(), self.surface_size());
        let policy = self.tool_policy();
        let intent =
            self.resolve_primary_pointer_intent(document, policy, canvas_point, event.modifiers);
        let cursor = self.update_hover_feedback_for_primary_pointer_intent(
            document,
            policy,
            intent,
            canvas_point,
        );
        Ok(InteractionOutput {
            consumed: false,
            capture: PointerCaptureCommand::NoChange,
            cursor: CursorCommand::Set(cursor),
        })
    }
}
