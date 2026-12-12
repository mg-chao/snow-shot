use super::*;
use snow_draw_engine_core::ColorRgba8;
use snow_draw_engine_core::arrow::{ArrowType, StrokeStyle};
use snow_draw_engine_document::{
    ArrowData, ElementData, ElementMeta, LinearElementKind, TextHorizontalAlign, Transaction,
    arrow_segment_midpoints, arrow_text_anchor, arrow_text_max_width,
};
use snow_draw_engine_document::{InkBox, TextLayoutSize};
use snow_draw_engine_editor::{ApplyTransactionCommand, TextCommitTarget, TextDraftCommit};

fn arrow(points: &[[f64; 2]], kind: ArrowType) -> ArrowData {
    ArrowData::from_global_points(
        &points
            .iter()
            .map(|p| Point::new(p[0], p[1]))
            .collect::<Vec<_>>(),
        ColorRgba8 {
            r: 32,
            g: 40,
            b: 50,
            a: 255,
        },
        2.0,
        StrokeStyle::Solid,
        kind,
        None,
        Some(snow_draw_engine_core::arrow::Arrowhead::Arrow),
    )
    .unwrap()
}

fn setup() -> (Engine, ViewportId, ElementId) {
    let mut engine = Engine::default();
    let viewport = engine.create_viewport(ViewportConfig::default()).unwrap();
    engine
        .set_viewport_surface_size(viewport, 800, 600)
        .unwrap();
    let id = engine.model.peek_next_element_id();
    let mut tx = Transaction::new("create arrow");
    tx.insert_arrow(
        id,
        ElementMeta::default(),
        arrow(&[[-200.0, 0.0], [200.0, 0.0]], ArrowType::Straight),
    );
    engine
        .commit_transaction(
            viewport,
            ApplyTransactionCommand {
                transaction: tx,
                history_undo_snapshot: None,
                created_selection_target: None,
            },
        )
        .unwrap();
    engine.editor.select_element(&engine.model, id).unwrap();
    (engine, viewport, id)
}

#[test]
fn magnifier_hit_queries_block_arrow_text_through_source_and_lens() {
    use snow_draw_engine_document::{ElementKind, HighlightShape, MagnifierData};

    for shape in [
        HighlightShape::Rectangle,
        HighlightShape::Ellipse,
        HighlightShape::Diamond,
    ] {
        for rotation in [0.0, 0.37] {
            let (mut engine, viewport, arrow_id) = setup();
            let id = engine.model.peek_next_element_id();
            let value = MagnifierData {
                source_center: Point::new(-120.0, 0.0),
                magnified_center: Point::new(0.0, 0.0),
                width: 60.0,
                height: 40.0,
                rotation,
                shape,
                connection_type: snow_draw_engine_core::MagnifierConnectionType::None,
                ..Default::default()
            };
            let mut transaction = Transaction::new("cover arrow with magnifier");
            transaction.insert_magnifier(id, ElementMeta::default(), value);
            engine
                .commit_transaction(
                    viewport,
                    ApplyTransactionCommand {
                        transaction,
                        history_undo_snapshot: None,
                        created_selection_target: None,
                    },
                )
                .unwrap();

            for locked in [false, true] {
                let mut transaction = Transaction::new("magnifier metadata");
                transaction.update_element_meta(
                    id,
                    ElementMeta {
                        locked,
                        ..Default::default()
                    },
                );
                engine
                    .commit_transaction(
                        viewport,
                        ApplyTransactionCommand {
                            transaction,
                            history_undo_snapshot: None,
                            created_selection_target: None,
                        },
                    )
                    .unwrap();
                for point in [value.source_center, value.magnified_center] {
                    assert_eq!(
                        engine.model.topmost_element_at_with_tolerance(point, 0.0),
                        Some((id, ElementKind::Magnifier))
                    );
                    assert_eq!(
                        engine
                            .model
                            .document()
                            .topmost_element_at_with_tolerance(point, 0.0),
                        Some((id, ElementKind::Magnifier))
                    );
                    assert_eq!(
                        engine.model.topmost_element_matching_at_with_tolerance(
                            point,
                            0.0,
                            |_, kind| kind == ElementKind::Magnifier,
                        ),
                        Some((id, ElementKind::Magnifier))
                    );
                    assert_eq!(
                        engine
                            .model
                            .elements_at_with_tolerance(point, 0.0)
                            .iter()
                            .any(|(hit, _)| *hit == id),
                        !locked
                    );
                    assert!(
                        engine
                            .arrow_text_target(viewport, Some(point))
                            .unwrap()
                            .is_none()
                    );
                }
            }

            assert_eq!(
                engine
                    .arrow_text_target(viewport, Some(Point::new(150.0, 0.0)))
                    .unwrap()
                    .unwrap()
                    .0
                    .arrow_id,
                Some(arrow_id)
            );
            let mut transaction = Transaction::new("hide magnifier");
            transaction.update_element_meta(
                id,
                ElementMeta {
                    visible: false,
                    ..Default::default()
                },
            );
            engine
                .commit_transaction(
                    viewport,
                    ApplyTransactionCommand {
                        transaction,
                        history_undo_snapshot: None,
                        created_selection_target: None,
                    },
                )
                .unwrap();
            assert_eq!(
                engine
                    .arrow_text_target(viewport, Some(value.magnified_center))
                    .unwrap()
                    .unwrap()
                    .0
                    .arrow_id,
                Some(arrow_id)
            );
        }
    }
}

fn label(engine: &mut Engine, viewport: ViewportId, owner: ElementId, text: &str) -> ElementId {
    let style = engine.arrow_text_target(viewport, None).unwrap().unwrap().1;
    engine
        .commit_text_draft_with_viewport_changes(
            viewport,
            TextDraftCommit::new(
                TextCommitTarget::NewArrow(owner),
                Point::new(999.0, 999.0),
                text,
                TextLayoutSize::new(120.0, 24.0),
                style,
                true,
                false,
            ),
        )
        .unwrap();
    engine.model.bound_text_id_for_arrow(owner).unwrap()
}

#[test]
fn arrow_text_metric_batches_roll_back_invalid_results_and_ignore_stale_duplicates() {
    let (mut engine, viewport, owner) = setup();
    label(&mut engine, viewport, owner, "batch label");
    engine
        .select_element_with_viewport_changes(viewport, owner)
        .unwrap();
    engine
        .duplicate_selected_with_viewport_changes(viewport, Point::new(0.0, 80.0))
        .unwrap();
    let requests = engine.arrow_text_layout_requests(viewport).unwrap();
    assert_eq!(requests.len(), 2);
    let before = engine.editor.snapshot();
    let cursor = engine
        .viewport_slot(viewport)
        .unwrap()
        .composer
        .current_cursor();
    let metric = |index: usize, width| {
        let request = &requests[index];
        (
            request.text_id,
            request.key,
            TextLayoutSize::new(width, 24.0),
            0.0,
        )
    };
    assert_eq!(
        engine
            .apply_arrow_text_measurements(viewport, &[metric(0, 80.0), metric(1, f64::INFINITY),]),
        Err(ErrorCode::InvalidArgument)
    );
    assert_eq!(engine.editor.snapshot(), before);
    assert_eq!(
        engine.arrow_text_layout_requests(viewport).unwrap(),
        requests
    );
    assert_eq!(
        engine
            .viewport_slot(viewport)
            .unwrap()
            .composer
            .current_cursor(),
        cursor
    );
    let mut stale = metric(0, 40.0);
    stale.1 = stale.1.wrapping_add(1);
    engine
        .apply_arrow_text_measurements(
            viewport,
            &[stale, metric(0, 80.0), metric(0, 40.0), metric(1, 100.0)],
        )
        .unwrap();
    assert!(
        engine
            .arrow_text_layout_requests(viewport)
            .unwrap()
            .is_empty()
    );
    let view = engine.viewport_slot(viewport).unwrap().view;
    let previews = engine
        .editor
        .presentation_state_for_refresh(&engine.model, &view)
        .arrow_text_previews;
    for (index, expected) in [(0, 80.0), (1, 100.0)] {
        assert_eq!(
            previews
                .iter()
                .find(|(id, _)| *id == requests[index].text_id)
                .unwrap()
                .1
                .width(),
            expected
        );
    }
    let before = engine.editor.snapshot();
    let cursor = engine
        .viewport_slot(viewport)
        .unwrap()
        .composer
        .current_cursor();
    for layouts in [vec![], vec![metric(0, 40.0)]] {
        assert!(
            engine
                .apply_arrow_text_measurements(viewport, &layouts)
                .unwrap()
                .changed_viewports
                .is_empty()
        );
        assert_eq!(engine.editor.snapshot(), before);
        assert_eq!(
            engine
                .viewport_slot(viewport)
                .unwrap()
                .composer
                .current_cursor(),
            cursor
        );
    }
}

#[test]
fn draw_template_remaps_attached_arrow_text_and_detaches_external_endpoints() {
    let (mut engine, viewport, arrow_id) = setup();
    let label_id = label(&mut engine, viewport, arrow_id, "linked text");
    engine
        .editor
        .select_element(&engine.model, arrow_id)
        .unwrap();
    let bytes = engine.serialize_selected_draw_template().unwrap();
    let mut template: snow_draw_engine_editor::DrawTemplate =
        serde_json::from_slice(&bytes).unwrap();
    assert_eq!(template.elements.len(), 2);
    let arrow = template
        .elements
        .iter_mut()
        .find_map(|record| match &mut record.data {
            ElementData::Arrow(arrow) => Some(arrow),
            _ => None,
        })
        .unwrap();
    arrow.start_binding = Some(snow_draw_engine_document::ArrowEndpointBinding {
        element_id: ElementId {
            index: 999,
            generation: 1,
        },
        fixed_point: [0.5, 0.5],
        mode: snow_draw_engine_core::arrow::BindMode::Orbit,
    });
    arrow.end_binding = Some(snow_draw_engine_document::ArrowEndpointBinding {
        element_id: label_id,
        fixed_point: [0.5, 0.5],
        mode: snow_draw_engine_core::arrow::BindMode::Orbit,
    });
    let payload = serde_json::to_vec(&template).unwrap();
    let before = engine.model.paint_order().len();
    engine
        .insert_draw_template_with_viewport_changes(viewport, &payload, Point::new(500.0, 200.0))
        .unwrap();
    assert_eq!(engine.model.paint_order().len(), before + 2);
    let inserted_arrow = engine.selected_ids()[0];
    let inserted_label = engine
        .model
        .bound_text_id_for_arrow(inserted_arrow)
        .unwrap();
    assert_ne!(inserted_arrow, arrow_id);
    assert_ne!(inserted_label, label_id);
    assert_eq!(
        engine.model.text(inserted_label).unwrap().text,
        "linked text"
    );
    assert!(
        engine
            .model
            .arrow(inserted_arrow)
            .unwrap()
            .start_binding
            .is_none()
    );
    assert_eq!(
        engine
            .model
            .arrow(inserted_arrow)
            .unwrap()
            .end_binding
            .as_ref()
            .unwrap()
            .element_id,
        inserted_label
    );
    engine.undo_with_viewport_changes().unwrap();
    assert_eq!(engine.model.paint_order().len(), before);
}

#[test]
fn arrow_text_anchor_matches_middle_vertex_segment_and_vertical_minimum() {
    for kind in [ArrowType::Straight, ArrowType::Curve, ArrowType::Elbow] {
        let a = arrow(&[[0.0, 0.0], [0.0, 100.0]], kind);
        assert_eq!(arrow_text_anchor(&a), Point::new(0.0, 50.0));
        assert_eq!(arrow_text_max_width(&a, 20.0), 220.0);
        let a = arrow(&[[0.0, 0.0], [30.0, 150.0], [200.0, 0.0]], kind);
        assert_eq!(arrow_text_anchor(&a), Point::new(30.0, 150.0));
    }
    let a = arrow(
        &[[0.0, 0.0], [20.0, 0.0], [120.0, 0.0], [200.0, 0.0]],
        ArrowType::Straight,
    );
    assert_eq!(arrow_text_anchor(&a), Point::new(70.0, 0.0));
    let a = arrow(&[[0.0, 0.0], [0.0, 0.0]], ArrowType::Curve);
    assert_eq!(arrow_text_anchor(&a), Point::new(0.0, 0.0));
}

#[test]
fn arrow_text_curve_uses_arc_length_without_changing_handles() {
    let a = arrow(
        &[[-300.0, -400.0], [0.0, 0.0], [100.0, 0.0], [110.0, 40.0]],
        ArrowType::Curve,
    );
    let anchor = arrow_text_anchor(&a);
    let parameter_midpoint = arrow_segment_midpoints(&a)[1].1;
    assert!((anchor.x - parameter_midpoint.x).hypot(anchor.y - parameter_midpoint.y) > 0.5);
    assert!(anchor.x.is_finite() && anchor.y.is_finite());
}

#[test]
fn arrow_drag_ignores_unrelated_releases_before_and_after_activation() {
    use super::duplicate_drag_tests::pointer;
    use snow_draw_engine_interaction::{
        Modifiers, PointerButton, PointerButtons, PointerCaptureCommand, PointerDevice,
        PointerEvent,
        PointerEventType::{Down, Move, Up},
    };

    for shortcut in [false, true] {
        let (mut engine, viewport, owner) = setup();
        engine
            .set_viewport_active_tool(viewport, ActiveTool::Select)
            .unwrap();
        let original = engine.model.arrow(owner).unwrap().clone();
        let dx = if shortcut { 1.0 } else { 6.0 };
        let release = |engine: &mut Engine, x, pointer_id, button, held| {
            engine
                .process_input(
                    viewport,
                    InputEvent::Pointer(PointerEvent {
                        pointer_id,
                        event_type: Up,
                        device: PointerDevice::Mouse,
                        position: Point::new(x, 300.0),
                        button,
                        buttons: PointerButtons(held),
                        modifiers: Modifiers::default(),
                        pressure: None,
                        timestamp_ms: 0,
                    }),
                )
                .unwrap()
        };
        let unrelated_release = |engine: &mut Engine, x| {
            for (pointer_id, button) in [
                (1, Some(PointerButton::Secondary)),
                (1, Some(PointerButton::Middle)),
                (1, None),
                (2, Some(PointerButton::Primary)),
            ] {
                let output = release(engine, x, pointer_id, button, PointerButtons::PRIMARY);
                assert!(!output.consumed);
                assert_eq!(output.capture, PointerCaptureCommand::NoChange);
                assert!(engine.has_pointer_capture());
                assert_eq!(engine.model.arrow(owner).unwrap(), &original);
            }
        };

        pointer(&mut engine, viewport, Down, 270.0, 300.0, false);
        unrelated_release(&mut engine, 270.0);
        if shortcut {
            assert!(engine.confirm_pending_drag(1));
        } else {
            pointer(&mut engine, viewport, Move, 270.0 + dx, 300.0, false);
        }
        unrelated_release(&mut engine, 270.0 + dx);
        let button = shortcut.then_some(PointerButton::Primary);
        let output = release(&mut engine, 270.0 + dx, 1, button, 0);
        assert_eq!(output.capture, PointerCaptureCommand::Release);
        assert!(!engine.has_pointer_capture());
        assert_eq!(engine.model.arrow(owner).unwrap().x, original.x + dx);
        assert!(engine.undo().unwrap());
        assert_eq!(engine.model.arrow(owner).unwrap(), &original);
    }
}

#[test]
fn confirmed_drag_moves_an_arrow_or_its_label_one_pixel() {
    use super::duplicate_drag_tests::pointer;
    use snow_draw_engine_interaction::PointerEventType::{Down, Move, Up};

    for move_label in [false, true] {
        let (mut engine, viewport, owner) = setup();
        let text = label(&mut engine, viewport, owner, "move me");
        engine
            .set_viewport_active_tool(viewport, ActiveTool::Select)
            .unwrap();
        let x = if move_label { 430.0 } else { 270.0 };
        let original = engine.model.arrow(owner).unwrap().clone();
        pointer(&mut engine, viewport, Down, x, 300.0, false);
        assert!(!engine.confirm_pending_drag(2));
        assert!(engine.confirm_pending_drag(1));
        pointer(&mut engine, viewport, Move, x + 1.0, 300.0, false);
        pointer(&mut engine, viewport, Up, x + 1.0, 300.0, false);
        let dx = if move_label { 0.0 } else { 1.0 };
        assert_eq!(engine.model.arrow(owner).unwrap().x, original.x + dx);
        assert!((engine.model.text(text).unwrap().center.x - 1.0).abs() < 1e-6);
        assert!(engine.undo().unwrap());
        assert_eq!(engine.model.arrow(owner).unwrap(), &original);
        assert!(!engine.confirm_pending_drag(1));
    }
}

#[test]
fn dragging_bound_text_moves_only_the_label_along_the_arrow_and_round_trips() {
    use super::duplicate_drag_tests::pointer;
    use snow_draw_engine_interaction::PointerEventType;

    let (mut engine, viewport, owner) = setup();
    let text_id = label(&mut engine, viewport, owner, "move me");
    let original_arrow = engine.model.arrow(owner).unwrap().clone();
    engine
        .set_viewport_active_tool(viewport, ActiveTool::Select)
        .unwrap();

    pointer(
        &mut engine,
        viewport,
        PointerEventType::Down,
        430.0,
        300.0,
        false,
    );
    pointer(
        &mut engine,
        viewport,
        PointerEventType::Move,
        590.0,
        350.0,
        false,
    );
    assert_eq!(
        engine.model.text(text_id).unwrap().center,
        Point::new(0.0, 0.0)
    );
    let preview = engine.editor.presentation_state(
        &engine.model,
        &engine.viewports.get(&viewport).unwrap().view,
    );
    assert_eq!(
        preview.arrow_text_previews[0].1.center,
        Point::new(160.0, 0.0)
    );
    pointer(
        &mut engine,
        viewport,
        PointerEventType::Up,
        590.0,
        350.0,
        false,
    );

    assert_eq!(
        engine.model.text(text_id).unwrap().center,
        Point::new(160.0, 0.0)
    );
    let moved_arrow = engine.model.arrow(owner).unwrap();
    assert_eq!(moved_arrow.global_points(), original_arrow.global_points());
    assert_eq!(moved_arrow.text_path_fraction, Some(0.9));
    let bytes = engine.serialize_document_session().unwrap();
    let restored =
        Engine::from_serialized_document_session_with_config(&bytes, EngineConfig::default())
            .unwrap();
    assert_eq!(
        restored.model.text(text_id).unwrap().center,
        Point::new(160.0, 0.0)
    );
    assert_eq!(
        restored.model.arrow(owner).unwrap().text_path_fraction,
        Some(0.9)
    );

    engine.undo().unwrap();
    assert_eq!(
        engine.model.text(text_id).unwrap().center,
        Point::new(0.0, 0.0)
    );
    engine.redo().unwrap();
    assert_eq!(
        engine.model.text(text_id).unwrap().center,
        Point::new(160.0, 0.0)
    );
    let mut translated = engine.model.arrow(owner).unwrap().clone();
    translated.x += 20.0;
    translated.y += 30.0;
    let mut tx = Transaction::new("translate positioned arrow");
    tx.update_arrow(owner, translated);
    engine
        .commit_transaction(
            viewport,
            ApplyTransactionCommand {
                transaction: tx,
                history_undo_snapshot: None,
                created_selection_target: None,
            },
        )
        .unwrap();
    assert_eq!(
        engine.model.text(text_id).unwrap().center,
        Point::new(180.0, 30.0)
    );
}

#[test]
fn arrow_label_drag_projects_to_bent_path_and_clamps_at_ends() {
    use super::duplicate_drag_tests::pointer;
    use snow_draw_engine_interaction::PointerEventType;

    for kind in [ArrowType::Straight, ArrowType::Curve, ArrowType::Elbow] {
        let (mut engine, viewport, owner) = setup();
        let text_id = label(&mut engine, viewport, owner, "bend");
        let mut bent = arrow(
            &[
                [-150.0, -100.0],
                [0.0, -100.0],
                [0.0, 100.0],
                [150.0, 100.0],
            ],
            kind,
        );
        bent.text_element_id = Some(text_id);
        let mut tx = Transaction::new("bend arrow");
        tx.update_arrow(owner, bent);
        engine
            .commit_transaction(
                viewport,
                ApplyTransactionCommand {
                    transaction: tx,
                    history_undo_snapshot: None,
                    created_selection_target: None,
                },
            )
            .unwrap();
        engine
            .set_viewport_active_tool(viewport, ActiveTool::Select)
            .unwrap();
        pointer(
            &mut engine,
            viewport,
            PointerEventType::Down,
            700.0,
            550.0,
            false,
        );
        pointer(
            &mut engine,
            viewport,
            PointerEventType::Up,
            700.0,
            550.0,
            false,
        );
        let start = engine.model.text(text_id).unwrap().center;
        pointer(
            &mut engine,
            viewport,
            PointerEventType::Down,
            430.0 + start.x,
            300.0 + start.y,
            false,
        );
        pointer(
            &mut engine,
            viewport,
            PointerEventType::Move,
            550.0 + start.x,
            360.0 + start.y,
            false,
        );
        let preview = engine.editor.presentation_state(
            &engine.model,
            &engine.viewports.get(&viewport).unwrap().view,
        );
        let center = preview.arrow_text_previews[0].1.center;
        assert!(center.x.is_finite() && center.y.is_finite(), "{kind:?}");
        assert_ne!(center, Point::new(start.x + 120.0, start.y + 60.0));
        if kind == ArrowType::Straight {
            assert_eq!(center, Point::new(120.0, 100.0));
        }
        pointer(
            &mut engine,
            viewport,
            PointerEventType::Move,
            730.0 + start.x,
            300.0 + start.y,
            false,
        );
        pointer(
            &mut engine,
            viewport,
            PointerEventType::Up,
            730.0 + start.x,
            300.0 + start.y,
            false,
        );
        let changed = engine.model.arrow(owner).unwrap();
        assert_eq!(changed.text_path_fraction, Some(1.0), "{kind:?}");
        assert_eq!(engine.model.text(text_id).unwrap().center, changed.end());
        let end = changed.end();
        pointer(
            &mut engine,
            viewport,
            PointerEventType::Down,
            430.0 + end.x,
            300.0 + end.y,
            false,
        );
        pointer(
            &mut engine,
            viewport,
            PointerEventType::Move,
            100.0,
            200.0,
            false,
        );
        pointer(
            &mut engine,
            viewport,
            PointerEventType::Up,
            100.0,
            200.0,
            false,
        );
        let changed = engine.model.arrow(owner).unwrap();
        assert_eq!(changed.text_path_fraction, Some(0.0), "{kind:?}");
        assert_eq!(engine.model.text(text_id).unwrap().center, changed.start());
    }
}

#[test]
fn arrow_text_creation_move_delete_and_history_are_atomic() {
    let (mut engine, viewport, owner) = setup();
    let text_id = label(&mut engine, viewport, owner, "连接 → result\nsecond line");
    let text = engine.model.text(text_id).unwrap();
    assert_eq!(text.center, Point::new(0.0, 0.0));
    assert_eq!(text.horizontal_align, TextHorizontalAlign::Center);
    assert_eq!(engine.model.arrow_id_for_text(text_id), Some(owner));
    assert!(
        engine
            .model
            .bindable_element_states_with_overrides(&[])
            .iter()
            .all(|state| state.id() != text_id)
    );
    assert_eq!(engine.model.paint_order(), &[owner, text_id]);
    assert!(engine.undo().unwrap());
    assert!(engine.model.text(text_id).is_err());
    assert_eq!(engine.model.bound_text_id_for_arrow(owner), None);
    assert!(engine.redo().unwrap());
    let mut moved = engine.model.arrow(owner).unwrap().clone();
    moved.x += 75.0;
    moved.y += 45.0;
    moved.rotation = 0.75;
    let mut tx = Transaction::new("move arrow");
    tx.update_arrow(owner, moved);
    engine
        .commit_transaction(
            viewport,
            ApplyTransactionCommand {
                transaction: tx,
                history_undo_snapshot: None,
                created_selection_target: None,
            },
        )
        .unwrap();
    assert_eq!(
        engine.model.text(text_id).unwrap().center,
        Point::new(75.0, 45.0)
    );
    assert_eq!(engine.model.text(text_id).unwrap().rotation, 0.0);
    engine.undo().unwrap();
    assert_eq!(
        engine.model.text(text_id).unwrap().center,
        Point::new(0.0, 0.0)
    );
    engine.editor.select_element(&engine.model, owner).unwrap();
    engine
        .delete_selected_with_viewport_changes(viewport)
        .unwrap();
    assert!(engine.model.element(owner).is_err() && engine.model.element(text_id).is_err());
    engine.undo().unwrap();
    assert_eq!(engine.model.bound_text_id_for_arrow(owner), Some(text_id));
}

#[test]
fn arrow_text_duplicate_remaps_label_and_session_round_trips_history() {
    let (mut engine, viewport, owner) = setup();
    let original = label(&mut engine, viewport, owner, "duplicate");
    engine.editor.select_element(&engine.model, owner).unwrap();
    engine
        .duplicate_selected_with_viewport_changes(viewport, Point::new(50.0, 30.0))
        .unwrap();
    let duplicate = engine.editor.selected_ids()[0];
    let copied = engine.model.bound_text_id_for_arrow(duplicate).unwrap();
    assert_ne!(original, copied);
    assert_eq!(engine.model.text(copied).unwrap().text, "duplicate");
    assert_eq!(
        engine.model.text(copied).unwrap().center,
        Point::new(50.0, 30.0)
    );
    let bytes = engine.serialize_document_session().unwrap();
    let mut restored =
        Engine::from_serialized_document_session_with_config(&bytes, EngineConfig::default())
            .unwrap();
    assert_eq!(
        restored.model.bound_text_id_for_arrow(duplicate),
        Some(copied)
    );
    restored.undo().unwrap();
    assert!(restored.model.element(duplicate).is_err());
    restored.redo().unwrap();
    assert_eq!(
        restored.model.bound_text_id_for_arrow(duplicate),
        Some(copied)
    );
}

#[test]
fn arrow_text_reordering_crosses_entire_pairs_in_both_directions() {
    let (mut engine, viewport, owner) = setup();
    let original = label(&mut engine, viewport, owner, "first");
    engine
        .duplicate_selected_with_viewport_changes(viewport, Point::new(0.0, 100.0))
        .unwrap();
    let duplicate = engine.editor.selected_ids()[0];
    let copied = engine.model.bound_text_id_for_arrow(duplicate).unwrap();
    for action in [1, 0] {
        engine
            .reorder_selected_with_viewport_changes(viewport, action)
            .unwrap();
        assert_eq!(
            engine.model.paint_order(),
            &[duplicate, copied, owner, original]
        );
        engine.undo().unwrap();
        assert_eq!(
            engine.model.paint_order(),
            &[owner, original, duplicate, copied]
        );
        engine.redo().unwrap();
        engine
            .reorder_selected_with_viewport_changes(viewport, if action == 1 { 2 } else { 3 })
            .unwrap();
        assert_eq!(
            engine.model.paint_order(),
            &[owner, original, duplicate, copied]
        );
    }
}

#[test]
fn arrow_text_invalid_ownership_rolls_back_the_entire_transaction() {
    let (mut engine, viewport, owner) = setup();
    let text = label(&mut engine, viewport, owner, "one owner");
    let before = engine.model.document().clone();
    let second_id = engine.model.peek_next_element_id();
    let mut other = arrow(&[[10.0, 50.0], [50.0, 50.0]], ArrowType::Straight);
    other.text_element_id = Some(text);
    let mut tx = Transaction::new("invalid shared label");
    tx.insert_arrow(second_id, ElementMeta::default(), other);
    assert_eq!(
        engine.model.apply_transaction(tx).unwrap_err(),
        ErrorCode::InvalidArgument
    );
    assert!(engine.model.document().has_same_session_content(&before));
    engine.model.validate_session().unwrap();
    let mut invalid = engine.model.arrow(owner).unwrap().clone();
    invalid.linear_kind = LinearElementKind::Line;
    let mut tx = Transaction::new("line cannot own text");
    tx.update_arrow(owner, invalid);
    assert!(engine.model.apply_transaction(tx).is_err());
    assert!(matches!(
        engine.model.element(text).unwrap().data,
        ElementData::Text(_)
    ));
}

#[test]
fn arrow_text_measurements_are_keyed_and_join_the_next_geometry_transaction() {
    let (mut engine, viewport, owner) = setup();
    let text_id = label(&mut engine, viewport, owner, "wrapping layout");
    let request = engine
        .arrow_text_layout_requests(viewport)
        .unwrap()
        .remove(0);
    assert_eq!(
        request.arrow_width,
        engine.model.arrow(owner).unwrap().width
    );
    engine
        .apply_arrow_text_measurements(
            viewport,
            &[(
                text_id,
                request.key + 1,
                TextLayoutSize::new(80.0, 90.0),
                0.0,
            )],
        )
        .unwrap();
    assert_eq!(
        engine.arrow_text_layout_requests(viewport).unwrap().len(),
        1
    );
    engine
        .apply_arrow_text_measurements(
            viewport,
            &[(
                text_id,
                request.key,
                TextLayoutSize::with_content(80.0, 90.0, 72.0, 90.0),
                0.0,
            )],
        )
        .unwrap();
    assert!(
        engine
            .arrow_text_layout_requests(viewport)
            .unwrap()
            .is_empty()
    );
    let mut moved = engine.model.arrow(owner).unwrap().clone();
    moved.y += 20.0;
    let mut tx = Transaction::new("move with measured label");
    tx.update_arrow(owner, moved);
    engine
        .commit_transaction(
            viewport,
            ApplyTransactionCommand {
                transaction: tx,
                history_undo_snapshot: None,
                created_selection_target: None,
            },
        )
        .unwrap();
    assert_eq!(engine.model.text(text_id).unwrap().height(), 90.0);
    assert_eq!(
        engine.model.text(text_id).unwrap().layout.ink(),
        InkBox::new(72.0, 90.0),
        "the measured ink must join the transaction with the layout rectangle"
    );
    engine.undo().unwrap();
    assert_eq!(engine.model.text(text_id).unwrap().height(), 24.0);
    assert_eq!(engine.model.text(text_id).unwrap().layout.ink(), None);
}

#[test]
fn arrow_text_owner_metadata_and_invalid_commit_preserve_draft() {
    use snow_draw_engine_editor::{ActiveTextDraftPresentation, ActiveTextDraftTarget};
    let (mut engine, viewport, owner) = setup();
    let text_id = label(&mut engine, viewport, owner, "protected label");
    let draft = ActiveTextDraftPresentation {
        target: ActiveTextDraftTarget::Existing(text_id),
        revision: 1,
        text: engine.model.text(text_id).unwrap().clone(),
    };
    engine
        .set_active_text_draft_presentation_with_viewport_changes(viewport, draft.clone())
        .unwrap();
    let style = engine.arrow_text_target(viewport, None).unwrap().unwrap().1;
    let invalid = TextDraftCommit::new(
        TextCommitTarget::NewArrow(owner),
        Point::new(0.0, 0.0),
        "second label",
        TextLayoutSize::new(100.0, 24.0),
        style,
        true,
        false,
    );
    assert!(
        engine
            .commit_text_draft_with_viewport_changes(viewport, invalid)
            .is_err()
    );
    assert_eq!(engine.editor.active_text_draft_presentation(), Some(draft));
    engine
        .clear_active_text_draft_presentation_with_viewport_changes(viewport)
        .unwrap();
    for meta in [
        ElementMeta {
            locked: true,
            ..ElementMeta::default()
        },
        ElementMeta {
            visible: false,
            ..ElementMeta::default()
        },
    ] {
        let mut tx = Transaction::new("owner metadata");
        tx.update_element_meta(owner, meta);
        engine
            .commit_transaction(
                viewport,
                ApplyTransactionCommand {
                    transaction: tx,
                    history_undo_snapshot: None,
                    created_selection_target: None,
                },
            )
            .unwrap();
        assert_eq!(engine.model.element(text_id).unwrap().meta, meta);
        assert!(
            engine
                .arrow_text_target(viewport, Some(Point::new(0.0, 0.0)))
                .unwrap()
                .is_none()
        );
        engine.undo().unwrap();
        assert_eq!(
            engine.model.element(text_id).unwrap().meta,
            ElementMeta::default()
        );
    }
}

#[test]
fn arrow_text_version_one_sessions_without_ownership_remain_readable() {
    fn remove_ownership(value: &mut serde_json::Value) {
        match value {
            serde_json::Value::Object(object) => {
                object.remove("text_element_id");
                for value in object.values_mut() {
                    remove_ownership(value);
                }
            }
            serde_json::Value::Array(values) => {
                for value in values {
                    remove_ownership(value);
                }
            }
            _ => {}
        }
    }
    let (engine, _, owner) = setup();
    for history_only in [false, true] {
        let bytes = if history_only {
            engine.serialize_document_history()
        } else {
            engine.serialize_document_session()
        }
        .unwrap();
        let mut legacy: serde_json::Value = serde_json::from_slice(&bytes).unwrap();
        legacy["schemaVersion"] = serde_json::json!(1);
        remove_ownership(&mut legacy);
        let bytes = serde_json::to_vec(&legacy).unwrap();
        let mut restored = if history_only {
            Engine::from_serialized_document_history_with_config(&bytes, EngineConfig::default())
        } else {
            Engine::from_serialized_document_session_with_config(&bytes, EngineConfig::default())
        }
        .unwrap();
        assert_eq!(restored.model.arrow(owner).unwrap().text_element_id, None);
        let viewport = restored.create_viewport(ViewportConfig::default()).unwrap();
        restored
            .set_viewport_surface_size(viewport, 800, 600)
            .unwrap();
        assert!(restored.undo().unwrap());
        assert!(restored.redo().unwrap());
        assert!(restored.model.arrow(owner).is_ok());
    }
}

#[test]
fn alt_drag_arrow_with_label_matches_duplicate_operation_and_preview() {
    use super::duplicate_drag_tests::pointer;
    use snow_draw_engine_display::SceneDisplayItem;
    use snow_draw_engine_interaction::PointerEventType;
    for (tool, press_x) in [
        (ActiveTool::Select, 280.0),
        (ActiveTool::Select, 430.0),
        (ActiveTool::Arrow, 430.0),
        (ActiveTool::Line, 430.0),
    ] {
        let (mut engine, viewport, owner) = setup();
        let text_id = label(&mut engine, viewport, owner, "copy label");
        engine.set_viewport_active_tool(viewport, tool).unwrap();
        engine
            .select_element_with_viewport_changes(viewport, owner)
            .unwrap();
        let original = engine.model.document().clone();
        pointer(
            &mut engine,
            viewport,
            PointerEventType::Down,
            press_x,
            300.0,
            true,
        );
        pointer(
            &mut engine,
            viewport,
            PointerEventType::Move,
            press_x + 50.0,
            360.0,
            false,
        );
        let preview: Vec<_> = engine
            .acquire_patch(viewport, None)
            .unwrap()
            .scene
            .ops
            .iter()
            .flat_map(|op| op.insert_items.clone())
            .collect();
        assert_eq!(
            preview
                .iter()
                .filter(|i| matches!(i, SceneDisplayItem::Arrow(_)))
                .count(),
            2,
            "{tool:?}"
        );
        assert_eq!(
            preview
                .iter()
                .filter(|i| matches!(i, SceneDisplayItem::Text(_)))
                .count(),
            2
        );
        assert_eq!(engine.model.document(), &original);
        pointer(
            &mut engine,
            viewport,
            PointerEventType::Up,
            press_x + 50.0,
            360.0,
            false,
        );
        let copy = engine.selected_ids()[0];
        let copied_text = engine.model.bound_text_id_for_arrow(copy).unwrap();
        assert_ne!(copied_text, text_id);
        assert_eq!(
            engine.model.text(copied_text).unwrap().center,
            Point::new(50.0, 60.0)
        );
        let committed: Vec<_> = engine
            .acquire_patch(viewport, None)
            .unwrap()
            .scene
            .ops
            .iter()
            .flat_map(|op| op.insert_items.clone())
            .collect();
        // Geometry revisions can differ between transient and committed cache entries.
        for items in [&preview, &committed] {
            assert_eq!(items.iter().filter(|i| matches!(i, SceneDisplayItem::Text(t) if t.center_x == 0.0 && t.center_y == 0.0)).count(), 1);
            assert_eq!(items.iter().filter(|i| matches!(i, SceneDisplayItem::Text(t) if t.center_x == 50.0 && t.center_y == 60.0)).count(), 1);
        }
    }
}

#[test]
fn arrow_ratio_legacy_style_defaults_are_compatible() {
    let defaults = snow_draw_engine_editor::EditorStyleDefaults::default();
    let mut arrow = serde_json::to_value(defaults.arrow).unwrap();
    arrow.as_object_mut().unwrap().remove("arrow_ratio");
    let restored: snow_draw_engine_editor::ArrowStyle =
        serde_json::from_value(arrow.clone()).unwrap();
    assert_eq!(restored.arrow_ratio, 1.0);
    arrow["arrow_ratio"] = serde_json::json!(9.0);
    assert_eq!(
        serde_json::from_value::<snow_draw_engine_editor::ArrowStyle>(arrow)
            .unwrap()
            .arrow_ratio,
        3.0
    );
    let mut shape = serde_json::to_value(defaults.line).unwrap();
    shape.as_object_mut().unwrap().remove("arrow_ratio");
    assert_eq!(
        serde_json::from_value::<snow_draw_engine_editor::ShapeStyle>(shape)
            .unwrap()
            .arrow_ratio,
        1.0
    );
}
