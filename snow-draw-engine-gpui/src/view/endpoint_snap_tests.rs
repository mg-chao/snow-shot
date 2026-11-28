use super::*;
use gpui::{TestAppContext, VisualTestContext, size};

#[gpui::test]
fn line_endpoint_marker_tracks_modifiers_and_window_exit_without_mouse_motion(
    cx: &mut TestAppContext,
) {
    let window = cx.open_window(size(px(640.0), px(480.0)), |window, cx| {
        CanvasView::new(CanvasDocument::default(), window, cx).unwrap()
    });
    let view = window.root(cx).unwrap();
    let mut visual = VisualTestContext::from_window(window.into(), cx);
    visual.update(|window, cx| {
        window.activate_window();
        view.update(cx, |view, cx| {
            view.set_tool(draw::ActiveTool::Line, window, cx)
        });
        window.draw(cx).clear(cx);
    });

    let start = point(px(180.0), px(160.0));
    let end = point(px(320.0), px(160.0));
    visual.simulate_event(MouseDownEvent {
        button: MouseButton::Left,
        position: start,
        ..Default::default()
    });
    visual.simulate_event(MouseUpEvent {
        button: MouseButton::Left,
        position: end,
        ..Default::default()
    });
    assert!(view.read_with(&visual, |view, _| {
        view.document.engine().has_document_content()
    }));
    visual.update(|window, cx| {
        view.update(cx, |view, cx| {
            view.set_tool(draw::ActiveTool::Select, window, cx);
            view.set_tool(draw::ActiveTool::Line, window, cx);
        });
        window.draw(cx).clear(cx);
    });
    visual.simulate_mouse_move(end + point(px(0.0), px(6.0)), None, Modifiers::default());

    let has_marker = |visual: &mut VisualTestContext| {
        visual.update(|_, cx| {
            view.update(cx, |view, _| {
                view.prepare_logical_frame().unwrap();
                view.session.scene().overlays().iter().any(|item| {
                    matches!(item, draw::OverlayDisplayItem::Rectangle(rect)
                        if rect.kind == draw::UiShapeKind::BindingHighlight && rect.fill.a == 255)
                })
            })
        })
    };
    assert!(!has_marker(&mut visual));
    let modifiers = visual.update(|_, cx| Modifiers::secondary_key(cx));
    visual.simulate_event(ModifiersChangedEvent {
        modifiers,
        ..Default::default()
    });
    assert!(has_marker(&mut visual));
    visual.simulate_event(ModifiersChangedEvent::default());
    assert!(!has_marker(&mut visual));

    visual.simulate_event(ModifiersChangedEvent {
        modifiers,
        ..Default::default()
    });
    assert!(has_marker(&mut visual));
    visual.update(|window, cx| {
        // The test window reports no native hover. Seed the preceding native pointer sample.
        view.update(cx, |view, _| view.track_canvas_pointer(true));
        if cfg!(target_os = "windows") {
            window.refresh();
            window.draw(cx).clear(cx);
        } else {
            view.update(cx, |view, cx| {
                view.reconcile_window_pointer_hover(false, window, cx);
            });
        }
    });
    assert!(!has_marker(&mut visual));
    visual.simulate_event(ModifiersChangedEvent::default());
    visual.simulate_event(ModifiersChangedEvent {
        modifiers,
        ..Default::default()
    });
    assert!(!has_marker(&mut visual));
}
