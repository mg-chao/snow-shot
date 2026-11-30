use super::*;
use snow_draw_engine_document::DocumentRevision;

#[derive(Debug)]
pub(crate) struct StylePreview {
    pub(super) owner: ViewportId,
    revision: DocumentRevision,
    tool: ActiveTool,
    selection: Vec<ElementId>,
    viewports: BTreeSet<ViewportId>,
    pub(super) model: DocumentModel,
    pub(super) editor: EditorSession,
    pub(super) scene_cache: DocumentSceneCache,
    history: HistoryStore,
    layout_origin: Option<SpeechBubbleLayoutOrigin>,
}

impl StylePreview {
    fn new(engine: &Engine, owner: ViewportId) -> Self {
        let model = engine.model.clone();
        let mut scene_cache = DocumentSceneCache::new();
        scene_cache.sync(&model, None);
        Self {
            owner,
            revision: model.document_revision(),
            tool: engine.editor.active_tool(),
            selection: engine.editor.selected_ids(),
            viewports: engine.all_viewport_ids().into_iter().collect(),
            model,
            editor: engine.editor.clone(),
            scene_cache,
            history: HistoryStore::default(),
            layout_origin: None,
        }
    }

    fn matches(&self, engine: &Engine) -> bool {
        self.revision == engine.model.document_revision()
            && self.tool == engine.editor.active_tool()
            && self.selection == engine.editor.selected_ids()
            && engine.viewports.contains_key(&self.owner)
    }

    fn swap_into(&mut self, engine: &mut Engine) {
        std::mem::swap(&mut self.model, &mut engine.model);
        std::mem::swap(&mut self.editor, &mut engine.editor);
        std::mem::swap(&mut self.scene_cache, &mut engine.scene_cache);
        std::mem::swap(&mut self.history, &mut engine.history);
        std::mem::swap(
            &mut self.layout_origin,
            &mut engine.speech_bubble_layout_origin,
        );
    }
}

impl Engine {
    /// Route one synchronous presentation update (including host text metrics)
    /// through an isolated working document. Undo its previous sample first so
    /// resizes, dependent labels, and mixed styles always use the original data.
    pub fn begin_style_preview_frame(&mut self, id: ViewportId) -> Result<(), ErrorCode> {
        self.ensure_viewport(id)?;
        if self.in_style_preview_frame || self.presentation_update_depth == 0 {
            return Err(ErrorCode::InvalidState);
        }
        if self
            .style_preview
            .as_ref()
            .is_some_and(|preview| preview.owner != id || !preview.matches(self))
        {
            return Err(ErrorCode::InvalidState);
        }
        let mut preview = self
            .style_preview
            .take()
            .unwrap_or_else(|| StylePreview::new(self, id));
        loop {
            let change = match preview.history.undo(&mut preview.model) {
                Ok(Some(change)) => change,
                Ok(None) => break,
                Err(error) => {
                    self.style_preview = Some(preview);
                    return Err(error);
                }
            };
            let delta = &change.apply_result.changes;
            preview.scene_cache.sync(&preview.model, Some(delta));
            for slot in self.viewports.values_mut() {
                if let Some(retained) = &mut slot.retained {
                    retained.get_mut().document_changed(delta);
                }
            }
        }
        preview.history = HistoryStore::default();
        preview.layout_origin = None;
        preview.editor = self.editor.clone();
        self.pending_viewports.extend(
            preview
                .viewports
                .iter()
                .copied()
                .filter(|id| self.viewports.contains_key(id)),
        );
        preview.swap_into(self);
        self.style_preview = Some(preview);
        self.in_style_preview_frame = true;
        Ok(())
    }

    /// Return to the committed document before publishing changes to Qt clients.
    pub fn end_style_preview_frame(&mut self) -> Result<(), ErrorCode> {
        if !self.in_style_preview_frame {
            return Err(ErrorCode::InvalidState);
        }
        let mut preview = self.style_preview.take().ok_or(ErrorCode::InvalidState)?;
        preview.swap_into(self);
        self.style_preview = Some(preview);
        self.in_style_preview_frame = false;
        Ok(())
    }

    pub fn clear_style_preview(
        &mut self,
        id: ViewportId,
    ) -> Result<(bool, MutationResult), ErrorCode> {
        if self.in_style_preview_frame {
            return Err(ErrorCode::InvalidState);
        }
        let Some(preview) = self.style_preview.as_ref() else {
            return Ok((false, MutationResult::default()));
        };
        if preview.owner != id {
            return Err(ErrorCode::InvalidState);
        }
        let current = preview.matches(self);
        self.style_preview = None;
        self.invalidate_retained_viewports();
        Ok((current, self.refresh_all_viewports()?))
    }

    pub(super) fn displayed_style_preview(&self, id: ViewportId) -> Option<&StylePreview> {
        self.style_preview.as_ref().filter(|preview| {
            !self.in_style_preview_frame && preview.viewports.contains(&id) && preview.matches(self)
        })
    }
}

#[cfg(test)]
mod tests {
    use snow_draw_engine_display::SceneDisplayItem;
    use snow_draw_engine_editor::{SHAPE_STYLE_PROPERTY_STROKE_WIDTH, ShapeKind};

    use super::*;

    #[test]
    fn style_preview_isolated_from_document_and_history() {
        let mut engine = Engine::default();
        let viewport = engine.create_viewport(Default::default()).unwrap();
        let retained = engine.create_retained_viewport(Default::default()).unwrap();
        for view in [viewport, retained] {
            engine.set_viewport_surface_size(view, 200, 120).unwrap();
            engine
                .set_viewport_camera(
                    view,
                    Camera {
                        center: Point::new(100.0, 60.0),
                        zoom: 1.0,
                    },
                )
                .unwrap();
        }
        engine.apply_annotation_json(br#"{"version":1,"operations":[{"type":"rectangle","bounds":[30,30,80,50],"style":{"stroke_width":3}}]}"#).unwrap();
        engine
            .select_element_with_viewport_changes(viewport, engine.model.paint_order()[0])
            .unwrap();
        let before = engine.serialize_document_session().unwrap();
        let revision = engine.model.document_revision();
        let mut style = engine
            .viewport_style_toolbar_state(viewport)
            .unwrap()
            .shape_style;
        for width in [12.0, 28.0] {
            style.stroke_width = width;
            engine.begin_presentation_update().unwrap();
            engine.begin_style_preview_frame(viewport).unwrap();
            engine
                .set_viewport_shape_style_patch(
                    viewport,
                    ShapeStylePatch {
                        kind: ShapeKind::Rectangle,
                        style,
                        properties: SHAPE_STYLE_PROPERTY_STROKE_WIDTH,
                    },
                )
                .unwrap();
            let changed = engine.end_presentation_update().unwrap();
            engine.end_style_preview_frame().unwrap();
            assert!(changed.changed_viewports.contains(&viewport));
            assert_eq!(engine.model.document_revision(), revision);
            assert_eq!(engine.serialize_document_session().unwrap(), before);
            let patch = engine.acquire_patch(viewport, None).unwrap();
            assert!(patch.scene.ops.iter().flat_map(|op| &op.insert_items).any(
                |item| matches!(item, SceneDisplayItem::Rectangle(rect) if rect.stroke_width == width)
            ));
            let retained = engine.acquire_retained_scene_delta(retained, None).unwrap();
            assert!(retained.upserts.iter().any(
                |node| matches!(node.item.as_ref(), SceneDisplayItem::Rectangle(rect) if rect.stroke_width == width)
            ));
        }
        assert!(engine.clear_style_preview(viewport).unwrap().0);
        assert_eq!(engine.serialize_document_session().unwrap(), before);
        let patch = engine.acquire_patch(viewport, None).unwrap();
        assert!(patch.scene.ops.iter().flat_map(|op| &op.insert_items).any(
            |item| matches!(item, SceneDisplayItem::Rectangle(rect) if rect.stroke_width == 3.0)
        ));
    }

    #[test]
    fn style_preview_reports_a_stale_tool_target() {
        let mut engine = Engine::default();
        let viewport = engine.create_viewport(Default::default()).unwrap();
        engine.begin_presentation_update().unwrap();
        engine.begin_style_preview_frame(viewport).unwrap();
        engine.end_presentation_update().unwrap();
        engine.end_style_preview_frame().unwrap();
        engine
            .set_viewport_active_tool(viewport, ActiveTool::Text)
            .unwrap();
        assert!(!engine.clear_style_preview(viewport).unwrap().0);
    }
}
