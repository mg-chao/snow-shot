use super::*;
use snow_draw_engine_document::ImageStripEdit;

impl Engine {
    pub fn host_history_state(&self, direction: i32) -> u64 {
        match direction {
            -1 => self.history.next_host_state(false),
            1 => self.history.next_host_state(true),
            _ => self.history.host_state(),
        }
    }

    /// Host resource tokens reachable through the current undo/redo history.
    /// Excluding redo returns the existing tokens retained by a new commit,
    /// allowing hosts to preflight resource admission without discarding redo.
    /// Tokens are sorted, unique and runtime-only; the engine owns no host assets.
    pub fn host_history_states(&self, include_redo: bool) -> Vec<u64> {
        self.history.host_history_states(include_redo)
    }

    /// A runtime token for detecting history mutations without enumerating its states.
    /// Empty/restored histories use zero; committed mutations receive unique tokens.
    pub fn host_history_generation(&self) -> u64 {
        self.history.mutation_generation()
    }

    pub fn commit_host_history_state(&mut self, state: u64) -> Result<MutationResult, ErrorCode> {
        if state == self.history.host_state() {
            return Err(ErrorCode::InvalidArgument);
        }
        let snapshot = self.capture_session_snapshot();
        self.history.push_host_state(state, snapshot);
        self.speech_bubble_layout_origin = None;
        self.refresh_all_viewports()
    }

    pub fn commit_host_strip_edit(
        &mut self,
        state: u64,
        edit: ImageStripEdit,
    ) -> Result<MutationResult, ErrorCode> {
        if state == 0 || state == self.history.host_state() {
            return Err(ErrorCode::InvalidArgument);
        }
        let transaction = self.model.document().host_strip_transaction(edit)?;
        let snapshot = self.capture_session_snapshot();
        let applied = self.model.apply_host_strip_transaction(&transaction)?;
        self.history
            .push_host_strip(state, snapshot.clone(), applied.inverse);
        self.speech_bubble_layout_origin = None;
        Ok(self.finish_document_change(&snapshot, &applied.changes))
    }

    pub fn history_state(&self) -> HistoryState {
        HistoryState {
            can_undo: self.history.can_undo(),
            can_redo: self.history.can_redo(),
        }
    }

    pub fn undo(&mut self) -> Result<bool, ErrorCode> {
        self.undo_with_viewport_changes()
            .map(|result| !result.changed_viewports.is_empty())
    }

    pub fn undo_with_viewport_changes(&mut self) -> Result<MutationResult, ErrorCode> {
        self.travel_history(false, None)
    }

    pub fn redo(&mut self) -> Result<bool, ErrorCode> {
        self.redo_with_viewport_changes()
            .map(|result| !result.changed_viewports.is_empty())
    }

    pub fn redo_with_viewport_changes(&mut self) -> Result<MutationResult, ErrorCode> {
        self.travel_history(true, None)
    }

    pub fn travel_host_strip_history(
        &mut self,
        redo: bool,
        destination: u64,
    ) -> Result<MutationResult, ErrorCode> {
        self.travel_history(redo, Some(destination))
    }

    fn travel_history(
        &mut self,
        redo: bool,
        prepared_host_state: Option<u64>,
    ) -> Result<MutationResult, ErrorCode> {
        let following_numeric_types = self
            .editor
            .serial_number_types_following_document(&self.model);
        let history_result = match prepared_host_state {
            Some(state) => self.history.travel(&mut self.model, redo, Some(state)),
            None if redo => self.history.redo(&mut self.model),
            None => self.history.undo(&mut self.model),
        }?;
        let Some(history_result) = history_result else {
            return Ok(MutationResult::default());
        };
        self.speech_bubble_layout_origin = None;
        self.editor.reset_magnifier_wheel_input();
        if history_result.serial_population_changed {
            self.editor.sync_serial_number_types_after_document_change(
                &self.model,
                &following_numeric_types,
            );
        }
        if history_result.restore_selection {
            self.editor
                .restore_history_selection(&self.model, &history_result.snapshot);
        }
        Ok(self.finish_document_change(&history_result.snapshot, &history_result.changes))
    }

    pub(super) fn apply_editor_command(
        &mut self,
        source_viewport_id: ViewportId,
        command: EditorCommand,
    ) -> Result<MutationResult, ErrorCode> {
        match command {
            EditorCommand::ApplyTransaction(command) => {
                self.commit_transaction(source_viewport_id, command)
            }
            EditorCommand::Undo => self.undo_with_viewport_changes(),
            EditorCommand::Redo => self.redo_with_viewport_changes(),
        }
    }

    pub(super) fn commit_transaction(
        &mut self,
        _source_viewport_id: ViewportId,
        command: ApplyTransactionCommand,
    ) -> Result<MutationResult, ErrorCode> {
        let ApplyTransactionCommand {
            mut transaction,
            history_undo_snapshot,
            created_selection_target,
        } = command;
        if transaction.is_empty() {
            return Ok(MutationResult::default());
        }
        let restored_labels = self
            .history
            .canonicalize_angle_wheel_transaction(&mut transaction);
        self.editor.append_arrow_text_layouts_preserving_labels(
            &self.model,
            &mut transaction,
            &restored_labels,
        );
        self.editor
            .append_speech_bubble_text_layouts(&self.model, &mut transaction);
        let redo_snapshot = self.capture_session_snapshot();
        let undo_snapshot = history_undo_snapshot.unwrap_or_else(|| redo_snapshot.clone());
        let label = transaction.label().to_owned();
        let redo = transaction.clone();
        let removes_elements = transaction.operations().iter().any(|operation| {
            matches!(
                operation,
                snow_draw_engine_document::Operation::RemoveElement { .. }
            )
        });
        let following_numeric_types = if removes_elements {
            self.editor
                .serial_number_types_following_document(&self.model)
        } else {
            Vec::new()
        };
        let apply_result = self.model.apply_transaction(transaction)?;
        self.speech_bubble_layout_origin = None;
        self.editor.advance_serial_number_counters_for_insertions(
            &self.model,
            &apply_result.changes.created,
        );
        // Deletion (including canvas reset) must update the creation value before
        // refreshing viewports, just as undo and redo do. Keep explicit defaults.
        if !apply_result.changes.removed.is_empty() {
            self.editor.sync_serial_number_types_after_document_change(
                &self.model,
                &following_numeric_types,
            );
        }
        // Selection follows successful creation only, never previews or failed transactions.
        if let Some(id) = created_selection_target {
            self.editor.select_created_element(&self.model, id);
        }
        let mutation_result = self.finish_document_change(&redo_snapshot, &apply_result.changes);
        let mut owners = HashMap::new();
        for operation in redo.operations() {
            use snow_draw_engine_document::{ElementData, Operation};
            let (id, data) = match operation {
                Operation::InsertElement { id, data, .. }
                | Operation::UpdateElementData { id, data } => (*id, data),
                Operation::RestoreElement { element, .. } => (element.id, &element.data),
                _ => continue,
            };
            if !matches!(data, ElementData::SpeechBubble(_) | ElementData::Text(_)) {
                continue;
            }
            let owner = if self.model.speech_bubble(id).is_ok() {
                Some(id)
            } else {
                self.model.speech_bubble_id_for_text(id)
            };
            if let Some(owner) = owner
                && !owners.contains_key(&owner)
                && let Some(layout_key) = self
                    .editor
                    .speech_bubble_document_layout_key(&self.model, owner)
            {
                owners.insert(owner, layout_key);
            }
        }
        self.history.push_committed(
            label,
            redo,
            apply_result.inverse.clone(),
            undo_snapshot,
            redo_snapshot,
        );
        if !owners.is_empty()
            && self
                .history
                .can_amend_latest(self.history.mutation_generation())
        {
            self.speech_bubble_layout_origin = Some(SpeechBubbleLayoutOrigin {
                revision: self.model.document_revision(),
                history_generation: self.history.mutation_generation(),
                owners,
            });
        }
        Ok(mutation_result)
    }

    pub(super) fn capture_session_snapshot(&self) -> DocumentSyncSnapshot {
        self.editor.capture_document_sync_snapshot(&self.model)
    }

    pub(super) fn finish_document_change(
        &mut self,
        snapshot: &DocumentSyncSnapshot,
        changes: &snow_draw_engine_document::DocumentDelta,
    ) -> MutationResult {
        self.scene_cache.sync(&self.model, Some(changes));
        for slot in self.viewports.values_mut() {
            if let Some(retained) = &mut slot.retained {
                retained.get_mut().document_changed(changes);
            }
        }
        self.editor
            .sync_arrow_text_cache_after_document_change(&self.model, changes);
        self.editor
            .sync_after_document_change(&self.model, snapshot);
        self.refresh_all_viewports().unwrap_or_default()
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use snow_draw_engine_document::{ElementMeta, SerialNumberData, SerialNumberType, Transaction};

    fn engine_with_serial_numbers(numbers: &[i64], next: i64) -> Engine {
        let mut config = EngineConfig::default();
        config.style_defaults.editor.serial_number.number = next;
        let mut engine = Engine::new(config);
        for (index, number) in numbers.iter().enumerate() {
            let mut transaction = Transaction::new("Create serial number");
            transaction.insert_serial_number(
                ElementId {
                    index: index as u32,
                    generation: 1,
                },
                ElementMeta::default(),
                SerialNumberData {
                    number: *number,
                    ..Default::default()
                },
            );
            engine
                .commit_transaction(
                    ViewportId(0),
                    ApplyTransactionCommand {
                        transaction,
                        history_undo_snapshot: None,
                        created_selection_target: None,
                    },
                )
                .unwrap();
        }
        engine
    }

    #[test]
    fn serial_number_deletion_updates_toolbar_and_history() {
        for (numbers, next, deleted, expected) in [
            (vec![1, 2, 3], 4, 2, 3),
            (vec![1, 5], 6, 1, 2),
            (vec![1], 2, 0, 1),
            (vec![3, 1], 4, 1, 4),
            (vec![3, 3], 4, 1, 4),
            (vec![1, i64::MAX], i64::MAX, 1, 2),
            (vec![1, 2, 3], 10, 2, 10),
        ] {
            let mut engine = engine_with_serial_numbers(&numbers, next);
            let viewport = engine.create_viewport(ViewportConfig::default()).unwrap();
            engine
                .set_viewport_active_tool(viewport, ActiveTool::SerialNumber)
                .unwrap();
            engine
                .select_element_with_viewport_changes(
                    viewport,
                    ElementId {
                        index: deleted,
                        generation: 1,
                    },
                )
                .unwrap();
            engine
                .delete_selected_with_viewport_changes(viewport)
                .unwrap();
            assert_eq!(
                engine
                    .viewport_style_toolbar_state(viewport)
                    .unwrap()
                    .serial_number_style
                    .number,
                expected
            );
            engine.undo().unwrap();
            assert_eq!(
                engine.editor.serial_number_style(&engine.model).number,
                next
            );
            engine.redo().unwrap();
            assert_eq!(
                engine
                    .viewport_style_toolbar_state(viewport)
                    .unwrap()
                    .serial_number_style
                    .number,
                expected
            );
        }
    }

    #[test]
    fn serial_number_canvas_reset_updates_toolbar_and_history() {
        let mut engine = engine_with_serial_numbers(&[1, 2, 3], 4);
        let viewport = engine.create_viewport(ViewportConfig::default()).unwrap();
        engine
            .set_viewport_active_tool(viewport, ActiveTool::SerialNumber)
            .unwrap();
        engine
            .delete_all_elements_with_viewport_changes(viewport)
            .unwrap();
        assert_eq!(
            engine
                .viewport_style_toolbar_state(viewport)
                .unwrap()
                .serial_number_style
                .number,
            1
        );
        engine.undo().unwrap();
        assert_eq!(
            engine
                .viewport_style_toolbar_state(viewport)
                .unwrap()
                .serial_number_style
                .number,
            4
        );
        engine.redo().unwrap();
        assert_eq!(
            engine
                .viewport_style_toolbar_state(viewport)
                .unwrap()
                .serial_number_style
                .number,
            1
        );
    }

    #[test]
    fn serial_number_history_keeps_following_document_maximum() {
        for numbers in [vec![1, 2, 3], vec![1, 5], vec![1], vec![1, i64::MAX]] {
            let next = numbers.last().unwrap().saturating_add(1);
            let mut engine = engine_with_serial_numbers(&numbers, next);
            engine.undo().unwrap();
            let expected = numbers.iter().rev().nth(1).copied().unwrap_or(0) + 1;
            assert_eq!(
                engine.editor.serial_number_style(&engine.model).number,
                expected
            );
            engine.redo().unwrap();
            assert_eq!(
                engine.editor.serial_number_style(&engine.model).number,
                next
            );
        }
    }

    #[test]
    fn serial_number_history_preserves_default_changed_before_redo() {
        let mut engine = engine_with_serial_numbers(&[1, 2, 3], 4);
        engine.undo().unwrap();
        let mut style = engine.editor.serial_number_style(&engine.model);
        style.number = 10;
        engine
            .editor
            .set_serial_number_style(&engine.model, style)
            .unwrap();
        engine.redo().unwrap();
        assert_eq!(engine.editor.serial_number_style(&engine.model).number, 10);
    }

    #[test]
    fn serial_number_history_repeated_undo_redo_and_empty_history() {
        let mut engine = engine_with_serial_numbers(&[1, 2, 3], 4);
        for expected in [3, 2, 1, 1] {
            engine.undo().unwrap();
            assert_eq!(
                engine.editor.serial_number_style(&engine.model).number,
                expected
            );
        }
        for expected in [2, 3, 4, 4] {
            engine.redo().unwrap();
            assert_eq!(
                engine.editor.serial_number_style(&engine.model).number,
                expected
            );
        }
    }

    #[test]
    fn serial_number_history_preserves_custom_defaults_and_unchanged_maximum() {
        for (numbers, next) in [
            (vec![1, 2, 3], 10),
            (vec![1, 2, 3], 2),
            (vec![3, 1], 4),
            (vec![3, 3], 4),
        ] {
            let mut engine = engine_with_serial_numbers(&numbers, next);
            // Imports advance automatic counters. A custom start below those
            // values must be requested explicitly, as it is in the UI.
            let mut style = engine.editor.serial_number_style(&engine.model);
            if style.number != next {
                style.number = next;
                engine
                    .editor
                    .set_serial_number_style_patch(
                        &engine.model,
                        style,
                        snow_draw_engine_editor::SERIAL_NUMBER_STYLE_MIXED_NUMBER,
                    )
                    .unwrap();
            }
            engine.undo().unwrap();
            assert_eq!(
                engine.editor.serial_number_style(&engine.model).number,
                next
            );
            engine.redo().unwrap();
            assert_eq!(
                engine.editor.serial_number_style(&engine.model).number,
                next
            );
        }
    }

    #[test]
    fn serial_number_type_change_participates_in_undo_and_redo() {
        let mut engine = engine_with_serial_numbers(&[1], 2);
        let viewport = engine.create_viewport(Default::default()).unwrap();
        let id = ElementId {
            index: 0,
            generation: 1,
        };
        engine.editor.select_element(&engine.model, id).unwrap();
        let mut style = engine.editor.serial_number_style(&engine.model);
        style.serial_number_type = SerialNumberType::Circle;

        engine
            .set_viewport_serial_number_style(viewport, style)
            .unwrap();
        assert_eq!(
            engine.model.serial_number(id).unwrap().serial_number_type,
            SerialNumberType::Circle
        );

        engine.undo().unwrap();
        assert_eq!(
            engine.model.serial_number(id).unwrap().serial_number_type,
            SerialNumberType::OutlinedCircle
        );

        engine.redo().unwrap();
        assert_eq!(
            engine.model.serial_number(id).unwrap().serial_number_type,
            SerialNumberType::Circle
        );
    }
}
