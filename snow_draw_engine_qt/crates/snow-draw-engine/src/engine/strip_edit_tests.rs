use super::*;
use snow_draw_engine_core::arrow::{ArrowType, BindMode};
use snow_draw_engine_core::{ColorRgba8, DrawRect};
use snow_draw_engine_document::{
    ArrowData, ArrowEndpointBinding, AutoFilterRegion, AutoFilterRegionRecord, CanvasFilterType,
    ElementMeta, HighlightShape, ImageStripAxis, ImageStripEdit, MagnifierData, PenFilterData,
    RectangleData, RectangleElementKind, StrokeStyle, TextData, Transaction,
};

fn apply(engine: &mut Engine, viewport: ViewportId, transaction: Transaction) {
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
}

fn id(index: u32) -> ElementId {
    ElementId {
        index,
        generation: 1,
    }
}

fn rectangle(x: f64) -> RectangleData {
    RectangleData {
        center: Point::new(x, 30.0),
        width: 8.0,
        height: 8.0,
        rotation: 0.0,
        rectangle_kind: RectangleElementKind::Rectangle,
        highlight_shape: HighlightShape::Rectangle,
        text_element_id: None,
        fill: ColorRgba8::default(),
        fill_style: Default::default(),
        stroke: ColorRgba8::default(),
        stroke_width: 2.0,
        stroke_style: StrokeStyle::Solid,
        stroke_rendering_style: Default::default(),
        stroke_rendering_seed: 0,
        corner_radii: Default::default(),
        opacity: 1.0,
    }
}

#[test]
fn host_strip_edit_keeps_compound_objects_and_exact_history() {
    let mut engine = Engine::default();
    let viewport = engine.create_viewport(ViewportConfig::default()).unwrap();
    let regular = ElementMeta::default();
    let locked = ElementMeta {
        visible: false,
        locked: true,
    };
    let shape = |x, label| RectangleData {
        text_element_id: Some(label),
        ..rectangle(x)
    };
    let label = |x| TextData {
        center: Point::new(x, 30.0),
        text: "label".into(),
        ..Default::default()
    };
    let mut arrow = ArrowData::from_global_points(
        &[Point::new(12.0, 30.0), Point::new(58.0, 30.0)],
        ColorRgba8::default(),
        2.0,
        StrokeStyle::Solid,
        ArrowType::Straight,
        None,
        None,
    )
    .unwrap();
    let bind = |element_id| ArrowEndpointBinding {
        element_id,
        fixed_point: [0.5, 0.5],
        mode: BindMode::Inside,
    };
    arrow.start_binding = Some(bind(id(0)));
    arrow.end_binding = Some(bind(id(2)));
    let mut transaction = Transaction::new("create objects");
    transaction
        .insert_rectangle(id(0), regular, shape(12.0, id(1)))
        .insert_text(id(1), regular, label(34.0))
        .insert_rectangle(id(2), locked, shape(58.0, id(3)))
        .insert_text(id(3), locked, label(22.0))
        .insert_arrow(id(4), regular, arrow)
        .insert_magnifier(
            id(5),
            regular,
            MagnifierData {
                source_center: Point::new(30.0, 15.0),
                magnified_center: Point::new(16.0, 15.0),
                ..Default::default()
            },
        )
        .insert_pen_filter(
            id(6),
            regular,
            PenFilterData {
                x: 40.0,
                filter_type: CanvasFilterType::RestoreBackground,
                strength: 1.0,
                ..Default::default()
            },
        );
    apply(&mut engine, viewport, transaction);
    let original = engine.document_checkpoint().unwrap();
    let original_arrow = engine.model.arrow(id(4)).unwrap().clone();
    engine
        .commit_host_strip_edit(
            42,
            ImageStripEdit {
                axis: ImageStripAxis::Columns,
                dividing_line: 25.0,
                offset: 10.0,
                image_bounds_after: DrawRect::new(0.0, 0.0, 110.0, 100.0),
            },
        )
        .unwrap();
    let expanded = engine.document_checkpoint().unwrap();
    assert_eq!(engine.model.text(id(1)).unwrap().center.x, 34.0);
    assert_eq!(engine.model.text(id(3)).unwrap().center.x, 32.0);
    assert_eq!(engine.model.rectangle(id(2)).unwrap().center.x, 68.0);
    assert_eq!(engine.model.element(id(2)).unwrap().meta, locked);
    let mut translated_arrow = original_arrow;
    translated_arrow.x += 10.0;
    translated_arrow.start_binding = None;
    assert_eq!(engine.model.arrow(id(4)).unwrap(), &translated_arrow);
    let lens = engine.model.magnifier(id(5)).unwrap();
    assert_eq!(
        (lens.source_center.x, lens.magnified_center.x),
        (40.0, 26.0)
    );
    assert_eq!(engine.model.pen_filter(id(6)).unwrap().x, 50.0);
    assert_eq!(engine.undo(), Err(ErrorCode::InvalidState));
    assert_eq!(
        engine.travel_host_strip_history(false, 5),
        Err(ErrorCode::InvalidState)
    );
    assert_eq!(engine.document_checkpoint().unwrap(), expanded);
    engine.travel_host_strip_history(false, 0).unwrap();
    assert_eq!(engine.document_checkpoint().unwrap(), original);
    engine.travel_host_strip_history(true, 42).unwrap();
    assert_eq!(engine.document_checkpoint().unwrap(), expanded);

    let mut transaction = Transaction::new("draw after expansion");
    transaction.insert_rectangle(id(7), regular, rectangle(20.0));
    apply(&mut engine, viewport, transaction);
    let mut standalone = Engine::from_serialized_document_session_with_config(
        &engine.serialize_document_session().unwrap(),
        EngineConfig::default(),
    )
    .unwrap();
    standalone.undo().unwrap();
    assert_eq!(standalone.document_checkpoint().unwrap(), expanded);
    assert!(!standalone.history_state().can_undo);
}

#[test]
fn host_strip_crop_keeps_filled_regions_and_remaps_unfilled_detections() {
    let mut engine = Engine::default();
    let viewport = engine.create_viewport(ViewportConfig::default()).unwrap();
    engine
        .set_viewport_active_tool(viewport, ActiveTool::AutoFilter)
        .unwrap();
    let region = |id, category: &str, left, right| AutoFilterRegion {
        id,
        category: category.into(),
        bounds: DrawRect::new(left, 10.0, right, 20.0),
    };
    let original = AutoFilterRegionRecord {
        source_bounds: DrawRect::new(0.0, 0.0, 100.0, 100.0),
        regions: vec![
            region(1, "filled", 34.0, 48.0),
            region(2, "left", 5.0, 30.0),
            region(3, "seam", 25.0, 37.0),
            region(4, "right", 50.0, 70.0),
        ],
    };
    engine
        .set_auto_filter_regions(viewport, Some(original.clone()))
        .unwrap();
    engine
        .fill_auto_filter_category(viewport, "filled")
        .unwrap();
    let (fill_id, before) = engine.model.auto_filter_fill(1).unwrap();
    let before = *before;
    let after_bounds = DrawRect::new(0.0, 0.0, 80.0, 100.0);
    engine
        .commit_host_strip_edit(
            1,
            ImageStripEdit {
                axis: ImageStripAxis::Columns,
                dividing_line: 30.0,
                offset: -20.0,
                image_bounds_after: after_bounds,
            },
        )
        .unwrap();
    assert_eq!(engine.model.auto_filter_fill(1).unwrap().0, fill_id);
    assert_eq!(engine.model.filter(fill_id).unwrap().center.x, 21.0);
    let expected = AutoFilterRegionRecord {
        source_bounds: after_bounds,
        regions: vec![
            region(1, "filled", 14.0, 28.0),
            region(2, "left", 5.0, 30.0),
            region(4, "right", 30.0, 50.0),
        ],
    };
    assert_eq!(engine.auto_filter_regions(), Some(&expected));
    engine.travel_host_strip_history(false, 0).unwrap();
    assert_eq!(engine.auto_filter_regions(), Some(&original));
    assert_eq!(engine.model.filter(fill_id).unwrap(), &before);
    engine.travel_host_strip_history(true, 1).unwrap();
    assert_eq!(engine.auto_filter_regions(), Some(&expected));
}

#[test]
fn host_strip_empty_geometry_is_a_boundary_in_both_serialized_stacks() {
    let mut engine = Engine::default();
    let viewport = engine.create_viewport(ViewportConfig::default()).unwrap();
    let mut create = Transaction::new("create");
    create.insert_rectangle(id(0), ElementMeta::default(), rectangle(70.0));
    apply(&mut engine, viewport, create);
    let mut remove = Transaction::new("delete");
    remove.remove_element(id(0));
    apply(&mut engine, viewport, remove);
    engine
        .commit_host_strip_edit(
            1,
            ImageStripEdit {
                axis: ImageStripAxis::Columns,
                dividing_line: 50.0,
                offset: 20.0,
                image_bounds_after: DrawRect::new(0.0, 0.0, 120.0, 100.0),
            },
        )
        .unwrap();
    let restore = |engine: &Engine| {
        Engine::from_serialized_document_session_with_config(
            &engine.serialize_document_session().unwrap(),
            EngineConfig::default(),
        )
        .unwrap()
    };
    assert!(!restore(&engine).history_state().can_undo);
    let mut later = Transaction::new("after expansion");
    later.insert_rectangle(id(1), ElementMeta::default(), rectangle(90.0));
    apply(&mut engine, viewport, later);
    engine.undo().unwrap();
    engine.travel_host_strip_history(false, 0).unwrap();
    let restored = restore(&engine);
    assert!(!restored.history_state().can_redo);
    assert!(restored.history_state().can_undo);
}

#[test]
fn host_strip_rejects_unrepresentable_masks_only_where_they_overlap_the_image() {
    for rotated in [false, true] {
        let mut engine = Engine::default();
        let viewport = engine.create_viewport(ViewportConfig::default()).unwrap();
        let mut create = Transaction::new("mask");
        if rotated {
            create.insert_filter(
                id(0),
                ElementMeta::default(),
                snow_draw_engine_document::FilterData {
                    center: Point::new(50.0, 50.0),
                    width: 16.0,
                    height: 16.0,
                    rotation: 0.4,
                    ..Default::default()
                },
            );
        } else {
            create.insert_pen_filter(
                id(0),
                ElementMeta::default(),
                PenFilterData {
                    x: 57.0,
                    y: 57.0,
                    stroke_width: 20.0,
                    ..Default::default()
                },
            );
        }
        apply(&mut engine, viewport, create);
        let original = engine.document_checkpoint().unwrap();
        for axis in [ImageStripAxis::Rows, ImageStripAxis::Columns] {
            for offset in [-5.0, 5.0] {
                let image_bounds_after = match axis {
                    ImageStripAxis::Rows => DrawRect::new(0.0, 0.0, 100.0, 100.0 + offset),
                    ImageStripAxis::Columns => DrawRect::new(0.0, 0.0, 100.0 + offset, 100.0),
                };
                let edit = ImageStripEdit {
                    axis,
                    dividing_line: 50.0,
                    offset,
                    image_bounds_after,
                };
                let generation = engine.host_history_generation();
                assert_eq!(
                    engine.commit_host_strip_edit(1, edit),
                    Err(ErrorCode::Unsupported)
                );
                assert_eq!(engine.document_checkpoint().unwrap(), original);
                assert_eq!(engine.host_history_generation(), generation);
                assert_eq!(engine.host_history_state(0), 0);

                for shift in [-80.0, 80.0] {
                    let cross_axis_shift = match axis {
                        ImageStripAxis::Rows => Point::new(shift, 0.0),
                        ImageStripAxis::Columns => Point::new(0.0, shift),
                    };
                    let off_image_edit = ImageStripEdit {
                        image_bounds_after: image_bounds_after.translate(cross_axis_shift),
                        ..edit
                    };
                    engine
                        .commit_host_strip_edit(1, off_image_edit)
                        .expect("a filter outside the image must allow the strip edit");
                    engine.travel_host_strip_history(false, 0).unwrap();
                    assert_eq!(engine.document_checkpoint().unwrap(), original);
                }
            }
        }
    }
}
