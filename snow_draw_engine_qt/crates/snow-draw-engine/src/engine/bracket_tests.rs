use super::*;
use crate::SceneDisplayItem;
use snow_draw_engine_document::ElementKind;
use snow_draw_engine_interaction::{
    Modifiers, PointerButton, PointerButtons, PointerDevice, PointerEvent, PointerEventType,
};
fn setup() -> (Engine, ViewportId) {
    let mut engine = Engine::default();
    let viewport = engine.create_viewport(ViewportConfig::default()).unwrap();
    engine
        .set_viewport_surface_size(viewport, 800, 600)
        .unwrap();
    engine
        .set_viewport_active_tool(viewport, ActiveTool::Bracket)
        .unwrap();
    engine
        .set_viewport_snap_config(
            viewport,
            SnapConfig {
                enabled: false,
                ..Default::default()
            },
        )
        .unwrap();
    (engine, viewport)
}
fn pointer(engine: &mut Engine, viewport: ViewportId, kind: PointerEventType, point: Point<f64>) {
    pointer_modified(engine, viewport, kind, point, Modifiers::default());
}
fn pointer_modified(
    engine: &mut Engine,
    viewport: ViewportId,
    kind: PointerEventType,
    point: Point<f64>,
    modifiers: Modifiers,
) {
    engine
        .process_input(
            viewport,
            InputEvent::Pointer(PointerEvent {
                pressure: None,
                timestamp_ms: 0,
                pointer_id: 1,
                event_type: kind,
                device: PointerDevice::Mouse,
                position: Point::new(point.x + 400.0, point.y + 300.0),
                button: matches!(
                    kind,
                    PointerEventType::Down | PointerEventType::Up | PointerEventType::DoubleClick
                )
                .then_some(PointerButton::Primary),
                buttons: if matches!(kind, PointerEventType::Down | PointerEventType::DoubleClick) {
                    PointerButtons(PointerButtons::PRIMARY)
                } else {
                    PointerButtons::default()
                },
                modifiers,
            }),
        )
        .unwrap();
}
fn click(engine: &mut Engine, viewport: ViewportId, point: Point<f64>) {
    pointer(engine, viewport, PointerEventType::Down, point);
    pointer(engine, viewport, PointerEventType::Up, point);
}

fn create(engine: &mut Engine, view: ViewportId) -> ElementId {
    pointer(
        engine,
        view,
        PointerEventType::Down,
        Point::new(-100., -100.),
    );
    pointer(engine, view, PointerEventType::Move, Point::new(-20., 100.));
    pointer(engine, view, PointerEventType::Up, Point::new(-20., 100.));
    engine.model.paint_order()[0]
}
#[test]
fn bracket_drag_creates_one_element_three_handles_and_one_history_step() {
    let (mut e, v) = setup();
    let id = create(&mut e, v);
    assert_eq!(e.model.paint_order().len(), 1);
    let a = e.model.arrow(id).unwrap();
    assert_eq!(a.element_kind(), ElementKind::Bracket);
    assert_eq!(
        a.global_points(),
        vec![
            Point::new(-100., -100.),
            Point::new(-20., 0.),
            Point::new(-100., 100.)
        ]
    );
    e.select_element_with_viewport_changes(v, id).unwrap();
    let p = e
        .editor
        .presentation_state(&e.model, &e.viewport_slot(v).unwrap().view);
    assert_eq!(p.arrow_handles.len(), 3);
    assert!(!snow_draw_engine_editor::selection_box_visible_for_members(
        &p.selection_elements,
        &p.selection_arrows
    ));
    e.undo().unwrap();
    assert!(e.model.paint_order().is_empty() && !e.history_state().can_undo);
    e.redo().unwrap();
    assert!(e.model.arrow(id).unwrap().is_bracket());
}
#[test]
fn bracket_each_control_drag_is_independent_cancelable_and_one_history_step() {
    for (start, indices) in [
        (Point::new(-100., -100.), vec![0]),
        (Point::new(-20., 0.), vec![1]),
        (Point::new(-100., 100.), vec![2]),
        (Point::new(-100., 0.), vec![0, 2]),
        (Point::new(-60., -50.), vec![0, 1, 2]),
    ] {
        let (mut e, v) = setup();
        let id = create(&mut e, v);
        e.set_viewport_active_tool(v, ActiveTool::Select).unwrap();
        e.select_element_with_viewport_changes(v, id).unwrap();
        let original = e.model.arrow(id).unwrap().clone();
        let end = Point::new(start.x + 17., start.y + 23.);
        pointer(&mut e, v, PointerEventType::Down, start);
        pointer(&mut e, v, PointerEventType::Move, end);
        assert_eq!(e.model.arrow(id).unwrap(), &original);
        e.process_input(v, InputEvent::FocusLost).unwrap();
        assert_eq!(e.model.arrow(id).unwrap(), &original);
        pointer(&mut e, v, PointerEventType::Down, start);
        pointer(&mut e, v, PointerEventType::Move, end);
        pointer(&mut e, v, PointerEventType::Up, end);
        let changed = e.model.arrow(id).unwrap().clone();
        for (i, p) in changed.global_points().iter().enumerate() {
            let old = original.global_points()[i];
            let delta = if indices.contains(&i) {
                Point::new(17., 23.)
            } else {
                Point::new(0., 0.)
            };
            assert!(
                (p.x - old.x - delta.x).abs() < 1e-8 && (p.y - old.y - delta.y).abs() < 1e-8,
                "control {indices:?}: {i} {p:?}"
            );
        }
        let mut restored = Engine::from_serialized_document_session_with_config(
            &e.serialize_document_session().unwrap(),
            EngineConfig::default(),
        )
        .unwrap();
        restored.undo().unwrap();
        assert_eq!(restored.model.arrow(id).unwrap(), &original);
        restored.redo().unwrap();
        assert_eq!(restored.model.arrow(id).unwrap(), &changed);
        restored.undo().unwrap();
        restored.undo().unwrap();
        assert!(restored.model.paint_order().is_empty() && !restored.history_state().can_undo);
    }
}
#[test]
fn bracket_collapsed_creations_and_clicks_do_not_add_history() {
    let (mut e, v) = setup();
    click(&mut e, v, Point::new(0., 0.));
    assert!(e.model.paint_order().is_empty());
    let id = create(&mut e, v);
    let original = e.model.arrow(id).unwrap().clone();
    for p in [
        Point::new(-100., -100.),
        Point::new(-20., 0.),
        Point::new(-100., 0.),
    ] {
        click(&mut e, v, p);
        assert_eq!(e.model.arrow(id).unwrap(), &original);
    }
    e.undo().unwrap();
    assert!(!e.history_state().can_undo);
}

#[test]
fn bracket_edits_retain_unrelated_geometry_and_skip_unchanged_updates() {
    let (mut e, v) = setup();
    let id = create(&mut e, v);
    e.apply_annotation_json(br#"{"version":1,"operations":[{"type":"bracket","points":[[200,-100],[280,0],[200,100]]}]}"#).unwrap();
    let unrelated = e.model.paint_order()[1];
    e.select_element_with_viewport_changes(v, id).unwrap();
    let SceneDisplayItem::Arrow(cached) = e.scene_cache.entry(unrelated).unwrap() else {
        panic!("cached bracket")
    };
    let geometry = cached.geometry.clone();
    pointer(&mut e, v, PointerEventType::Down, Point::new(-20., 0.));
    for point in [Point::new(20., 10.), Point::new(-100., 250.)] {
        let cursor = e.viewport_slot(v).unwrap().composer.current_cursor();
        pointer(&mut e, v, PointerEventType::Move, point);
        let patch = e.acquire_patch(v, Some(cursor)).unwrap();
        assert_eq!(patch.path_geometry_ops.len(), 1);
        assert_eq!(patch.path_geometry_ops[0].id.index, id.index);
        let SceneDisplayItem::Arrow(cached) = e.scene_cache.entry(unrelated).unwrap() else {
            panic!("cached bracket")
        };
        assert!(std::sync::Arc::ptr_eq(&geometry, &cached.geometry));
        let cursor = e.viewport_slot(v).unwrap().composer.current_cursor();
        pointer(&mut e, v, PointerEventType::Move, point);
        let patch = e.acquire_patch(v, Some(cursor)).unwrap();
        assert!(patch.path_geometry_ops.is_empty() && patch.scene.ops.is_empty());
    }
}

#[test]
fn bracket_coincident_endpoint_keeps_last_preview_and_crossing_keeps_handle_identity() {
    let (mut e, v) = setup();
    let id = create(&mut e, v);
    e.select_element_with_viewport_changes(v, id).unwrap();
    pointer(&mut e, v, PointerEventType::Down, Point::new(-100., -100.));
    pointer(&mut e, v, PointerEventType::Move, Point::new(-100., 80.));
    pointer(&mut e, v, PointerEventType::Move, Point::new(-100., 100.));
    pointer(&mut e, v, PointerEventType::Up, Point::new(-100., 100.));
    assert_eq!(
        e.model.arrow(id).unwrap().global_points()[0],
        Point::new(-100., 80.)
    );
    pointer(&mut e, v, PointerEventType::Down, Point::new(-100., 80.));
    pointer(&mut e, v, PointerEventType::Move, Point::new(-100., 150.));
    pointer(&mut e, v, PointerEventType::Up, Point::new(-100., 150.));
    let points = e.model.arrow(id).unwrap().global_points();
    assert_eq!(points[0], Point::new(-100., 150.));
    assert_eq!(points[2], Point::new(-100., 100.));
}

#[test]
fn bracket_copy_duplicate_delete_and_session_preserve_three_point_geometry() {
    let (mut e, v) = setup();
    let id = create(&mut e, v);
    e.select_element_with_viewport_changes(v, id).unwrap();
    let template = e.serialize_selected_draw_template().unwrap();
    e.duplicate_selected_with_viewport_changes(v, Point::new(0., 300.))
        .unwrap();
    let duplicate = e.selected_ids()[0];
    let original = e.model.arrow(id).unwrap();
    let copied = e.model.arrow(duplicate).unwrap();
    assert!(copied.is_bracket() && copied.text_element_id.is_none());
    for (a, b) in original
        .global_points()
        .into_iter()
        .zip(copied.global_points())
    {
        assert_eq!(b, Point::new(a.x, a.y + 300.));
    }
    e.insert_draw_template_with_viewport_changes(v, &template, Point::new(300., 0.))
        .unwrap();
    let inserted = e.selected_ids()[0];
    assert!(e.model.arrow(inserted).unwrap().is_bracket());
    assert_eq!(e.model.paint_order().len(), 3);
    let mut restored = Engine::from_serialized_document_session_with_config(
        &e.serialize_document_session().unwrap(),
        EngineConfig::default(),
    )
    .unwrap();
    assert_eq!(restored.model.document(), e.model.document());
    let view = restored.create_viewport(ViewportConfig::default()).unwrap();
    restored
        .select_element_with_viewport_changes(view, inserted)
        .unwrap();
    restored
        .delete_selected_with_viewport_changes(view)
        .unwrap();
    assert_eq!(restored.model.paint_order().len(), 2);
    restored.undo().unwrap();
    assert_eq!(restored.model.paint_order().len(), 3);
    restored.redo().unwrap();
    assert_eq!(restored.model.paint_order().len(), 2);
}

#[test]
fn bracket_creation_mirrors_in_all_drag_directions_and_cancels_without_history() {
    for end in [
        Point::new(80., 200.),
        Point::new(-80., 200.),
        Point::new(80., -200.),
        Point::new(-80., -200.),
    ] {
        let (mut e, v) = setup();
        pointer(&mut e, v, PointerEventType::Down, Point::new(0., 0.));
        pointer(&mut e, v, PointerEventType::Move, end);
        e.process_input(v, InputEvent::FocusLost).unwrap();
        assert!(e.model.paint_order().is_empty() && !e.history_state().can_undo);
        pointer(&mut e, v, PointerEventType::Down, Point::new(0., 0.));
        pointer(&mut e, v, PointerEventType::Move, end);
        pointer(&mut e, v, PointerEventType::Up, end);
        let a = e.model.arrow(e.model.paint_order()[0]).unwrap();
        assert_eq!(
            a.global_points(),
            vec![
                Point::new(0., 0_f64.min(end.y)),
                Point::new(end.x, end.y / 2.),
                Point::new(0., 0_f64.max(end.y))
            ]
        );
    }
}
#[test]
fn bracket_invalid_annotation_transactions_leave_document_and_history_unchanged() {
    let (mut e, _) = setup();
    for operation in [
        serde_json::json!({"type":"bracket","points":[[0,0],[80,100],[0,0]]}),
        serde_json::json!({"type":"bracket","points":[[0,0],[80,100]]}),
        serde_json::json!({"type":"bracket","points":[[0,0],[80,100],[0,200]],"style":{"stroke_width":73}}),
        serde_json::json!({"type":"bracket","points":[[0,0],[80,100],[0,200]],"style":{"unit":"degrees"}}),
    ] {
        let input=serde_json::to_vec(&serde_json::json!({"version":1,"operations":[{"type":"bracket","points":[[0,0],[80,100],[0,200]]},operation]})).unwrap();
        assert!(e.apply_annotation_json(&input).is_err());
        assert!(e.model.paint_order().is_empty() && !e.history_state().can_undo);
    }
}

#[test]
fn bracket_opacity_tracks_primary_mixed_selection_history_and_session_restore() {
    let (mut engine, viewport) = setup();
    engine
        .apply_annotation_json(br#"{"version":1,"operations":[{"type":"bracket","points":[[0,0],[80,100],[0,200]],"style":{"stroke":[20,70,190,128]}},{"type":"bracket","points":[[200,0],[280,100],[200,200]],"style":{"stroke_width":4}}]}"#)
        .unwrap();
    let ids = engine.model.paint_order().to_vec();
    engine
        .set_viewport_active_tool(viewport, ActiveTool::Select)
        .unwrap();
    engine
        .select_element_with_viewport_changes(viewport, ids[0])
        .unwrap();
    engine
        .set_selected_opacity_with_viewport_changes(viewport, 0.25)
        .unwrap();
    let state = engine.viewport_style_toolbar_state(viewport).unwrap();
    assert_eq!(state.source, crate::StyleToolbarSource::SelectedBracket);
    assert_eq!(state.shape_style.opacity, 0.25);
    assert_eq!(state.shape_style_mixed, 0);
    assert_eq!(engine.model.arrow(ids[0]).unwrap().stroke.a, 128);

    let selection = serde_json::from_value(serde_json::json!({
        "selectedIds": ids,
        "primaryId": ids[1],
    }))
    .unwrap();
    engine
        .editor
        .restore_history_selection(&engine.model, &selection);
    engine.refresh_all_viewports().unwrap();
    let state = engine.viewport_style_toolbar_state(viewport).unwrap();
    assert_eq!(state.shape_style.opacity, 1.0);
    assert_eq!(
        state.shape_style_mixed,
        snow_draw_engine_editor::SHAPE_STYLE_MIXED_OPACITY
    );
    assert_ne!(state.bracket_style_mixed, 0);

    engine
        .set_selected_opacity_with_viewport_changes(viewport, 0.5)
        .unwrap();
    let state = engine.viewport_style_toolbar_state(viewport).unwrap();
    assert_eq!(state.shape_style.opacity, 0.5);
    assert_eq!(state.shape_style_mixed, 0);
    for id in &ids {
        let arrow = engine.model.arrow(*id).unwrap();
        assert_eq!(arrow.opacity, 0.5);
        assert!(arrow.text_element_id.is_none());
    }
    engine.undo_with_viewport_changes().unwrap();
    let state = engine.viewport_style_toolbar_state(viewport).unwrap();
    assert_eq!(state.shape_style.opacity, 1.0);
    assert_eq!(
        state.shape_style_mixed,
        snow_draw_engine_editor::SHAPE_STYLE_MIXED_OPACITY
    );
    engine.redo_with_viewport_changes().unwrap();
    engine
        .clear_selection_with_viewport_changes(viewport)
        .unwrap();
    engine
        .select_element_with_viewport_changes(viewport, ids[0])
        .unwrap();
    assert_eq!(
        engine
            .viewport_style_toolbar_state(viewport)
            .unwrap()
            .shape_style
            .opacity,
        0.5
    );
    let mut restored = Engine::from_serialized_document_session_with_config(
        &engine.serialize_document_session().unwrap(),
        EngineConfig::default(),
    )
    .unwrap();
    let viewport = restored.create_viewport(ViewportConfig::default()).unwrap();
    restored
        .select_element_with_viewport_changes(viewport, ids[0])
        .unwrap();
    assert_eq!(
        restored
            .viewport_style_toolbar_state(viewport)
            .unwrap()
            .shape_style
            .opacity,
        0.5
    );
}

fn set_symbol_type(engine: &mut Engine, view: ViewportId, symbol_type: crate::SymbolType) {
    engine
        .set_viewport_bracket_style_patch(
            view,
            crate::BracketStyle {
                symbol_type,
                ..Default::default()
            },
            crate::BRACKET_STYLE_PROPERTY_TYPE,
        )
        .unwrap();
}

fn geometric_bounds(
    arrow: &snow_draw_engine_document::ArrowData,
) -> snow_draw_engine_core::DrawRect {
    snow_draw_engine_document::ElementData::Arrow(arrow.clone()).state_rect()
}

fn bottom_right_resize_handle(engine: &Engine, view: ViewportId) -> Point<f64> {
    engine
        .acquire_patch(view, None)
        .unwrap()
        .overlay
        .ops
        .iter()
        .flat_map(|op| &op.insert_items)
        .filter_map(|item| match item {
            crate::OverlayDisplayItem::Rectangle(rect)
                if rect.kind == crate::UiShapeKind::SelectionResizeHandle =>
            {
                Some(Point::new(rect.center_x, rect.center_y))
            }
            _ => None,
        })
        .max_by(|a, b| (a.x + a.y).total_cmp(&(b.x + b.y)))
        .expect("selection resize handle")
}

#[test]
fn symbol_conversion_during_a_handle_drag_survives_release() {
    let (mut engine, view) = setup();
    let id = create(&mut engine, view);
    engine
        .select_element_with_viewport_changes(view, id)
        .unwrap();
    for next in [crate::SymbolType::CheckMark, crate::SymbolType::Cross] {
        let original = engine.model.arrow(id).unwrap().clone();
        let handle = if original.is_bracket() {
            original.global_points()[1]
        } else {
            bottom_right_resize_handle(&engine, view)
        };
        let end = Point::new(handle.x + 20., handle.y + 12.);
        pointer(&mut engine, view, PointerEventType::Down, handle);
        pointer(&mut engine, view, PointerEventType::Move, end);
        assert!(engine.has_pointer_capture());
        set_symbol_type(&mut engine, view, next);
        assert!(!engine.has_pointer_capture());
        pointer(&mut engine, view, PointerEventType::Up, end);
        let expected = snow_draw_engine_document::converted_symbol(&original, next).unwrap();
        assert_eq!(engine.model.arrow(id).unwrap(), &expected);
        engine.undo().unwrap();
        assert_eq!(engine.model.arrow(id).unwrap(), &original);
        engine.redo().unwrap();
        assert_eq!(engine.model.arrow(id).unwrap(), &expected);
    }
}

#[test]
fn symbol_width_change_during_move_survives_release_and_undo() {
    let (mut engine, view) = setup();
    engine
        .apply_annotation_json(
            br#"{"version":1,"operations":[{"type":"cross","center":[0,0],"width":80}]}"#,
        )
        .unwrap();
    let id = engine.model.paint_order()[0];
    engine
        .select_element_with_viewport_changes(view, id)
        .unwrap();
    let original = engine.model.arrow(id).unwrap().clone();
    let end = Point::new(30., 20.);
    pointer(&mut engine, view, PointerEventType::Down, Point::default());
    pointer(&mut engine, view, PointerEventType::Move, end);
    assert!(engine.has_pointer_capture());
    engine
        .set_viewport_bracket_style_patch(
            view,
            crate::BracketStyle {
                symbol_width: 81.,
                ..Default::default()
            },
            crate::BRACKET_STYLE_PROPERTY_WIDTH,
        )
        .unwrap();
    assert!(!engine.has_pointer_capture());
    pointer(&mut engine, view, PointerEventType::Up, end);
    let expected = original.with_symbol_width(81.).unwrap();
    assert_eq!(engine.model.arrow(id).unwrap(), &expected);
    engine.undo().unwrap();
    assert_eq!(engine.model.arrow(id).unwrap(), &original);
}

#[test]
fn symbol_press_commits_the_preview_once_and_ignores_held_motion() {
    for kind in [crate::SymbolType::CheckMark, crate::SymbolType::Cross] {
        let (mut engine, view) = setup();
        set_symbol_type(&mut engine, view, kind);
        let press = Point::new(8., 35.);
        let view_point = Point::new(408., 335.);
        let preview = engine
            .viewport_symbol_cursor_preview(view, view_point, Modifiers::default())
            .unwrap()
            .unwrap();
        let mark = preview.mark.unwrap();
        let bounds = geometric_bounds(&mark);
        assert_eq!(bounds.center(), press);
        assert_eq!(bounds.width(), 24.);
        assert_eq!(bounds.height(), 24. / kind.aspect_ratio().unwrap());
        assert!(engine.model.paint_order().is_empty());
        pointer(&mut engine, view, PointerEventType::Down, press);
        let id = engine.model.paint_order()[0];
        assert_eq!(engine.model.arrow(id).unwrap(), &mark);
        assert!(engine.has_pointer_capture());
        for event in [
            PointerEventType::Move,
            PointerEventType::Move,
            PointerEventType::Up,
        ] {
            pointer(&mut engine, view, event, Point::new(120., -90.));
            assert_eq!(engine.model.paint_order(), &[id]);
            assert_eq!(engine.model.arrow(id).unwrap(), &mark);
        }
        assert!(!engine.has_pointer_capture());
        let second = Point::new(-80., 35.);
        pointer(&mut engine, view, PointerEventType::DoubleClick, second);
        pointer(&mut engine, view, PointerEventType::Up, second);
        assert_eq!(engine.model.paint_order().len(), 2);
        engine.undo().unwrap();
        assert_eq!(engine.model.paint_order(), &[id]);
        engine.undo().unwrap();
        assert!(engine.model.paint_order().is_empty());
        engine.redo().unwrap();
        assert_eq!(engine.model.arrow(id).unwrap(), &mark);
    }
}

#[test]
fn symbol_selection_resizes_uniformly_and_mixed_type_change_undoes_atomically() {
    use crate::SymbolType;
    for group in [false, true] {
        let (mut engine, view) = setup();
        engine.apply_annotation_json(br#"{"version":1,"operations":[{"type":"check_mark","center":[0,0],"width":80},{"type":"cross","center":[140,40],"width":60}]}"#).unwrap();
        let ids = engine.model.paint_order().to_vec();
        let selected = if group { &ids[..] } else { &ids[..1] };
        let selection =
            serde_json::from_value(serde_json::json!({"selectedIds":selected,"primaryId":ids[0]}))
                .unwrap();
        engine
            .editor
            .restore_history_selection(&engine.model, &selection);
        engine.refresh_all_viewports().unwrap();
        let handle = bottom_right_resize_handle(&engine, view);
        let end = Point::new(handle.x + 90., handle.y + 8.);
        pointer(&mut engine, view, PointerEventType::Down, handle);
        pointer(&mut engine, view, PointerEventType::Move, end);
        pointer(&mut engine, view, PointerEventType::Up, end);
        let check = geometric_bounds(engine.model.arrow(ids[0]).unwrap());
        assert!(check.width() > 80.0 && (check.width() / check.height() - 4.0 / 3.0).abs() < 1e-8);
        let cross = geometric_bounds(engine.model.arrow(ids[1]).unwrap());
        assert!((cross.width() - cross.height()).abs() < 1e-8);
        if group {
            assert!((cross.width() / 60.0 - check.width() / 80.0).abs() < 1e-8);
            assert_eq!(
                engine
                    .viewport_style_toolbar_state(view)
                    .unwrap()
                    .bracket_style_mixed,
                crate::BRACKET_STYLE_PROPERTY_TYPE | crate::BRACKET_STYLE_PROPERTY_WIDTH
            );
            let original = engine.document_checkpoint().unwrap();
            set_symbol_type(&mut engine, view, SymbolType::Bracket);
            assert!(
                ids.iter()
                    .all(|id| engine.model.arrow(*id).unwrap().is_bracket())
            );
            engine.undo().unwrap();
            assert_eq!(engine.document_checkpoint().unwrap(), original);
        }
        let before_resize = engine.document_checkpoint().unwrap();
        let handle = bottom_right_resize_handle(&engine, view);
        let bounds = engine
            .editor
            .presentation_state(&engine.model, &engine.viewport_slot(view).unwrap().view)
            .selection_bounds
            .unwrap();
        let at_anchor = Point::new(handle.x - bounds.width, handle.y - bounds.height);
        pointer(&mut engine, view, PointerEventType::Down, handle);
        pointer(&mut engine, view, PointerEventType::Move, at_anchor);
        pointer(&mut engine, view, PointerEventType::Up, at_anchor);
        let small_check = geometric_bounds(engine.model.arrow(ids[0]).unwrap());
        assert!(small_check.height() >= 1.0 - 1e-8 && small_check.width() < check.width());
        let small_cross = geometric_bounds(engine.model.arrow(ids[1]).unwrap());
        if group {
            assert!(small_cross.width() >= 1.0 - 1e-8);
            assert!(
                (small_cross.width() / cross.width() - small_check.width() / check.width()).abs()
                    < 1e-8
            );
        } else {
            assert_eq!(small_cross, cross);
        }
        engine.undo().unwrap();
        assert_eq!(engine.document_checkpoint().unwrap(), before_resize);
    }
}

#[test]
fn symbol_resize_handles_mirror_the_strokes_across_the_anchor() {
    use snow_draw_engine_document::{SymbolType, mark_segments};

    for kind in [SymbolType::CheckMark, SymbolType::Cross] {
        let (mut engine, view) = setup();
        let width = 80.0;
        let height = width / kind.aspect_ratio().unwrap();
        engine
            .set_viewport_bracket_style_patch(
                view,
                crate::BracketStyle {
                    symbol_type: kind,
                    symbol_width: width,
                    ..Default::default()
                },
                crate::BRACKET_STYLE_PROPERTY_TYPE | crate::BRACKET_STYLE_PROPERTY_WIDTH,
            )
            .unwrap();
        click(&mut engine, view, Point::new(0., 0.));
        let id = engine.model.paint_order()[0];
        engine
            .select_element_with_viewport_changes(view, id)
            .unwrap();
        let original = engine.model.arrow(id).unwrap().clone();
        let corner = bottom_right_resize_handle(&engine, view);

        for (flip_x, flip_y, centered) in [
            (true, false, false),
            (false, true, false),
            (true, true, false),
            (false, true, true),
        ] {
            let modifiers = Modifiers {
                alt: centered,
                ..Default::default()
            };
            let handle = Point::new(
                if flip_x { corner.x } else { 0.0 },
                if flip_y { corner.y } else { 0.0 },
            );
            let anchor = Point::new(
                if flip_x && !centered {
                    -width / 2.0
                } else {
                    0.0
                },
                if flip_y && !centered {
                    -height / 2.0
                } else {
                    0.0
                },
            );
            let factor = if centered { 1.0 } else { 2.0 };
            let end = Point::new(
                handle.x - if flip_x { width * factor } else { 0.0 },
                handle.y - if flip_y { height * factor } else { 0.0 },
            );
            pointer_modified(&mut engine, view, PointerEventType::Down, handle, modifiers);
            pointer_modified(
                &mut engine,
                view,
                PointerEventType::Move,
                Point::new(
                    f64::midpoint(handle.x, end.x),
                    f64::midpoint(handle.y, end.y),
                ),
                modifiers,
            );
            pointer_modified(&mut engine, view, PointerEventType::Move, end, modifiers);
            let preview = engine
                .editor
                .presentation_state(&engine.model, &engine.viewport_slot(view).unwrap().view)
                .selection_arrows[0]
                .arrow
                .clone();
            pointer_modified(&mut engine, view, PointerEventType::Up, end, modifiers);
            assert_eq!(engine.model.arrow(id).unwrap(), &preview);
            for (before, after) in mark_segments(&original)
                .unwrap()
                .into_iter()
                .flatten()
                .zip(mark_segments(&preview).unwrap().into_iter().flatten())
            {
                let expected_x = if flip_x {
                    2.0 * anchor.x - before.x
                } else {
                    before.x
                };
                let expected_y = if flip_y {
                    2.0 * anchor.y - before.y
                } else {
                    before.y
                };
                assert!(
                    (after.x - expected_x).abs() < 1e-8 && (after.y - expected_y).abs() < 1e-8,
                    "{kind:?}, flip_x={flip_x}, flip_y={flip_y}, centered={centered}: {after:?}"
                );
            }
            let restored = Engine::from_serialized_document_session_with_config(
                &engine.serialize_document_session().unwrap(),
                EngineConfig::default(),
            )
            .unwrap();
            assert_eq!(restored.model.arrow(id).unwrap(), &preview);
            engine.undo().unwrap();
            assert_eq!(engine.model.arrow(id).unwrap(), &original);
        }
    }
}

#[test]
fn symbol_center_snaps_for_both_preview_and_placement() {
    for kind in [crate::SymbolType::CheckMark, crate::SymbolType::Cross] {
        let (mut engine, view) = setup();
        set_symbol_type(&mut engine, view, kind);
        engine
            .set_viewport_snap_config(
                view,
                SnapConfig {
                    enabled: true,
                    ..Default::default()
                },
            )
            .unwrap();
        engine
            .set_viewport_snap_guide_targets(
                view,
                crate::SnapGuideTargets {
                    vertical_xs: [Some(100.), None],
                    horizontal_ys: [Some(75.), None],
                },
            )
            .unwrap();
        let preview = engine
            .viewport_symbol_cursor_preview(view, Point::new(503., 373.), Modifiers::default())
            .unwrap()
            .unwrap();
        let mark = preview.mark.unwrap();
        assert_eq!(geometric_bounds(&mark).center(), Point::new(100., 75.));
        click(&mut engine, view, Point::new(103., 73.));
        assert_eq!(
            engine.model.arrow(engine.model.paint_order()[0]).unwrap(),
            &mark
        );
    }
}

#[test]
fn symbol_width_patch_resizes_selected_frames_and_sets_next_placement_width() {
    let (mut engine, view) = setup();
    set_symbol_type(&mut engine, view, crate::SymbolType::Cross);
    engine.apply_annotation_json(br#"{"version":1,"operations":[{"type":"check_mark","center":[0,0],"width":800},{"type":"cross","center":[140,40],"width":3}]}"#).unwrap();
    let ids = engine.model.paint_order().to_vec();
    let selection =
        serde_json::from_value(serde_json::json!({"selectedIds":ids,"primaryId":ids[0]})).unwrap();
    engine
        .editor
        .restore_history_selection(&engine.model, &selection);
    let initial = engine.document_checkpoint().unwrap();
    let style = engine
        .viewport_style_toolbar_state(view)
        .unwrap()
        .bracket_style;
    assert_eq!(style.symbol_width, 800.);
    engine
        .set_viewport_bracket_style_patch(
            view,
            crate::BracketStyle {
                stroke_width: 7.,
                ..style
            },
            crate::BRACKET_STYLE_PROPERTY_STROKE_WIDTH,
        )
        .unwrap();
    assert_eq!(
        engine.model.arrow(ids[0]).unwrap().symbol_width(),
        Some(800.)
    );
    for width in [0., 513., f64::NAN] {
        assert!(
            engine
                .set_viewport_bracket_style_patch(
                    view,
                    crate::BracketStyle {
                        symbol_width: width,
                        ..style
                    },
                    crate::BRACKET_STYLE_PROPERTY_WIDTH
                )
                .is_err()
        );
    }
    engine
        .set_viewport_bracket_style_patch(
            view,
            crate::BracketStyle {
                symbol_width: 42.,
                ..style
            },
            crate::BRACKET_STYLE_PROPERTY_WIDTH,
        )
        .unwrap();
    for (id, center) in ids.iter().zip([Point::new(0., 0.), Point::new(140., 40.)]) {
        let mark = engine.model.arrow(*id).unwrap();
        assert_eq!(mark.symbol_width(), Some(42.));
        assert_eq!(mark.stroke_width, 7.);
        assert_eq!(geometric_bounds(mark).center(), center);
    }
    click(&mut engine, view, Point::new(-180., -150.));
    assert_eq!(
        engine
            .model
            .arrow(engine.model.paint_order()[2])
            .unwrap()
            .symbol_width(),
        Some(42.)
    );
    for _ in 0..3 {
        engine.undo().unwrap();
    }
    assert_eq!(engine.document_checkpoint().unwrap(), initial);
}

#[test]
fn symbol_switch_during_bracket_drag_requires_a_new_press_to_place() {
    let (mut engine, view) = setup();
    pointer(
        &mut engine,
        view,
        PointerEventType::Down,
        Point::new(0., 0.),
    );
    pointer(
        &mut engine,
        view,
        PointerEventType::Move,
        Point::new(80., 160.),
    );
    set_symbol_type(&mut engine, view, crate::SymbolType::Cross);
    pointer(
        &mut engine,
        view,
        PointerEventType::Up,
        Point::new(80., 160.),
    );
    assert!(engine.model.paint_order().is_empty());
    click(&mut engine, view, Point::new(0., 0.));
    assert_eq!(engine.model.paint_order().len(), 1);
}

#[test]
fn symbol_flat_bracket_rejects_an_entire_selection_conversion() {
    let (mut engine, view) = setup();
    engine.apply_annotation_json(br#"{"version":1,"operations":[{"type":"bracket","points":[[0,0],[20,50],[0,100]]},{"type":"bracket","points":[[100,0],[100,50],[100,100]]}]}"#).unwrap();
    let ids = engine.model.paint_order().to_vec();
    let selection =
        serde_json::from_value(serde_json::json!({"selectedIds":ids,"primaryId":ids[0]})).unwrap();
    engine
        .editor
        .restore_history_selection(&engine.model, &selection);
    let initial = engine.document_checkpoint().unwrap();
    assert!(
        engine
            .set_viewport_bracket_style_patch(
                view,
                crate::BracketStyle {
                    symbol_type: crate::SymbolType::Cross,
                    ..Default::default()
                },
                crate::BRACKET_STYLE_PROPERTY_TYPE
            )
            .is_err()
    );
    assert_eq!(engine.document_checkpoint().unwrap(), initial);
    assert_eq!(
        engine
            .viewport_style_toolbar_state(view)
            .unwrap()
            .bracket_style
            .symbol_type,
        crate::SymbolType::Bracket
    );
}

#[test]
fn symbol_legacy_session_opens_with_bracket_defaults_and_editable_control_points() {
    let (mut engine, _) = setup();
    engine
        .apply_annotation_json(
            br#"{"version":1,"operations":[{"type":"bracket","points":[[0,0],[30,40],[0,80]]}]}"#,
        )
        .unwrap();
    let mut legacy: serde_json::Value =
        serde_json::from_slice(&engine.serialize_document_session().unwrap()).unwrap();
    fn remove_type(value: &mut serde_json::Value) {
        match value {
            serde_json::Value::Object(obj) => {
                obj.remove("symbol_type");
                obj.remove("symbol_width");
                for item in obj.values_mut() {
                    remove_type(item);
                }
            }
            serde_json::Value::Array(arr) => {
                for item in arr {
                    remove_type(item);
                }
            }
            _ => {}
        }
    }
    remove_type(&mut legacy);
    let mut restored = Engine::from_serialized_document_session_with_config(
        &serde_json::to_vec(&legacy).unwrap(),
        EngineConfig::default(),
    )
    .unwrap();
    let view = restored.create_viewport(ViewportConfig::default()).unwrap();
    assert_eq!(
        restored
            .viewport_style_toolbar_state(view)
            .unwrap()
            .bracket_style
            .symbol_type,
        crate::SymbolType::Bracket
    );
    assert_eq!(
        restored
            .viewport_style_toolbar_state(view)
            .unwrap()
            .bracket_style
            .symbol_width,
        24.
    );
    let id = restored.model.paint_order()[0];
    restored
        .select_element_with_viewport_changes(view, id)
        .unwrap();
    assert_eq!(
        restored
            .editor
            .presentation_state(&restored.model, &restored.viewport_slot(view).unwrap().view)
            .arrow_handles
            .len(),
        3
    );
}
