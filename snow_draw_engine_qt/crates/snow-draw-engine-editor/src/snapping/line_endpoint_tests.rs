use super::*;
use crate::snapping::EndpointSnapKind;
use snow_draw_engine_core::{
    ColorRgba8,
    arrow::{ArrowType, StrokeStyle},
    canvas_to_view,
};
use snow_draw_engine_document::{ElementMeta, FillStyle};
use snow_draw_engine_interaction::{PointerButtons, PointerDevice};

fn segment(document: &mut DocumentModel, points: &[Point<f64>], meta: ElementMeta) -> ElementId {
    let id = document.peek_next_element_id();
    let line = ArrowData::from_global_points(
        points,
        ColorRgba8 {
            a: 255,
            ..Default::default()
        },
        2.0,
        StrokeStyle::Solid,
        ArrowType::Straight,
        None,
        None,
    )
    .unwrap()
    .into_line(ColorRgba8::default(), FillStyle::Solid);
    let mut insert = Transaction::new("insert line");
    insert.insert_arrow(id, meta, line);
    document.apply_transaction(insert).unwrap();
    id
}

fn line_editor() -> Editor {
    let mut editor = Editor::new(EngineConfig::default()).unwrap();
    editor.set_surface_size(400, 300).unwrap();
    editor.set_active_tool(ActiveTool::Line).unwrap();
    editor
}

fn pointer(
    editor: &mut Editor,
    document: &DocumentModel,
    event_type: PointerEventType,
    point: Point<f64>,
    pressed: bool,
) -> EditorUpdate {
    pointer_with_modifiers(
        editor,
        document,
        event_type,
        point,
        pressed,
        Modifiers {
            ctrl: true,
            ..Default::default()
        },
    )
}

fn pointer_with_modifiers(
    editor: &mut Editor,
    document: &DocumentModel,
    event_type: PointerEventType,
    point: Point<f64>,
    pressed: bool,
    modifiers: Modifiers,
) -> EditorUpdate {
    let position = canvas_to_view(point, &editor.camera(), editor.surface_size());
    editor
        .process_input(
            document,
            InputEvent::Pointer(PointerEvent {
                pointer_id: 1,
                event_type,
                device: PointerDevice::Mouse,
                position,
                button: (event_type != PointerEventType::Move).then_some(PointerButton::Primary),
                buttons: if pressed {
                    PointerButtons(PointerButtons::PRIMARY)
                } else {
                    PointerButtons::default()
                },
                modifiers,
                pressure: None,
                timestamp_ms: 0,
            }),
        )
        .unwrap()
}

fn set_modifiers(editor: &mut Editor, document: &DocumentModel, modifiers: Modifiers) {
    editor
        .process_input(
            document,
            InputEvent::Key(KeyEvent {
                event_type: KeyEventType::KeyUp,
                key_code: KeyCode::Unknown,
                modifiers,
                repeat: false,
            }),
        )
        .unwrap();
}

fn marker(editor: &Editor, document: &DocumentModel) -> Option<Point<f64>> {
    editor.presentation_state(document).endpoint_snap_marker
}

fn line_preview(editor: &Editor, document: &DocumentModel) -> ArrowData {
    let Some(ElementCreationPreview::Arrow(arrow)) =
        editor.presentation_state(document).creation_preview
    else {
        panic!("expected a Line creation preview")
    };
    arrow
}

#[test]
fn line_endpoint_snap_is_off_by_default_and_updates_without_pointer_motion() {
    let mut editor = line_editor();
    let mut document = DocumentModel::new();
    let start = Point::new(-60.0, -40.0);
    let end = Point::new(60.0, 40.0);
    let press = Point::new(-60.0, -33.0);
    let release = Point::new(60.0, 47.0);
    segment(&mut document, &[start, end], ElementMeta::default());
    let ctrl = Modifiers {
        ctrl: true,
        ..Default::default()
    };
    let off = Modifiers::default();

    pointer_with_modifiers(
        &mut editor,
        &document,
        PointerEventType::Move,
        press,
        false,
        off,
    );
    assert_eq!(marker(&editor, &document), None);
    set_modifiers(&mut editor, &document, ctrl);
    assert_eq!(marker(&editor, &document), Some(start));
    set_modifiers(&mut editor, &document, off);
    assert_eq!(marker(&editor, &document), None);
    pointer_with_modifiers(
        &mut editor,
        &document,
        PointerEventType::Down,
        press,
        true,
        off,
    );
    pointer_with_modifiers(
        &mut editor,
        &document,
        PointerEventType::Move,
        release,
        true,
        off,
    );
    assert_eq!(
        line_preview(&editor, &document).global_points(),
        [press, release]
    );
    assert_eq!(marker(&editor, &document), None);
    set_modifiers(&mut editor, &document, ctrl);
    assert_eq!(
        line_preview(&editor, &document).global_points(),
        [press, end]
    );
    assert_eq!(marker(&editor, &document), Some(end));
    set_modifiers(&mut editor, &document, off);
    assert_eq!(
        line_preview(&editor, &document).global_points(),
        [press, release]
    );
    assert_eq!(marker(&editor, &document), None);

    let update = pointer_with_modifiers(
        &mut editor,
        &document,
        PointerEventType::Up,
        release,
        false,
        off,
    );
    let Some(EditorCommand::ApplyTransaction(command)) = update.command else {
        panic!("expected a new Line")
    };
    let id = document.peek_next_element_id();
    document.apply_transaction(command.transaction).unwrap();
    assert_eq!(
        document.arrow(id).unwrap().global_points(),
        [press, release]
    );
}

#[test]
fn line_endpoint_snap_latches_the_start_without_binding_it_to_a_shape() {
    let mut editor = line_editor();
    let mut document = DocumentModel::new();
    let start = Point::new(-60.0, 10.0);
    let end = Point::new(65.0, 30.0);
    let original = segment(
        &mut document,
        &[start, Point::new(-160.0, -20.0)],
        ElementMeta::default(),
    );
    let (rectangle, _) = editor.preview_rectangle_with_snapping(
        &document,
        Point::new(-62.0, 0.0),
        Point::new(-20.0, 40.0),
        Modifiers::default(),
    );
    let mut insert = Transaction::new("rectangle by snapped start");
    insert.insert_rectangle(
        document.peek_next_element_id(),
        ElementMeta::default(),
        rectangle.unwrap(),
    );
    document.apply_transaction(insert).unwrap();

    pointer(
        &mut editor,
        &document,
        PointerEventType::Down,
        Point::new(-59.0, 12.0),
        true,
    );
    let off = Modifiers::default();
    set_modifiers(&mut editor, &document, off);
    pointer_with_modifiers(
        &mut editor,
        &document,
        PointerEventType::Move,
        end,
        true,
        off,
    );
    assert_eq!(
        line_preview(&editor, &document).global_points(),
        [start, end]
    );
    let update = pointer_with_modifiers(
        &mut editor,
        &document,
        PointerEventType::Up,
        end,
        false,
        off,
    );
    let Some(EditorCommand::ApplyTransaction(command)) = update.command else {
        panic!("expected a new Line")
    };
    let id = document.peek_next_element_id();
    document.apply_transaction(command.transaction).unwrap();
    let line = document.arrow(id).unwrap();
    assert_eq!(line.global_points(), [start, end]);
    assert!(line.bound_element_ids().is_empty());
    assert_eq!(document.arrow(original).unwrap().start(), start);
}

#[test]
fn line_endpoint_snap_with_shift_uses_the_current_ray_for_creation_and_edit() {
    let ctrl_shift = Modifiers {
        ctrl: true,
        shift: true,
        ..Default::default()
    };
    for editing in [false, true] {
        let mut editor = line_editor();
        let mut document = DocumentModel::new();
        let origin = Point::new(0.0, 0.0);
        let eligible = Point::new(32.0, 0.0);
        let off_angle = Point::new(32.0, 32.0 * (std::f64::consts::PI / 12.0).tan());
        let pointer_position = Point::new(33.0, 4.32);
        assert!(
            point_distance(pointer_position, off_angle)
                < point_distance(pointer_position, eligible)
        );
        let target = segment(
            &mut document,
            &[eligible, Point::new(80.0, -30.0)],
            ElementMeta::default(),
        );
        segment(
            &mut document,
            &[off_angle, Point::new(80.0, 40.0)],
            ElementMeta::default(),
        );
        let (line, press, expected) = if editing {
            let first = Point::new(-60.0, 12.0);
            let end = Point::new(-18.0, 32.0);
            let line = segment(&mut document, &[first, origin, end], ElementMeta::default());
            editor.select_element(&document, line).unwrap();
            (line, end, vec![first, origin, eligible])
        } else {
            (
                document.peek_next_element_id(),
                origin,
                vec![origin, eligible],
            )
        };
        pointer_with_modifiers(
            &mut editor,
            &document,
            PointerEventType::Down,
            press,
            true,
            ctrl_shift,
        );
        pointer_with_modifiers(
            &mut editor,
            &document,
            PointerEventType::Move,
            pointer_position,
            true,
            ctrl_shift,
        );
        let preview = |editor: &Editor, document: &DocumentModel| {
            if editing {
                editor.presentation_state(document).preview_arrows[0]
                    .arrow
                    .clone()
            } else {
                line_preview(editor, document)
            }
        };
        assert_eq!(marker(&editor, &document), Some(eligible));
        assert_eq!(preview(&editor, &document).global_points(), expected);

        let mut hide = Transaction::new("hide the only endpoint on the current ray");
        hide.update_element_meta(
            target,
            ElementMeta {
                visible: false,
                ..Default::default()
            },
        );
        document.apply_transaction(hide).unwrap();
        assert_eq!(marker(&editor, &document), None);
        pointer_with_modifiers(
            &mut editor,
            &document,
            PointerEventType::Move,
            pointer_position,
            true,
            ctrl_shift,
        );
        assert_eq!(marker(&editor, &document), None);
        assert_eq!(preview(&editor, &document).end(), Point::new(33.0, 0.0));
        let mut show = Transaction::new("restore the eligible endpoint");
        show.update_element_meta(target, ElementMeta::default());
        document.apply_transaction(show).unwrap();
        pointer_with_modifiers(
            &mut editor,
            &document,
            PointerEventType::Move,
            pointer_position,
            true,
            ctrl_shift,
        );
        assert_eq!(marker(&editor, &document), Some(eligible));

        let shift = Modifiers {
            shift: true,
            ..Default::default()
        };
        set_modifiers(&mut editor, &document, shift);
        assert_eq!(marker(&editor, &document), None);
        assert_eq!(preview(&editor, &document).end(), Point::new(33.0, 0.0));
        set_modifiers(&mut editor, &document, ctrl_shift);
        assert_eq!(marker(&editor, &document), Some(eligible));
        let update = pointer_with_modifiers(
            &mut editor,
            &document,
            PointerEventType::Up,
            pointer_position,
            false,
            ctrl_shift,
        );
        let Some(EditorCommand::ApplyTransaction(command)) = update.command else {
            panic!("expected a Line placement")
        };
        document.apply_transaction(command.transaction).unwrap();
        assert_eq!(document.arrow(line).unwrap().global_points(), expected);
        assert_eq!(document.arrow(target).unwrap().start(), eligible);
        assert_eq!(marker(&editor, &document), None);
    }
}

#[test]
fn line_endpoint_snap_applies_to_both_ends_when_drawing() {
    let endpoints = [Point::new(-60.0, -40.0), Point::new(60.0, 40.0)];
    for [start, end] in [endpoints, [endpoints[1], endpoints[0]]] {
        let mut document = DocumentModel::new();
        let mut editor = line_editor();
        let target = segment(&mut document, &endpoints, ElementMeta::default());
        let (rectangle, _) = editor.preview_rectangle_with_snapping(
            &document,
            Point::new(55.0, 0.0),
            Point::new(110.0, 100.0),
            Modifiers::default(),
        );
        let mut insert = Transaction::new("insert rectangle by line endpoint");
        insert.insert_rectangle(
            document.peek_next_element_id(),
            ElementMeta::default(),
            rectangle.unwrap(),
        );
        document.apply_transaction(insert).unwrap();
        let id = document.peek_next_element_id();
        let press = Point::new(start.x, start.y + 2.0);
        let release = Point::new(end.x + 4.0, end.y + 4.0);

        pointer(&mut editor, &document, PointerEventType::Down, press, true);
        pointer(
            &mut editor,
            &document,
            PointerEventType::Move,
            release,
            true,
        );
        let Some(ElementCreationPreview::Arrow(preview)) =
            editor.presentation_state(&document).creation_preview
        else {
            panic!("drawing from a line endpoint should preview a new line");
        };
        assert_eq!(preview.global_points(), [start, end]);
        assert!(preview.bound_element_ids().is_empty());

        let update = pointer(&mut editor, &document, PointerEventType::Up, release, false);
        let Some(EditorCommand::ApplyTransaction(command)) = update.command else {
            panic!("releasing should create the snapped line");
        };
        document.apply_transaction(command.transaction).unwrap();
        assert_eq!(document.arrow(id).unwrap().global_points(), [start, end]);
        assert_eq!(document.arrow(target).unwrap().global_points(), endpoints);
    }
}

#[test]
fn line_endpoint_snap_persists_when_finishing_with_clicks() {
    let mut document = DocumentModel::new();
    let mut editor = line_editor();
    let end = Point::new(60.0, 40.0);
    segment(
        &mut document,
        &[end, Point::new(100.0, 80.0)],
        ElementMeta::default(),
    );
    let id = document.peek_next_element_id();
    let start = Point::new(-60.0, -40.0);
    let near_end = Point::new(end.x + 8.0, end.y);
    for point in [start, near_end] {
        pointer(&mut editor, &document, PointerEventType::Down, point, true);
        assert!(
            pointer(&mut editor, &document, PointerEventType::Up, point, false)
                .command
                .is_none()
        );
    }
    set_modifiers(&mut editor, &document, Modifiers::default());
    assert_eq!(
        editor.presentation_state(&document).endpoint_snap_marker,
        None
    );
    let update = pointer_with_modifiers(
        &mut editor,
        &document,
        PointerEventType::DoubleClick,
        near_end,
        true,
        Modifiers::default(),
    );
    let Some(EditorCommand::ApplyTransaction(command)) = update.command else {
        panic!("double-clicking at the snap radius should finish the line");
    };
    document.apply_transaction(command.transaction).unwrap();
    assert_eq!(document.arrow(id).unwrap().global_points(), [start, end]);
}

#[test]
fn line_endpoint_snap_confirms_a_nearby_click_after_grid_snapping_resumes() {
    let mut document = DocumentModel::new();
    let mut editor = line_editor();
    editor
        .set_grid_config(snow_draw_engine_core::GridConfig {
            enabled: true,
            size: 50.0,
        })
        .unwrap();
    let start = Point::new(-100.0, -100.0);
    let end = Point::new(60.0, 40.0);
    let snap_click = Point::new(60.0, 41.0);
    segment(
        &mut document,
        &[end, Point::new(100.0, 80.0)],
        ElementMeta::default(),
    );
    let id = document.peek_next_element_id();
    for point in [start, snap_click] {
        pointer(&mut editor, &document, PointerEventType::Down, point, true);
        assert!(
            pointer(&mut editor, &document, PointerEventType::Up, point, false)
                .command
                .is_none()
        );
    }
    assert_eq!(
        line_preview(&editor, &document).global_points(),
        [start, end]
    );
    let off = Modifiers::default();
    set_modifiers(&mut editor, &document, off);

    let update = pointer_with_modifiers(
        &mut editor,
        &document,
        PointerEventType::DoubleClick,
        Point::new(61.0, 41.0),
        true,
        off,
    );
    let Some(EditorCommand::ApplyTransaction(command)) = update.command else {
        panic!("a slight click offset should still confirm the snapped endpoint");
    };
    document.apply_transaction(command.transaction).unwrap();
    assert_eq!(document.arrow(id).unwrap().global_points(), [start, end]);
}

#[test]
fn line_endpoint_snap_applies_to_each_dragged_handle() {
    let mut document = DocumentModel::new();
    let mut editor = line_editor();
    let endpoints = [Point::new(-60.0, 30.0), Point::new(60.0, 30.0)];
    let original = [Point::new(-60.0, -40.0), Point::new(60.0, -40.0)];
    segment(&mut document, &endpoints, ElementMeta::default());
    let id = segment(&mut document, &original, ElementMeta::default());
    editor.select_element(&document, id).unwrap();

    let mut expected = original;
    for (index, endpoint) in endpoints.into_iter().enumerate() {
        let press = original[index];
        let release = Point::new(endpoint.x + 4.0, endpoint.y + 4.0);
        expected[index] = endpoint;

        pointer(&mut editor, &document, PointerEventType::Down, press, true);
        pointer(
            &mut editor,
            &document,
            PointerEventType::Move,
            release,
            true,
        );
        let preview = editor.presentation_state(&document).preview_arrows;
        assert_eq!(preview[0].arrow.global_points(), expected);

        let update = pointer(&mut editor, &document, PointerEventType::Up, release, false);
        let Some(EditorCommand::ApplyTransaction(command)) = update.command else {
            panic!("releasing should update the dragged endpoint");
        };
        document.apply_transaction(command.transaction).unwrap();
        assert_eq!(document.arrow(id).unwrap().global_points(), expected);
    }

    let press = endpoints[1];
    let release = Point::new(press.x + 2.0, press.y - 3.0);
    pointer(&mut editor, &document, PointerEventType::Down, press, true);
    pointer(
        &mut editor,
        &document,
        PointerEventType::Move,
        release,
        true,
    );
    assert!(
        pointer(&mut editor, &document, PointerEventType::Up, release, false)
            .command
            .is_none()
    );
}

#[test]
fn line_endpoint_snap_uses_nearest_visible_endpoint_in_screen_radius() {
    let mut document = DocumentModel::new();
    let mut editor = line_editor();
    editor
        .set_camera(Camera {
            zoom: 2.0,
            ..editor.camera()
        })
        .unwrap();
    let nearer = Point::new(13.0, 20.0);
    let source = Point::new(10.0, 20.0);
    let visible = segment(
        &mut document,
        &[nearer, Point::new(70.0, 20.0)],
        ElementMeta::default(),
    );
    segment(
        &mut document,
        &[Point::new(6.0, 20.0), Point::new(0.0, 50.0)],
        ElementMeta::default(),
    );
    segment(
        &mut document,
        &[source, Point::new(0.0, 20.0)],
        ElementMeta {
            visible: false,
            ..ElementMeta::default()
        },
    );

    let nearest = |point, excluded| {
        editor
            .nearby_endpoint(&document, point, EndpointSnapKind::Line, excluded, |_| true)
            .map(|endpoint| endpoint.point)
    };
    assert_eq!(nearest(source, None), Some(nearer));
    assert_eq!(nearest(source, Some(visible)), Some(Point::new(6.0, 20.0)));
    assert_eq!(nearest(Point::new(10.0, 23.0), None), None);
    assert_eq!(nearest(Point::new(40.0, 20.0), None), None);
}
