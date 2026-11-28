use super::*;
use crate::api::EndpointSnapPointer;

impl Editor {
    fn accepts_endpoint_snap_pointer(&self, pointer_id: u32) -> bool {
        match &self.state.interaction {
            InteractionState::Idle => matches!(
                self.state.active_tool,
                ActiveTool::FreeDraw | ActiveTool::Line
            ),
            InteractionState::CreatingArrow(state) => {
                self.state.active_tool == ActiveTool::Line && state.pointer_id == pointer_id
            }
            InteractionState::EditingArrow(state) => {
                state.original_arrow.is_line()
                    && matches!(state.mode, ArrowEditMode::Endpoint(_))
                    && state.pointer_id == pointer_id
            }
            _ => false,
        }
    }

    pub(super) fn track_endpoint_snap_pointer(
        &mut self,
        event: PointerEvent,
        was_idle: bool,
        generation: u64,
    ) {
        if matches!(
            event.event_type,
            PointerEventType::Leave | PointerEventType::Cancel
        ) {
            if self
                .view
                .get_mut()
                .endpoint_snap_pointer
                .take()
                .is_some_and(|pointer| pointer.generation == self.endpoint_snap_generation)
            {
                self.set_endpoint_snap_marker(None);
            }
            return;
        }
        if generation != self.endpoint_snap_generation {
            return;
        }
        if was_idle
            && !matches!(self.state.interaction, InteractionState::Idle)
            && (matches!(
                self.state.active_tool,
                ActiveTool::FreeDraw | ActiveTool::Line
            ) || self.accepts_endpoint_snap_pointer(event.pointer_id))
        {
            // An old idle sample from a different viewport cannot drive this gesture.
            self.endpoint_snap_generation = self.endpoint_snap_generation.wrapping_add(1);
            self.view.get_mut().endpoint_snap_pointer = None;
            self.bump_overlay_state_revision();
        }
        if self.accepts_endpoint_snap_pointer(event.pointer_id) {
            self.view.get_mut().endpoint_snap_pointer = Some(EndpointSnapPointer {
                event,
                generation: self.endpoint_snap_generation,
            });
        }
    }

    pub(super) fn refresh_endpoint_snap_modifiers(
        &mut self,
        document: &DocumentModel,
        modifiers: Modifiers,
    ) -> Result<CursorCommand, ErrorCode> {
        let Some(mut pointer) = self.view.get().endpoint_snap_pointer else {
            return Ok(CursorCommand::NoChange);
        };
        if pointer.generation != self.endpoint_snap_generation
            || !self.accepts_endpoint_snap_pointer(pointer.event.pointer_id)
            || pointer.event.modifiers == modifiers
        {
            return Ok(CursorCommand::NoChange);
        }
        let previous = pointer.event.modifiers;
        pointer.event.modifiers = modifiers;
        self.view.get_mut().endpoint_snap_pointer = Some(pointer);
        if !previous.ctrl && !modifiers.ctrl {
            return Ok(CursorCommand::NoChange);
        }

        let event = pointer.event;
        match &self.state.interaction {
            InteractionState::Idle => {
                let mut output = self.handle_idle_pointer_hover(document, event)?;
                if self.state.active_tool.uses_stroke_cursor() {
                    self.apply_stroke_cursor_priority(event, &mut output);
                }
                Ok(output.cursor)
            }
            InteractionState::CreatingArrow(_) => {
                Ok(self.handle_arrow_pointer_move(document, event)?.cursor)
            }
            InteractionState::EditingArrow(_) => {
                self.update_arrow_edit_preview(document, event);
                Ok(CursorCommand::NoChange)
            }
            _ => Ok(CursorCommand::NoChange),
        }
    }

    pub(crate) fn endpoint_snap_feedback(&self, document: &DocumentModel) -> Option<Point<f64>> {
        if !matches!(self.state.interaction, InteractionState::Idle) {
            return self
                .state
                .ui
                .endpoint_snap_marker
                .filter(|target| target.is_current_line_endpoint(document))
                .map(|target| target.point);
        }
        let pointer = self.view.get().endpoint_snap_pointer?;
        if pointer.generation != self.endpoint_snap_generation || !pointer.event.modifiers.ctrl {
            return None;
        }
        let point = view_to_canvas(pointer.event.position, &self.camera(), self.surface_size());
        let modifiers = pointer.event.modifiers;
        match self.state.active_tool {
            ActiveTool::FreeDraw => self
                .resolve_free_draw_endpoint(document, point, modifiers)
                .map(|target| target.point),
            ActiveTool::Line => match self.resolve_primary_pointer_intent(
                document,
                self.tool_policy(),
                point,
                modifiers,
            ) {
                PrimaryPointerIntent::BeginSnappedLine { point } => Some(point),
                _ => None,
            },
            _ => None,
        }
    }
}
