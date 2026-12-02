use serde::{Deserialize, Serialize};
use snow_draw_engine_core::ErrorCode;
use snow_draw_engine_document::{
    Document, TextData, TextLayoutSize, validate_text, validate_text_layout_size,
};
use snow_draw_engine_editor::PersistedEditorSession;
use snow_draw_engine_model::DocumentModel;

use crate::engine::EngineConfig as RuntimeEngineConfig;
use crate::persistence::{DrawingPayloadKind, deserialize_drawing};
use crate::{Engine, history::HistoryStore};

// Persisted counters became authoritative for badge creation in version 9.
const SERIAL_NUMBER_COUNTERS_SESSION_SCHEMA_VERSION: u32 = 9;
pub const DOCUMENT_SESSION_SCHEMA_VERSION: u32 = 17;
pub const DOCUMENT_HISTORY_SCHEMA_VERSION: u32 = 12;
pub const MAX_DOCUMENT_SESSION_BYTES: usize = 16 * 1024 * 1024;

pub type TextLayoutMeasurer<'a> = dyn FnMut(&TextData) -> Result<TextLayoutSize, ErrorCode> + 'a;

fn migrate_text_layouts(
    document: &mut Document,
    history: &mut HistoryStore,
    measure: Option<&mut TextLayoutMeasurer<'_>>,
) -> Result<(), ErrorCode> {
    let Some(measure) = measure.filter(|_| !document.canvas_text_layouts) else {
        return Ok(());
    };
    let mut update = |text: &mut TextData| {
        validate_text(text)?;
        if text.layout.ink().is_none() || text.width() < 1.0 {
            return Ok(());
        }
        let layout = measure(text)?;
        // Keep the saved position and wrap width. In particular, bound text must
        // stay centered on its owner through history replay.
        text.layout = validate_text_layout_size(
            layout.with_wrap(text.width(), text.height().max(layout.height())),
        )?;
        Ok(())
    };
    document.update_text_layouts(&mut update)?;
    history.update_text_layouts(&mut update)?;
    document.canvas_text_layouts = true;
    Ok(())
}

#[derive(Serialize, Deserialize)]
#[serde(rename_all = "camelCase", deny_unknown_fields)]
struct DocumentSession {
    schema_version: u32,
    document: Document,
    history: HistoryStore,
    editor: PersistedEditorSession,
    session_config_seeded: bool,
}

#[derive(Serialize, Deserialize)]
#[serde(rename_all = "camelCase", deny_unknown_fields)]
struct DocumentHistory {
    schema_version: u32,
    document: Document,
    history: HistoryStore,
}

#[derive(Serialize)]
#[serde(rename_all = "camelCase")]
struct DocumentSessionRef<'a> {
    schema_version: u32,
    document: &'a Document,
    history: &'a HistoryStore,
    editor: PersistedEditorSession,
    session_config_seeded: bool,
}

#[derive(Serialize)]
#[serde(rename_all = "camelCase")]
struct DocumentHistoryRef<'a> {
    schema_version: u32,
    document: &'a Document,
    history: &'a HistoryStore,
}

#[derive(Default)]
struct BoundedSessionWriter {
    bytes: Vec<u8>,
    exceeded: bool,
}

impl std::io::Write for BoundedSessionWriter {
    fn write(&mut self, bytes: &[u8]) -> std::io::Result<usize> {
        if bytes.len() > MAX_DOCUMENT_SESSION_BYTES.saturating_sub(self.bytes.len()) {
            self.exceeded = true;
            return Err(std::io::Error::other("document session capacity exceeded"));
        }
        let required = self.bytes.len() + bytes.len();
        if required > self.bytes.capacity() {
            let capacity = required
                .max(self.bytes.capacity().saturating_mul(2))
                .clamp(4096, MAX_DOCUMENT_SESSION_BYTES);
            self.bytes.reserve_exact(capacity - self.bytes.len());
        }
        self.bytes.extend_from_slice(bytes);
        Ok(bytes.len())
    }

    fn flush(&mut self) -> std::io::Result<()> {
        Ok(())
    }
}

fn serialize_bounded(value: &impl Serialize) -> Result<Vec<u8>, ErrorCode> {
    let mut output = BoundedSessionWriter::default();
    serde_json::to_writer(&mut output, value).map_err(|_| {
        if output.exceeded {
            ErrorCode::InvalidState
        } else {
            ErrorCode::Internal
        }
    })?;
    Ok(output.bytes)
}

impl Engine {
    pub fn serialize_selected_element_ids(&self) -> Result<Vec<u8>, ErrorCode> {
        serialize_bounded(&self.selected_ids())
    }

    pub fn serialize_selected_draw_template(&self) -> Result<Vec<u8>, ErrorCode> {
        let template = self.editor.selected_draw_template(&self.model)?;
        serialize_bounded(&template)
    }

    pub fn serialize_document_session(&self) -> Result<Vec<u8>, ErrorCode> {
        let session = DocumentSessionRef {
            schema_version: DOCUMENT_SESSION_SCHEMA_VERSION,
            document: self.model.document(),
            history: &self.history,
            editor: self.editor.persisted(),
            session_config_seeded: self.session_config_seeded,
        };
        serialize_bounded(&session)
    }

    /// A restorable session of committed content without undo/redo or transient editor state.
    /// Its cost and size depend on the current document, never on accumulated history.
    /// The current session still must fit the persisted-session limit of 16 MiB.
    pub fn serialize_document_snapshot(&self) -> Result<Vec<u8>, ErrorCode> {
        let session = DocumentSessionRef {
            schema_version: DOCUMENT_SESSION_SCHEMA_VERSION,
            document: self.model.document(),
            history: &HistoryStore::default(),
            editor: self.editor.persisted(),
            session_config_seeded: self.session_config_seeded,
        };
        serialize_bounded(&session)
    }

    /// Canonical current-document JSON bytes, not a hash or a restorable session.
    /// Excludes history, editor defaults, revisions, and unused trailing element slots.
    pub fn document_checkpoint(&self) -> Result<Vec<u8>, ErrorCode> {
        serde_json::to_vec(&self.model.document().content_checkpoint())
            .map_err(|_| ErrorCode::Internal)
    }

    #[cfg(test)]
    fn from_serialized_document_session(bytes: &[u8]) -> Result<Self, ErrorCode> {
        Self::from_serialized_document_session_with_config(bytes, RuntimeEngineConfig::default())
    }

    pub fn from_serialized_document_session_with_config(
        bytes: &[u8],
        config: RuntimeEngineConfig,
    ) -> Result<Self, ErrorCode> {
        Self::restore_session_with_text_layouts(bytes, config, None)
    }

    pub fn restore_session_with_text_layouts(
        bytes: &[u8],
        config: RuntimeEngineConfig,
        measure: Option<&mut TextLayoutMeasurer<'_>>,
    ) -> Result<Self, ErrorCode> {
        let mut session: DocumentSession = deserialize_drawing(bytes, DrawingPayloadKind::Session)?;
        if !(1..=DOCUMENT_SESSION_SCHEMA_VERSION).contains(&session.schema_version) {
            return Err(ErrorCode::Unsupported);
        }

        migrate_text_layouts(&mut session.document, &mut session.history, measure)?;
        let model = DocumentModel::from_document(session.document)?;
        session.history.normalize_angle_invariants()?;
        session.history.validate_session(&model)?;
        let mut editor = snow_draw_engine_editor::EditorSession::from_persisted_with_document(
            session.editor,
            &model,
        )?;
        if session.schema_version < SERIAL_NUMBER_COUNTERS_SESSION_SCHEMA_VERSION {
            editor.advance_serial_number_counters_for_insertions(&model, model.paint_order());
        }
        let mut engine = Self::try_new(config)?;
        engine.model = model;
        engine.history = session.history;
        engine.editor = editor;
        engine.session_config_seeded = session.session_config_seeded;
        engine.scene_cache = Default::default();
        engine.scene_cache.sync(&engine.model, None);
        Ok(engine)
    }

    pub fn serialize_document_history(&self) -> Result<Vec<u8>, ErrorCode> {
        let history = DocumentHistoryRef {
            schema_version: DOCUMENT_HISTORY_SCHEMA_VERSION,
            document: self.model.document(),
            history: &self.history,
        };
        serialize_bounded(&history)
    }

    #[cfg(test)]
    fn from_serialized_document_history(bytes: &[u8]) -> Result<Self, ErrorCode> {
        Self::from_serialized_document_history_with_config(bytes, RuntimeEngineConfig::default())
    }

    pub fn from_serialized_document_history_with_config(
        bytes: &[u8],
        config: RuntimeEngineConfig,
    ) -> Result<Self, ErrorCode> {
        Self::restore_history_with_text_layouts(bytes, config, None)
    }

    pub fn restore_history_with_text_layouts(
        bytes: &[u8],
        config: RuntimeEngineConfig,
        measure: Option<&mut TextLayoutMeasurer<'_>>,
    ) -> Result<Self, ErrorCode> {
        let mut history: DocumentHistory = deserialize_drawing(bytes, DrawingPayloadKind::History)?;
        if !(1..=DOCUMENT_HISTORY_SCHEMA_VERSION).contains(&history.schema_version) {
            return Err(ErrorCode::Unsupported);
        }

        migrate_text_layouts(&mut history.document, &mut history.history, measure)?;
        let model = DocumentModel::from_document(history.document)?;
        history.history.normalize_angle_invariants()?;
        history.history.validate_session(&model)?;
        let mut engine = Self::try_new(config)?;
        engine.editor.reset_editing_state();
        engine.model = model;
        engine.history = history.history;
        engine.editor.advance_serial_number_counters_for_insertions(
            &engine.model,
            engine.model.paint_order(),
        );
        engine.scene_cache.sync(&engine.model, None);
        Ok(engine)
    }

    pub fn restore_document_history_preserving_editor_styles(
        &mut self,
        bytes: &[u8],
    ) -> Result<crate::MutationResult, ErrorCode> {
        self.replace_history_with_text_layouts(bytes, None)
    }

    pub fn replace_history_with_text_layouts(
        &mut self,
        bytes: &[u8],
        measure: Option<&mut TextLayoutMeasurer<'_>>,
    ) -> Result<crate::MutationResult, ErrorCode> {
        let replacement =
            Self::restore_history_with_text_layouts(bytes, self.config.clone(), measure)?;
        self.style_preview = None;
        self.model = replacement.model;
        self.history = replacement.history;
        self.speech_bubble_layout_origin = None;
        self.editor.reset_editing_state();
        self.editor
            .advance_serial_number_counters_for_insertions(&self.model, self.model.paint_order());
        self.scene_cache = Default::default();
        self.scene_cache.sync(&self.model, None);
        self.invalidate_retained_viewports();
        self.refresh_all_viewports()
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use snow_draw_engine_core::{ColorRgba8, CornerRadii, Point};
    use snow_draw_engine_document::{
        CanvasFilterType, ElementMeta, FillStyle, FilterData, HighlightShape, RectangleData,
        RectangleElementKind, SerialNumberData, SerialNumberType, StrokeStyle, Transaction,
        WatermarkConfig, WatermarkTemplateApplicationTime,
    };
    use snow_draw_engine_editor::ActiveTool;

    #[test]
    fn bound_creation_styles_round_trip_and_legacy_sessions_seed_from_standalone() {
        use crate::{BoundCreationStyles, TextCreationScenario};
        use snow_draw_engine_document::{TextHorizontalAlign, TextVerticalAlign};
        let mut engine = Engine::default();
        let mut text = engine.text_creation_style(TextCreationScenario::Standalone);
        text.font_size = 33.0;
        text.horizontal_align = TextHorizontalAlign::Right;
        text.vertical_align = TextVerticalAlign::Bottom;
        let mut arrow = engine.editor.arrow_style(&engine.model);
        arrow.stroke_width = 9.0;
        let seed = BoundCreationStyles::from_standalone(&text, arrow);
        let mut custom = seed.clone();
        custom.serial_number_text.italic = true;
        custom.shape_text.bold = true;
        custom.speech_bubble_text.vertical_align = TextVerticalAlign::Top;
        custom.arrow_text.font_size = 43.0;
        custom.serial_number_arrow.stroke_width = 11.0;
        engine
            .set_text_and_arrow_creation_styles(text, arrow, custom.clone())
            .unwrap();
        let bytes = engine.serialize_document_session().unwrap();
        let mut legacy: serde_json::Value = serde_json::from_slice(&bytes).unwrap();
        legacy["schemaVersion"] = 16.into();
        legacy["editor"]
            .as_object_mut()
            .unwrap()
            .remove("boundStyles")
            .unwrap();
        for (payload, profiles) in [
            (bytes, custom),
            (serde_json::to_vec(&legacy).unwrap(), seed),
        ] {
            let restored = Engine::from_serialized_document_session(&payload).unwrap();
            assert_eq!(
                restored
                    .text_creation_style(TextCreationScenario::Standalone)
                    .font_size,
                33.0
            );
            assert_eq!(
                restored.text_creation_style(TextCreationScenario::Shape),
                profiles.shape_text
            );
            assert_eq!(
                restored.text_creation_style(TextCreationScenario::SerialNumber),
                profiles.serial_number_text
            );
            assert_eq!(
                restored.text_creation_style(TextCreationScenario::Arrow),
                profiles.arrow_text
            );
            assert_eq!(
                restored.text_creation_style(TextCreationScenario::SpeechBubble),
                profiles.speech_bubble_text
            );
            let saved: serde_json::Value =
                serde_json::from_slice(&restored.serialize_document_session().unwrap()).unwrap();
            assert_eq!(
                saved["editor"]["boundStyles"],
                serde_json::to_value(profiles).unwrap()
            );
        }
    }

    #[test]
    fn current_snapshot_and_checkpoint_ignore_oversized_history() {
        let mut engine = Engine::default();
        let initial_snapshot = engine.serialize_document_snapshot().unwrap();
        let initial_checkpoint = engine.document_checkpoint().unwrap();
        let selection = engine.editor.capture_document_sync_snapshot(&engine.model);
        // Legal history labels alone exceed the persisted-session budget, while the
        // committed document stays empty. Snapshots and dirty checks must still work.
        for _ in 0..1024 {
            engine.history.push_committed(
                "h".repeat(16_384),
                Transaction::new("edit"),
                Transaction::new("edit"),
                selection.clone(),
                selection.clone(),
            );
        }
        assert_eq!(
            engine.serialize_document_session().unwrap_err(),
            ErrorCode::InvalidState
        );
        assert_eq!(
            engine.serialize_document_snapshot().unwrap(),
            initial_snapshot
        );
        assert_eq!(engine.document_checkpoint().unwrap(), initial_checkpoint);
        let restored = Engine::from_serialized_document_session(&initial_snapshot).unwrap();
        assert!(!restored.history.can_undo());
        assert!(!restored.history.can_redo());
        assert_eq!(restored.document_checkpoint().unwrap(), initial_checkpoint);
    }

    #[test]
    fn current_snapshot_preserves_render_configuration_and_excludes_editor_drafts() {
        use snow_draw_engine_editor::{ActiveTextDraftPresentation, ActiveTextDraftTarget};

        let mut config = RuntimeEngineConfig::default();
        config.style_defaults.watermark.text = "watermark".into();
        config.style_defaults.watermark.opacity = 0.7;
        config.style_defaults.spotlight.opacity = 0.3;
        let mut engine = Engine::new(config);
        let viewport = engine.create_viewport(Default::default()).unwrap();
        let mut render_config = engine.editor.config();
        render_config.clear_color = ColorRgba8 {
            r: 8,
            g: 16,
            b: 32,
            a: 64,
        };
        render_config.grid.enabled = true;
        render_config.grid.size = 17.0;
        engine.editor.set_config(render_config).unwrap();
        let id = engine.model.peek_next_element_id();
        engine
            .create_text_with_viewport_changes(
                viewport,
                Point::new(20.0, 30.0),
                "committed label",
                snow_draw_engine_document::TextLayoutSize::new(140.0, 30.0),
            )
            .unwrap();
        engine.editor.select_element(&engine.model, id).unwrap();
        let mut text = engine.model.text(id).unwrap().clone();
        text.text = "uncommitted label".into();
        engine
            .set_active_text_draft_presentation_with_viewport_changes(
                viewport,
                ActiveTextDraftPresentation {
                    target: ActiveTextDraftTarget::Existing(id),
                    revision: 1,
                    text,
                },
            )
            .unwrap();
        engine.session_config_seeded = true;
        let restored = Engine::from_serialized_document_session(
            &engine.serialize_document_snapshot().unwrap(),
        )
        .unwrap();
        assert_eq!(restored.model.document(), engine.model.document());
        assert_eq!(restored.editor.config(), render_config);
        assert_eq!(restored.watermark_config(), engine.watermark_config());
        assert_eq!(restored.spotlight_config(), engine.spotlight_config());
        assert_eq!(restored.model.text(id).unwrap().text, "committed label");
        assert!(restored.editor.active_text_draft_presentation().is_none());
        assert!(restored.editor.selected_ids().is_empty());
        assert_eq!(restored.editor.active_tool(), ActiveTool::Select);
        assert!(!restored.history.can_undo());
        assert!(restored.session_config_seeded);
    }

    #[test]
    fn current_checkpoint_canonicalizes_allocation_and_tracks_committed_decorations() {
        let mut engine = Engine::default();
        let baseline = engine.document_checkpoint().unwrap();
        let mut transaction = Transaction::new("rectangle");
        let id = engine.model.peek_next_element_id();
        transaction.insert_text(
            id,
            ElementMeta::default(),
            snow_draw_engine_document::TextData::default(),
        );
        let undo = engine.model.apply_transaction(transaction).unwrap().inverse;
        assert_ne!(engine.document_checkpoint().unwrap(), baseline);
        engine.model.apply_history_transaction(&undo).unwrap();
        assert_eq!(engine.document_checkpoint().unwrap(), baseline);

        engine.editor.set_active_tool(ActiveTool::Shape).unwrap();
        engine
            .editor
            .set_grid_config(snow_draw_engine_core::GridConfig {
                enabled: true,
                size: 12.0,
            })
            .unwrap();
        engine.commit_host_history_state(42).unwrap();
        assert_eq!(engine.document_checkpoint().unwrap(), baseline);

        let mut decorations = Transaction::new("decorations");
        let mut watermark = engine.watermark_config().clone();
        watermark.text = "changed".into();
        decorations.update_watermark(watermark);
        let inverse = engine.model.apply_transaction(decorations).unwrap().inverse;
        assert_ne!(engine.document_checkpoint().unwrap(), baseline);
        engine.model.apply_history_transaction(&inverse).unwrap();
        assert_eq!(engine.document_checkpoint().unwrap(), baseline);
        let json: serde_json::Value = serde_json::from_slice(&baseline).unwrap();
        assert!(json.get("revision").is_none());
        assert!(json.get("next_index").is_none());
        assert_eq!(json["slots"], serde_json::json!([]));
    }

    #[test]
    fn current_checkpoint_is_not_limited_by_session_capacity() {
        let mut engine = Engine::default();
        let mut transaction = Transaction::new("large watermark");
        let mut watermark = engine.watermark_config().clone();
        watermark.text = "x".repeat(MAX_DOCUMENT_SESSION_BYTES + 1);
        transaction.update_watermark(watermark);
        engine.model.apply_transaction(transaction).unwrap();
        assert!(engine.document_checkpoint().unwrap().len() > MAX_DOCUMENT_SESSION_BYTES);
        assert_eq!(
            engine.serialize_document_snapshot().unwrap_err(),
            ErrorCode::InvalidState
        );
    }

    #[test]
    fn serialization_rejects_growth_before_exceeding_capacity() {
        use std::io::Write;
        let mut writer = BoundedSessionWriter::default();
        let block = [b'x'; 4096];
        for _ in 0..MAX_DOCUMENT_SESSION_BYTES / block.len() {
            writer.write_all(&block).unwrap();
        }
        assert_eq!(writer.bytes.len(), MAX_DOCUMENT_SESSION_BYTES);
        assert!(writer.write_all(b"x").is_err());
        assert_eq!(writer.bytes.len(), MAX_DOCUMENT_SESSION_BYTES);
        assert!(writer.bytes.capacity() <= MAX_DOCUMENT_SESSION_BYTES);
        assert!(writer.exceeded);
        assert_eq!(
            serialize_bounded(&writer.bytes).unwrap_err(),
            ErrorCode::InvalidState
        );
        let mut irregular = BoundedSessionWriter::default();
        irregular
            .write_all(&writer.bytes[..MAX_DOCUMENT_SESSION_BYTES / 2 + 1])
            .unwrap();
        irregular.write_all(b"x").unwrap();
        assert!(irregular.bytes.capacity() <= MAX_DOCUMENT_SESSION_BYTES);
    }

    #[test]
    fn document_session_round_trips_and_rejects_invalid_payloads() {
        let mut engine = Engine::new(RuntimeEngineConfig::default());
        let id = engine.model.peek_next_element_id();
        let mut transaction = Transaction::new("rectangle");
        let rectangle = RectangleData {
            text_element_id: None,
            stroke_rendering_style: Default::default(),
            stroke_rendering_seed: 0,
            rectangle_kind: RectangleElementKind::Rectangle,
            highlight_shape: HighlightShape::Rectangle,
            center: Point::new(24.0, 32.0),
            width: 80.0,
            height: 60.0,
            rotation: 0.0,
            fill: ColorRgba8 {
                r: 1,
                g: 2,
                b: 3,
                a: 255,
            },
            fill_style: FillStyle::Solid,
            stroke: ColorRgba8::default(),
            stroke_width: 1.0,
            stroke_style: StrokeStyle::Solid,
            corner_radii: CornerRadii::default(),
            opacity: 1.0,
        };
        transaction.insert_rectangle(id, ElementMeta::default(), rectangle);
        let first_redo = transaction.clone();
        engine.model.apply_transaction(transaction).unwrap();
        let first_snapshot = engine.editor.capture_document_sync_snapshot(&engine.model);
        let mut first_undo = Transaction::new("remove rectangle");
        first_undo.remove_element(id);
        engine.history.push_committed(
            "rectangle",
            first_redo,
            first_undo,
            first_snapshot.clone(),
            first_snapshot,
        );

        let second_id = engine.model.peek_next_element_id();
        let mut second_redo = Transaction::new("second rectangle");
        second_redo.insert_rectangle(
            second_id,
            ElementMeta::default(),
            RectangleData {
                center: Point::new(140.0, 120.0),
                ..rectangle
            },
        );
        engine.model.apply_transaction(second_redo.clone()).unwrap();
        let second_snapshot = engine.editor.capture_document_sync_snapshot(&engine.model);
        let mut second_undo = Transaction::new("remove second rectangle");
        second_undo.remove_element(second_id);
        engine.history.push_committed(
            "second rectangle",
            second_redo,
            second_undo,
            second_snapshot.clone(),
            second_snapshot,
        );
        engine.history.undo(&mut engine.model).unwrap();

        let bytes = engine.serialize_document_session().unwrap();
        let legacy = DocumentSession {
            schema_version: DOCUMENT_SESSION_SCHEMA_VERSION,
            document: engine.model.document().clone(),
            history: engine.history.clone(),
            editor: engine.editor.persisted(),
            session_config_seeded: engine.session_config_seeded,
        };
        assert_eq!(bytes, serde_json::to_vec(&legacy).unwrap());
        let restored = Engine::from_serialized_document_session(&bytes).unwrap();
        assert_eq!(restored.model.document(), engine.model.document());
        assert_eq!(restored.history, engine.history);
        assert_eq!(restored.editor.persisted(), engine.editor.persisted());
        assert!(Engine::from_serialized_document_session(&bytes[..bytes.len() - 1]).is_err());

        let mut unsupported: serde_json::Value = serde_json::from_slice(&bytes).unwrap();
        unsupported["schemaVersion"] = serde_json::json!(999);
        assert!(
            Engine::from_serialized_document_session(&serde_json::to_vec(&unsupported).unwrap())
                .is_err()
        );

        let mut invalid_history: serde_json::Value = serde_json::from_slice(&bytes).unwrap();
        invalid_history["history"]["undoStack"][0]["redo"]["operations"] = serde_json::json!([]);
        assert!(
            Engine::from_serialized_document_session(
                &serde_json::to_vec(&invalid_history).unwrap()
            )
            .is_err()
        );

        let oversized = vec![b' '; MAX_DOCUMENT_SESSION_BYTES + 1];
        assert!(Engine::from_serialized_document_session(&oversized).is_err());
    }

    #[test]
    fn emboss_document_and_editor_session_round_trip_preserves_filter_variants() {
        assert_eq!(CanvasFilterType::Emboss as u32, 4);
        let mut config = RuntimeEngineConfig::default();
        config.style_defaults.editor.rectangle_filter.filter_type = CanvasFilterType::Emboss;
        config.style_defaults.editor.rectangle_filter.strength = 0.75;
        config.style_defaults.editor.pen_filter.filter_type = CanvasFilterType::Emboss;
        config.style_defaults.editor.pen_filter.strength = 0.75;
        let mut engine = Engine::new(config);

        let emboss_id = engine.model.allocate_element_id();
        let mut transaction = Transaction::new("emboss filter");
        transaction.insert_filter(
            emboss_id,
            ElementMeta::default(),
            FilterData {
                filter_type: CanvasFilterType::Emboss,
                strength: 0.75,
                ..FilterData::default()
            },
        );
        engine.model.apply_transaction(transaction).unwrap();

        let bytes = engine.serialize_document_session().unwrap();
        let json: serde_json::Value = serde_json::from_slice(&bytes).unwrap();
        let serialized = json.to_string();
        assert!(serialized.matches("\"Emboss\"").count() >= 3);

        let restored = Engine::from_serialized_document_session(&bytes).unwrap();
        assert_eq!(
            restored.model.filter(emboss_id).unwrap().filter_type,
            CanvasFilterType::Emboss
        );
        assert_eq!(restored.editor.persisted(), engine.editor.persisted());

        for (filter_type, representation) in [
            (CanvasFilterType::Mosaic, "Mosaic"),
            (CanvasFilterType::GaussianBlur, "GaussianBlur"),
            (CanvasFilterType::Grayscale, "Grayscale"),
            (CanvasFilterType::Inversion, "Inversion"),
            (CanvasFilterType::Emboss, "Emboss"),
            (CanvasFilterType::Brightness, "Brightness"),
        ] {
            assert_eq!(
                serde_json::to_value(filter_type).unwrap(),
                serde_json::Value::String(representation.to_owned())
            );
        }
    }

    #[test]
    fn brightness_document_and_editor_session_round_trip_preserves_filter_variants() {
        assert_eq!(CanvasFilterType::Brightness as u32, 6);
        let mut config = RuntimeEngineConfig::default();
        config.style_defaults.editor.rectangle_filter.filter_type = CanvasFilterType::Brightness;
        config.style_defaults.editor.rectangle_filter.strength = 0.75;
        config.style_defaults.editor.pen_filter.filter_type = CanvasFilterType::Brightness;
        config.style_defaults.editor.pen_filter.strength = 0.75;
        let mut engine = Engine::new(config);

        let brightness_id = engine.model.allocate_element_id();
        let mut transaction = Transaction::new("brightness filter");
        transaction.insert_filter(
            brightness_id,
            ElementMeta::default(),
            FilterData {
                filter_type: CanvasFilterType::Brightness,
                strength: 0.75,
                ..FilterData::default()
            },
        );
        engine.model.apply_transaction(transaction).unwrap();

        let bytes = engine.serialize_document_session().unwrap();
        let json: serde_json::Value = serde_json::from_slice(&bytes).unwrap();
        let serialized = json.to_string();
        assert!(serialized.matches("\"Brightness\"").count() >= 3);

        let restored = Engine::from_serialized_document_session(&bytes).unwrap();
        assert_eq!(
            restored.model.filter(brightness_id).unwrap().filter_type,
            CanvasFilterType::Brightness
        );
        assert_eq!(restored.editor.persisted(), engine.editor.persisted());
    }

    #[test]
    fn document_history_contains_only_elements_and_history() {
        let mut engine = Engine::new(RuntimeEngineConfig::default());
        let id = engine.model.peek_next_element_id();
        let mut transaction = Transaction::new("rectangle");
        let rectangle = RectangleData {
            text_element_id: None,
            stroke_rendering_style: Default::default(),
            stroke_rendering_seed: 0,
            rectangle_kind: RectangleElementKind::Rectangle,
            highlight_shape: HighlightShape::Rectangle,
            center: Point::new(24.0, 32.0),
            width: 80.0,
            height: 60.0,
            rotation: 0.0,
            fill: ColorRgba8 {
                r: 1,
                g: 2,
                b: 3,
                a: 255,
            },
            fill_style: FillStyle::Solid,
            stroke: ColorRgba8::default(),
            stroke_width: 1.0,
            stroke_style: StrokeStyle::Solid,
            corner_radii: CornerRadii::default(),
            opacity: 1.0,
        };
        transaction.insert_rectangle(id, ElementMeta::default(), rectangle);
        let redo = transaction.clone();
        engine.model.apply_transaction(transaction).unwrap();
        let snapshot = engine.editor.capture_document_sync_snapshot(&engine.model);
        let mut undo = Transaction::new("remove rectangle");
        undo.remove_element(id);
        engine
            .history
            .push_committed("rectangle", redo, undo, snapshot.clone(), snapshot);
        engine.editor.set_active_tool(ActiveTool::Shape).unwrap();
        engine.editor.select_element(&engine.model, id).unwrap();
        engine.session_config_seeded = true;

        let bytes = engine.serialize_document_history().unwrap();
        let value: serde_json::Value = serde_json::from_slice(&bytes).unwrap();
        let keys = value
            .as_object()
            .unwrap()
            .keys()
            .cloned()
            .collect::<Vec<_>>();
        assert_eq!(keys, ["document", "history", "schemaVersion"]);

        let restored = Engine::from_serialized_document_history(&bytes).unwrap();
        assert_eq!(restored.model.document(), engine.model.document());
        assert_eq!(restored.history, engine.history);
        assert_eq!(restored.editor.active_tool(), ActiveTool::Select);
        assert!(restored.editor.selected_ids().is_empty());
        assert!(!restored.session_config_seeded);

        let mut unsupported = value;
        unsupported["schemaVersion"] = serde_json::json!(999);
        assert!(
            Engine::from_serialized_document_history(&serde_json::to_vec(&unsupported).unwrap())
                .is_err()
        );
    }

    fn remove_new_watermark_fields(value: &mut serde_json::Value) {
        match value {
            serde_json::Value::Object(object) => {
                if object.contains_key("template_value") {
                    object.remove("template_value");
                    object.remove("template_application_time");
                    object.remove("bold");
                    object.remove("italic");
                    object.remove("horizontal_align");
                }
                for child in object.values_mut() {
                    remove_new_watermark_fields(child);
                }
            }
            serde_json::Value::Array(array) => {
                for child in array {
                    remove_new_watermark_fields(child);
                }
            }
            _ => {}
        }
    }

    fn remove_serial_number_type_fields(value: &mut serde_json::Value) {
        match value {
            serde_json::Value::Object(object) => {
                object.remove("type");
                for child in object.values_mut() {
                    remove_serial_number_type_fields(child);
                }
            }
            serde_json::Value::Array(array) => {
                for child in array {
                    remove_serial_number_type_fields(child);
                }
            }
            _ => {}
        }
    }

    #[test]
    fn serial_number_type_round_trips_and_legacy_payloads_default_to_outline_circle() {
        for serial_number_type in [
            SerialNumberType::OutlinedCircle,
            SerialNumberType::SolidCircle,
            SerialNumberType::OutlinedSquare,
            SerialNumberType::SolidSquare,
            SerialNumberType::Circle,
        ] {
            let mut typed_engine = Engine::new(RuntimeEngineConfig::default());
            let typed_id = typed_engine.model.peek_next_element_id();
            let mut typed_transaction = Transaction::new("typed serial number");
            typed_transaction.insert_serial_number(
                typed_id,
                ElementMeta::default(),
                SerialNumberData {
                    serial_number_type,
                    ..SerialNumberData::default()
                },
            );
            typed_engine
                .model
                .apply_transaction(typed_transaction)
                .unwrap();
            for (bytes, session_payload) in [
                (typed_engine.serialize_document_session().unwrap(), true),
                (typed_engine.serialize_document_history().unwrap(), false),
            ] {
                let restored = if session_payload {
                    Engine::from_serialized_document_session(&bytes).unwrap()
                } else {
                    Engine::from_serialized_document_history(&bytes).unwrap()
                };
                assert_eq!(
                    restored
                        .model
                        .serial_number(typed_id)
                        .unwrap()
                        .serial_number_type,
                    serial_number_type
                );
            }
        }

        let mut engine = Engine::new(RuntimeEngineConfig::default());
        let id = engine.model.peek_next_element_id();
        let mut transaction = Transaction::new("serial number");
        transaction.insert_serial_number(
            id,
            ElementMeta::default(),
            SerialNumberData {
                serial_number_type: SerialNumberType::SolidSquare,
                ..SerialNumberData::default()
            },
        );
        engine.model.apply_transaction(transaction).unwrap();

        let session = engine.serialize_document_session().unwrap();
        let history = engine.serialize_document_history().unwrap();
        assert_eq!(
            Engine::from_serialized_document_session(&session)
                .unwrap()
                .model
                .serial_number(id)
                .unwrap()
                .serial_number_type,
            SerialNumberType::SolidSquare
        );
        assert_eq!(
            Engine::from_serialized_document_history(&history)
                .unwrap()
                .model
                .serial_number(id)
                .unwrap()
                .serial_number_type,
            SerialNumberType::SolidSquare
        );

        for schema_version in 1..=4 {
            for (bytes, session_payload) in [(&session, true), (&history, false)] {
                let mut legacy: serde_json::Value = serde_json::from_slice(bytes).unwrap();
                legacy["schemaVersion"] = serde_json::json!(schema_version);
                remove_serial_number_type_fields(&mut legacy);
                let encoded = serde_json::to_vec(&legacy).unwrap();
                let restored = if session_payload {
                    Engine::from_serialized_document_session(&encoded).unwrap()
                } else {
                    Engine::from_serialized_document_history(&encoded).unwrap()
                };
                assert_eq!(
                    restored.model.serial_number(id).unwrap().serial_number_type,
                    SerialNumberType::OutlinedCircle
                );
            }
        }
    }

    #[test]
    fn watermark_templates_round_trip_and_legacy_payloads_use_plain_text() {
        let mut engine = Engine::new(RuntimeEngineConfig::default());
        let viewport = engine.create_viewport(Default::default()).unwrap();
        let expected = WatermarkConfig {
            text: "draft\n\nsecond line\n".to_owned(),
            template_value: "{text}\n{YYYY-MM-DD_HH-mm-ss}".to_owned(),
            bold: true,
            italic: true,
            horizontal_align: snow_draw_engine_document::TextHorizontalAlign::Right,
            template_application_time: Some(WatermarkTemplateApplicationTime {
                year: 2026,
                month: 9,
                day: 15,
                hour: 12,
                minute: 34,
                second: 56,
            }),
            ..WatermarkConfig::default()
        };
        engine
            .set_viewport_watermark_config(viewport, expected.clone())
            .unwrap();

        let session = engine.serialize_document_session().unwrap();
        let history = engine.serialize_document_history().unwrap();
        let session_json: serde_json::Value = serde_json::from_slice(&session).unwrap();
        let history_json: serde_json::Value = serde_json::from_slice(&history).unwrap();
        assert_eq!(
            session_json["schemaVersion"],
            DOCUMENT_SESSION_SCHEMA_VERSION
        );
        assert_eq!(
            history_json["schemaVersion"],
            DOCUMENT_HISTORY_SCHEMA_VERSION
        );
        assert_eq!(
            Engine::from_serialized_document_session(&session)
                .unwrap()
                .watermark_config(),
            &expected
        );
        assert_eq!(
            Engine::from_serialized_document_history(&history)
                .unwrap()
                .watermark_config(),
            &expected
        );

        let legacy_source = Engine::new(RuntimeEngineConfig::default());
        for schema_version in 1..=3 {
            let mut legacy_session: serde_json::Value =
                serde_json::from_slice(&legacy_source.serialize_document_session().unwrap())
                    .unwrap();
            legacy_session["schemaVersion"] = serde_json::json!(schema_version);
            remove_new_watermark_fields(&mut legacy_session);
            let restored = Engine::from_serialized_document_session(
                &serde_json::to_vec(&legacy_session).unwrap(),
            )
            .unwrap();
            assert!(restored.watermark_config().template_value.is_empty());
            assert_eq!(restored.watermark_config().template_application_time, None);
            assert!(!restored.watermark_config().bold && !restored.watermark_config().italic);
            assert_eq!(
                restored.watermark_config().horizontal_align,
                snow_draw_engine_document::TextHorizontalAlign::Center
            );
            assert_eq!(
                restored.watermark_config().resolved_text(),
                restored.watermark_config().text
            );

            let mut legacy_history: serde_json::Value =
                serde_json::from_slice(&legacy_source.serialize_document_history().unwrap())
                    .unwrap();
            legacy_history["schemaVersion"] = serde_json::json!(schema_version);
            remove_new_watermark_fields(&mut legacy_history);
            let restored = Engine::from_serialized_document_history(
                &serde_json::to_vec(&legacy_history).unwrap(),
            )
            .unwrap();
            assert!(restored.watermark_config().template_value.is_empty());
            assert_eq!(restored.watermark_config().template_application_time, None);
            assert_eq!(
                restored.watermark_config().horizontal_align,
                snow_draw_engine_document::TextHorizontalAlign::Center
            );
        }
    }

    #[test]
    fn speech_bubble_session_requires_persisted_style() {
        let mut config = RuntimeEngineConfig::default();
        config.style_defaults.editor.speech_bubble.stroke_width = 7.0;
        let source = Engine::new(config);
        let session: serde_json::Value =
            serde_json::from_slice(&source.serialize_document_session().unwrap()).unwrap();
        let history: serde_json::Value =
            serde_json::from_slice(&source.serialize_document_history().unwrap()).unwrap();
        assert_eq!(session["schemaVersion"], DOCUMENT_SESSION_SCHEMA_VERSION);
        assert_eq!(history["schemaVersion"], DOCUMENT_HISTORY_SCHEMA_VERSION);

        let restored =
            Engine::from_serialized_document_session(&serde_json::to_vec(&session).unwrap())
                .unwrap();
        let restored_session: serde_json::Value =
            serde_json::from_slice(&restored.serialize_document_session().unwrap()).unwrap();
        assert_eq!(
            restored_session["schemaVersion"],
            DOCUMENT_SESSION_SCHEMA_VERSION
        );
        assert_eq!(
            restored_session["editor"]["speechBubble"],
            session["editor"]["speechBubble"]
        );
        assert!(!restored_session["editor"]["speechBubble"].is_null());

        let mut missing_style = session;
        missing_style["editor"]
            .as_object_mut()
            .unwrap()
            .remove("speechBubble");
        assert_eq!(
            Engine::from_serialized_document_session(&serde_json::to_vec(&missing_style).unwrap())
                .unwrap_err(),
            ErrorCode::InvalidArgument
        );

        let restored =
            Engine::from_serialized_document_history(&serde_json::to_vec(&history).unwrap())
                .unwrap();
        let restored_history: serde_json::Value =
            serde_json::from_slice(&restored.serialize_document_history().unwrap()).unwrap();
        assert_eq!(
            restored_history["schemaVersion"],
            DOCUMENT_HISTORY_SCHEMA_VERSION
        );
        assert!(restored.model.paint_order().is_empty());
    }

    #[test]
    fn restoring_document_history_preserves_editor_styles_and_resets_transient_state() {
        let mut source = Engine::new(RuntimeEngineConfig::default());
        let source_viewport = source.create_viewport(Default::default()).unwrap();
        let mut source_style = source
            .viewport_rectangle_shape_style(source_viewport)
            .unwrap();
        source_style.stroke_width = 13.0;
        source
            .set_viewport_rectangle_shape_style(source_viewport, source_style)
            .unwrap();
        let history = source.serialize_document_history().unwrap();

        let mut target = Engine::new(RuntimeEngineConfig::default());
        let target_viewport = target.create_viewport(Default::default()).unwrap();
        let mut shared_style = target
            .viewport_rectangle_shape_style(target_viewport)
            .unwrap();
        shared_style.stroke_width = 7.0;
        target
            .set_viewport_rectangle_shape_style(target_viewport, shared_style)
            .unwrap();
        target
            .set_viewport_active_tool(target_viewport, ActiveTool::Shape)
            .unwrap();

        target
            .restore_document_history_preserving_editor_styles(&history)
            .unwrap();

        assert_eq!(
            target
                .viewport_rectangle_shape_style(target_viewport)
                .unwrap(),
            shared_style
        );
        assert_eq!(
            target.viewport_active_tool(target_viewport).unwrap(),
            ActiveTool::Select
        );
    }
}
