#include "../src/platform/macos/windowcursorcoordinator.h"
#include "../src/platform/macos/windowcursorcoordinator_p.h"

#include <QAbstractEventDispatcher>
#include <QApplication>
#include <QDialog>
#include <QEventLoop>
#include <QMouseEvent>
#include <QScopedValueRollback>
#include <QTimer>
#include <QtGui/private/qhighdpiscaling_p.h>
#include <qpa/qwindowsysteminterface.h>
#include <cstdlib>
#include <iostream>
#include <memory>

namespace {
using snow_shot::platform::macos::detail::WindowCursorCoordinator;

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

void drain() {
    for (int turn = 0; turn != 3; ++turn) {
        QCoreApplication::sendPostedEvents();
        QCoreApplication::processEvents();
    }
}

void notify(QObject* receiver, QEvent::Type type) {
    QEvent event(type);
    QCoreApplication::sendEvent(receiver, &event);
}

void mouse(QWidget& widget, QEvent::Type type, Qt::MouseButton button, Qt::MouseButtons buttons) {
    QMouseEvent event(type, QPointF(10, 10), QPointF(widget.mapToGlobal(QPoint(10, 10))), button,
                      buttons, Qt::NoModifier);
    QCoreApplication::sendEvent(&widget, &event);
}

class Surface final : public QWidget {
  public:
    void releaseSurface() {
        destroy();
    }
};

struct Fixture {
    bool active = true;
    bool suspended = false;
    bool inputEnabled = true;
    QPointer<QWidget> hovered;
    QPointer<QWidget> grabber;
    QPointer<QWidget> applied;
    bool grabbed = false;
    int applications = 0;
    int hitTests = 0;
    WindowCursorCoordinator coordinator{{[this] { return active; },
                                         [this] { return suspended; },
                                         [this](std::optional<QPointF>) -> QWidget* {
                                             ++hitTests;
                                             return hovered;
                                         },
                                         [this]() -> QWidget* { return grabber; },
                                         [this](QWidget*) { return inputEnabled; },
                                         [this](QWidget* window, bool duringGrab) {
                                             applied = window;
                                             grabbed = duringGrab;
                                             ++applications;
                                         },
                                         {}}};

    void reset() {
        drain();
        applied.clear();
        applications = 0;
        hitTests = 0;
    }
    void refresh() {
        coordinator.invalidateHover();
        drain();
    }
};

void registrationAndPooling() {
    Fixture f;
    QWidget root, other, popup;
    f.coordinator.addWindow(&root);
    f.coordinator.addWindow(&root);
    drain();
    require(root.internalWinId() == 0, "registration must not materialize prewarmed windows");
    root.show();
    other.show();
    popup.show();
    f.hovered = &root;
    f.reset();
    for (int i = 0; i != 30; ++i)
        root.setCursor(i % 2 ? Qt::CrossCursor : Qt::IBeamCursor);
    drain();
    require(f.applications == 1 && f.hitTests == 1 && f.applied == &root,
            "cursor changes and repeated registration must coalesce to one native update");
    f.reset();
    drain();
    require(f.hitTests == 0, "idle event processing must not poll native hit testing");

    popup.windowHandle()->setTransientParent(root.windowHandle());
    f.hovered = &popup;
    f.refresh();
    require(f.applied == &popup, "transient descendants inherit cursor management");
    f.reset();
    popup.windowHandle()->setTransientParent(other.windowHandle());
    drain();
    require(f.applications == 0, "pooled controls must stop inheriting a previous owner");
    f.coordinator.addWindow(&other);
    drain();
    require(f.applied == &popup, "a new registered owner must manage the pooled control");

    QWidget nested(&root, Qt::Tool);
    nested.show();
    f.hovered = &nested;
    f.refresh();
    require(f.applied == &nested, "QWidget window ownership also defines descendants");
    QWidget unrelated;
    unrelated.show();
    f.reset();
    nested.windowHandle()->setTransientParent(unrelated.windowHandle());
    drain();
    require(f.applications == 0, "live transient ownership must supersede a stale QObject parent");
    f.hovered = &unrelated;
    f.reset();
    f.refresh();
    require(f.applications == 0, "unrelated foreground windows must not be overwritten");
}

void inputAndLifecycle() {
    Fixture f;
    Surface root;
    root.show();
    f.coordinator.addWindow(&root);
    f.hovered = &root;
    f.reset();
    root.setAttribute(Qt::WA_TransparentForMouseEvents);
    f.refresh();
    require(f.applications == 0, "Qt mouse-transparent surfaces cannot own the cursor");
    root.setAttribute(Qt::WA_TransparentForMouseEvents, false);
    root.windowHandle()->setFlag(Qt::WindowTransparentForInput);
    f.refresh();
    require(f.applications == 0, "recapture transparency must surrender cursor ownership");
    root.windowHandle()->setFlag(Qt::WindowTransparentForInput, false);
    f.inputEnabled = false;
    f.refresh();
    require(f.applications == 0, "native click-through and recording pass-through must be honored");
    f.inputEnabled = true;
    notify(root.windowHandle(), QEvent::WindowBlocked);
    f.refresh();
    require(f.applications == 0, "modal-blocked windows cannot update the cursor");
    notify(root.windowHandle(), QEvent::WindowUnblocked);
    drain();
    require(f.applied == &root, "modal completion reconciles the stationary pointer");

    f.reset();
    f.suspended = true;
    f.refresh();
    require(f.applications == 0, "native menu and file-panel tracking must retain the cursor");
    f.suspended = false;
    root.hide();
    f.refresh();
    require(f.applications == 0, "hidden windows cannot apply their cursor");
    root.releaseSurface();
    f.refresh();
    require(f.applications == 0 && root.internalWinId() == 0,
            "pending work cannot revive a destroyed native surface");
    root.show();
    drain();
    require(f.applied == &root, "registration survives native surface recreation");

    auto temporary = std::make_unique<QWidget>();
    temporary->show();
    f.coordinator.addWindow(temporary.get());
    f.hovered = temporary.get();
    f.reset();
    temporary->setCursor(Qt::CrossCursor);
    temporary.reset();
    drain();
    require(f.applications == 0, "destroyed targets cancel pending native updates");
}

void nativeEnter(QWidget& window, const QPoint& global) {
    auto* surface = window.windowHandle();
    QWindowSystemInterface::handleEnterEvent<QWindowSystemInterface::SynchronousDelivery>(
        surface, QHighDpi::toNativeLocalPosition(window.mapFromGlobal(global), surface),
        QHighDpi::toNativePixels(global, surface));
}

void nativeLeave(QWidget& window) {
    QWindowSystemInterface::handleLeaveEvent<QWindowSystemInterface::SynchronousDelivery>(
        window.windowHandle());
}

void nativeMove(QWindow* surface, const QPointF& global) {
    QWindowSystemInterface::handleMouseEvent<QWindowSystemInterface::SynchronousDelivery>(
        surface, 1234, QHighDpi::toNativeLocalPosition(surface->mapFromGlobal(global), surface),
        QHighDpi::toNativePixels(global, surface), Qt::NoButton, Qt::NoButton, QEvent::MouseMove,
        Qt::ShiftModifier);
}

void movePointer(QWidget& window, const QPoint& global, Qt::MouseButtons buttons = Qt::NoButton) {
    QMouseEvent move(QEvent::MouseMove, window.mapFromGlobal(global), global, Qt::NoButton, buttons,
                     Qt::NoModifier);
    QCoreApplication::sendEvent(window.windowHandle(), &move);
}

class HoverEvents final : public QObject {
  public:
    int enters = 0;
    int leaves = 0;
    int moves = 0;
    bool rejectEnter = false;

    bool eventFilter(QObject*, QEvent* event) override {
        if (event->type() == QEvent::MouseMove)
            ++moves;
        if (event->type() == QEvent::Leave)
            ++leaves;
        if (event->type() == QEvent::Enter) {
            ++enters;
            return rejectEnter;
        }
        return false;
    }
};

void checkModalHover(QWidget& window, QWidget& canvas) {
    HoverEvents events;
    canvas.installEventFilter(&events);
    QDialog dialog(&window);
    dialog.setWindowModality(Qt::ApplicationModal);
    dialog.setGeometry(450, 350, 180, 120);
    dialog.show();
    drain();
    require(QApplication::activeModalWidget() == &dialog && !canvas.underMouse() &&
                !window.underMouse() && events.leaves == 1,
            "Qt's leave before WindowBlocked must clear canvas hover even without pointer motion");
    dialog.hide();
    drain();
    require(canvas.underMouse() && events.enters == 1 &&
                window.windowHandle()->cursor() == canvas.cursor(),
            "closing the modal must restore the stationary canvas cursor");
}

void maskedToolbarHover() {
    Fixture f;
    QWidget window, canvas(&window), toolbar;
    window.setGeometry(50, 50, 300, 200);
    canvas.setGeometry(window.rect());
    canvas.setCursor(Qt::CrossCursor);
    toolbar.setGeometry(100, 100, 160, 90);
    toolbar.setMask(QRegion(0, 0, 160, 40) + QRegion(0, 50, 100, 40));
    window.show();
    toolbar.show();
    toolbar.windowHandle()->setTransientParent(window.windowHandle());
    f.coordinator.addWindow(&window);

    const QPoint gap = toolbar.mapToGlobal(QPoint(60, 45));
    QCursor::setPos(gap);
    f.hovered = &window;
    f.reset();
    nativeEnter(window, gap);
    require(canvas.underMouse() && window.windowHandle()->cursor() == canvas.cursor(),
            "entering the canvas must select its non-native child cursor");
    HoverEvents events;
    toolbar.windowHandle()->installEventFilter(&events);
    // Cocoa tracks the entire toolbar frame, even where the window mask lets
    // input through. Qt can dispatch these after the real canvas move.
    nativeLeave(window);
    require(canvas.underMouse() && window.windowHandle()->cursor() == canvas.cursor(),
            "a false leave must not briefly publish the arrow");
    nativeEnter(toolbar, gap);
    movePointer(toolbar, gap);
    // A queued tracking event may still report a visible row after the
    // pointer has crossed into the gap.
    const QPoint button = toolbar.mapToGlobal(QPoint(60, 20));
    nativeEnter(toolbar, button);
    drain();
    require(events.enters == 0 && events.moves == 0 && !toolbar.underMouse() &&
                canvas.underMouse() && window.windowHandle()->cursor() == canvas.cursor(),
            "the toolbar gap cannot take hover or reset the canvas cursor");
    canvas.setCursor(Qt::IBeamCursor);
    drain();
    require(window.windowHandle()->cursor() == canvas.cursor(),
            "subsequent cursor changes must reach the window without another native enter");
    checkModalHover(window, canvas);

    f.hovered = &toolbar;
    QCursor::setPos(button);
    drain();
    nativeEnter(toolbar, button);
    drain();
    require(toolbar.underMouse() && !canvas.underMouse() && f.applied == &toolbar,
            "a visible toolbar row still receives a real hover transition");
    events.moves = 0;
    movePointer(toolbar, gap, Qt::LeftButton);
    require(events.moves == 1, "the mask must not consume a drag across the gap");
}

void movesAboveToolbarContent(bool nativeCanvas) {
    Fixture f;
    QWidget window, toolbar;
    struct Canvas final : QWidget {
        using QWidget::QWidget;
        int moves = 0;
        QPointF lastPosition;
        void mouseMoveEvent(QMouseEvent* event) override {
            ++moves;
            lastPosition = event->position();
            const QPointF scene = windowHandle() ? lastPosition : mapTo(window(), lastPosition);
            require(event->globalPosition() == mapToGlobal(lastPosition) &&
                        event->scenePosition() == scene &&
                        event->modifiers() == Qt::ShiftModifier && event->timestamp() == 1234,
                    "the canvas must receive the original move in its own coordinates");
        }
    } canvas(&window);
    window.setGeometry(50, 50, 300, 200);
    canvas.setGeometry(8, 12, 280, 180);
    canvas.setAttribute(Qt::WA_NativeWindow, nativeCanvas);
    canvas.setMouseTracking(true);
    toolbar.setGeometry(100, 100, 160, 90);
    toolbar.setMask(QRegion(0, 50, 160, 40));
    window.show();
    toolbar.show();
    toolbar.windowHandle()->setTransientParent(window.windowHandle());
    f.coordinator.addWindow(&window);
    f.hovered = &window;
    drain();
    require(bool(canvas.windowHandle()) == nativeCanvas,
            "the fixture must exercise both native and non-native canvas dispatch");

    // The same sample can reach Cocoa's two tracking areas in either order.
    // Qt discards the second move at the same global position.
    QWindow* underlying = nativeCanvas ? canvas.windowHandle() : window.windowHandle();
    QWindow* frame = toolbar.windowHandle();
    int expected = 0;
    const auto checkMove = [&](QPointF point, QWindow* first, QWindow* second) {
        const QPointF global = toolbar.mapToGlobal(point);
        nativeMove(first, global);
        nativeMove(second, global);
        ++expected;
        require(canvas.moves == expected && canvas.lastPosition == canvas.mapFromGlobal(global),
                "every move above the toolbar must reach the canvas exactly once");
    };
    checkMove({45.5, 20.25}, frame, underlying);
    checkMove({46, 25.5}, underlying, frame);
    checkMove({48.25, 32}, frame, underlying);
    f.hovered = &toolbar;
    nativeMove(frame, toolbar.mapToGlobal(QPoint(45, 60)));
    f.hovered = &window;
    f.grabber = &toolbar;
    nativeMove(frame, toolbar.mapToGlobal(QPoint(45, 30)));
    f.grabber.clear();
    notify(underlying, QEvent::WindowBlocked);
    nativeMove(frame, toolbar.mapToGlobal(QPoint(45, 25)));
    require(canvas.moves == expected,
            "toolbar content, mouse grabs and blocked windows must retain normal routing");
}

struct NativeCanvasUnderToolbar {
    Fixture f;
    QWidget window, canvas{&window}, toolbar, button{&toolbar};
    HoverEvents canvasEvents, buttonEvents;
    QPoint row, gap;

    NativeCanvasUnderToolbar() {
        QCursor::setPos(QPoint(10, 10));
        drain();
        window.setGeometry(50, 50, 300, 200);
        canvas.setGeometry(8, 12, 280, 180);
        canvas.setAttribute(Qt::WA_NativeWindow);
        canvas.setMouseTracking(true);
        toolbar.setGeometry(100, 100, 160, 90);
        button.setGeometry(0, 50, 160, 40);
        toolbar.setMask(button.geometry());
        window.show();
        toolbar.show();
        toolbar.windowHandle()->setTransientParent(window.windowHandle());
        f.coordinator.addWindow(&window);
        drain();

        row = button.mapToGlobal(button.rect().center());
        gap = toolbar.mapToGlobal(QPoint(60, 30));
        f.hovered = &window;
        nativeEnter(canvas, canvas.mapToGlobal(QPoint(30, 30)));
        nativeLeave(canvas);
        f.hovered = &toolbar;
        QCursor::setPos(row);
        drain();
        require(button.underMouse() && !canvas.underMouse(), "the toolbar must start with hover");
        canvas.installEventFilter(&canvasEvents);
        button.installEventFilter(&buttonEvents);
    }

    void moveThroughGap() {
        f.hovered = &window;
        // Set the live pointer, then deliver the toolbar sample synchronously
        // before the offscreen platform's own move at the same position.
        QCursor::setPos(gap);
        nativeMove(toolbar.windowHandle(), gap);
    }
};

void modalEndsForwardedHover() {
    NativeCanvasUnderToolbar s;
    s.moveThroughGap();
    require(s.canvas.underMouse() && s.canvasEvents.enters == 1 && s.canvasEvents.moves == 1 &&
                !s.button.underMouse() && s.buttonEvents.leaves == 1,
            "a toolbar-only move must transfer hover to the native canvas before dispatch");

    // Qt sends its pre-block leave to the current QWindow before any queued repair.
    QDialog dialog(&s.window);
    dialog.setWindowModality(Qt::ApplicationModal);
    dialog.setGeometry(450, 350, 180, 120);
    dialog.show();
    require(!s.canvas.underMouse() && !s.window.underMouse() && s.canvasEvents.leaves == 1,
            "a modal must end the forwarded native canvas hover immediately");
    dialog.hide();
    drain();
    require(s.canvas.underMouse() && s.canvasEvents.enters == 2 && s.canvasEvents.moves == 1,
            "closing the modal must restore native hover without replaying the move");
}

void toolbarReclaimsForwardedHover() {
    NativeCanvasUnderToolbar s;
    s.moveThroughGap();
    drain();
    // Both tracking areas may report the transition after the forwarded move.
    nativeLeave(s.toolbar);
    nativeEnter(s.canvas, s.gap);
    nativeEnter(s.toolbar, s.gap);
    drain();
    require(s.canvas.underMouse() && s.canvasEvents.enters == 1 && !s.canvasEvents.leaves &&
                s.canvasEvents.moves == 1 && !s.buttonEvents.enters,
            "late tracking events must not restart the native canvas hover");

    s.f.hovered = &s.toolbar;
    nativeEnter(s.toolbar, s.row);
    QCursor::setPos(s.row);
    nativeMove(s.toolbar.windowHandle(), s.row);
    nativeLeave(s.canvas);
    drain();
    require(!s.canvas.underMouse() && !s.window.underMouse() && s.canvasEvents.leaves == 1 &&
                s.button.underMouse() && s.buttonEvents.enters == 1,
            "returning to the toolbar must end the native canvas hover exactly once");
}

void canvasHiddenDuringForwardedEnter() {
    NativeCanvasUnderToolbar s;
    struct HideOnEnter final : QObject {
        bool eventFilter(QObject* watched, QEvent* event) override {
            if (event->type() == QEvent::Enter)
                static_cast<QWidget*>(watched)->hide();
            return false;
        }
    } hide;
    s.canvas.installEventFilter(&hide);
    s.moveThroughGap();
    drain();
    require(s.canvas.isHidden() && s.canvasEvents.enters == 1 && !s.canvasEvents.moves,
            "a canvas hidden by its enter handler must not receive the pending move");
}

void toolbarGapOverDesktop() {
    Fixture f;
    QCursor::setPos(QPoint(10, 10));
    drain();
    QWidget toolbar, button(&toolbar);
    toolbar.setGeometry(100, 100, 160, 90);
    button.setGeometry(0, 0, 160, 40);
    button.setCursor(Qt::PointingHandCursor);
    toolbar.setMask(QRegion(button.geometry()) + QRegion(0, 50, 100, 40));
    f.coordinator.addWindow(&toolbar);
    toolbar.show();
    drain();

    const QPoint row = button.mapToGlobal(button.rect().center());
    const QPoint gap = toolbar.mapToGlobal(QPoint(60, 45));
    f.hovered = &toolbar;
    QCursor::setPos(row);
    drain();
    require(button.underMouse() && toolbar.windowHandle()->cursor() == button.cursor(),
            "the toolbar button must initially own hover");
    HoverEvents events;
    button.installEventFilter(&events);
    f.reset();
    // Within one rectangular tracking area Cocoa can report only a move.
    // No underlying Qt window will send an enter on the desktop's behalf.
    f.hovered.clear();
    QCursor::setPos(gap);
    movePointer(toolbar, gap);
    drain();
    require(!button.underMouse() && !toolbar.underMouse() && events.leaves == 1 && !events.enters &&
                !f.applications,
            "a gap over the desktop must end toolbar hover exactly once");

    f.hovered = &toolbar;
    QCursor::setPos(row);
    drain();
    require(button.underMouse() && events.enters == 1 && events.leaves == 1 &&
                toolbar.windowHandle()->cursor() == button.cursor(),
            "moving back from the gap must re-enter the button without a native enter");
    movePointer(toolbar, gap);
    drain();
    require(button.underMouse() && events.leaves == 1 && events.enters == 1,
            "a delayed gap move must not end the current button hover");

    // Qt may consume a queued enter for the same frame while delivering the leave.
    f.hovered.clear();
    QCursor::setPos(gap);
    auto* surface = toolbar.windowHandle();
    QWindowSystemInterface::handleEnterEvent<QWindowSystemInterface::AsynchronousDelivery>(
        surface, QHighDpi::toNativeLocalPosition(toolbar.mapFromGlobal(gap), surface),
        QHighDpi::toNativePixels(gap, surface));
    drain();
    require(!toolbar.underMouse() && !button.underMouse() && events.leaves == 2,
            "a queued masked enter must not leave the toolbar frame hovered");
    f.hovered = &toolbar;
    QCursor::setPos(row);
    drain();
    require(toolbar.underMouse() && button.underMouse() && events.enters == 2,
            "returning after a queued masked enter must enter the row once");
}

void missingCanvasEnter() {
    Fixture f;
    QWidget window, canvas(&window);
    window.setGeometry(50, 50, 300, 200);
    canvas.setGeometry(window.rect());
    canvas.setMouseTracking(true);
    canvas.setCursor(Qt::CrossCursor);
    window.show();
    f.coordinator.addWindow(&window);
    const QPoint point = canvas.mapToGlobal(canvas.rect().center());
    QCursor::setPos(point);
    f.hovered = &window;
    f.reset();
    nativeEnter(window, point);
    f.inputEnabled = false;
    notify(window.windowHandle(), QEvent::Leave);
    drain();
    require(!canvas.underMouse(), "click-through must allow the canvas to lose hover");
    // A transparent full-screen surface can resume receiving moves without
    // another enter. Qt still resolves child cursor changes against the parent.
    f.inputEnabled = true;
    movePointer(window, point);
    drain();
    require(canvas.underMouse() && window.windowHandle()->cursor() == canvas.cursor(),
            "an unchanged canvas cursor must recover after a missing native enter");
    canvas.setCursor(Qt::ClosedHandCursor);
    drain();
    require(window.windowHandle()->cursor() == canvas.cursor(),
            "the repaired hover must route later tool changes to the native window");

    f.hovered.clear();
    notify(window.windowHandle(), QEvent::Leave);
    HoverEvents events;
    events.rejectEnter = true;
    window.windowHandle()->installEventFilter(&events);
    f.hovered = &window;
    f.reset();
    drain();
    require(events.enters == 1 && f.hitTests == 0,
            "a rejected enter must not create a self-sustaining refresh loop");
    canvas.setCursor(Qt::IBeamCursor);
    f.coordinator.invalidateCursor();
    drain();
    require(events.enters == 1 && f.hitTests == 1,
            "cursor changes must recheck ownership without another hover repair");
    events.rejectEnter = false;
    canvas.setCursor(Qt::CrossCursor);
    f.coordinator.invalidateHover();
    drain();
    require(events.enters == 2 && canvas.underMouse(),
            "a coalesced ownership change must still repair the hover");
}

struct StationaryPointer {
    Fixture f;
    QWidget window, canvas{&window}, control{&window};
    QPoint point;

    StationaryPointer() {
        QCursor::setPos(QPoint(10, 10));
        drain();
        window.setGeometry(50, 50, 300, 200);
        canvas.setGeometry(window.rect());
        canvas.setMouseTracking(true);
        canvas.setCursor(Qt::CrossCursor);
        control.setGeometry(150, 0, 150, 200);
        control.setCursor(Qt::PointingHandCursor);
        f.coordinator.addWindow(&window);
        window.show();
        // The offscreen platform only sends a window-system enter to exposed windows.
        drain();
        point = window.mapToGlobal(QPoint(60, 60));
        f.hovered = &window;
        QCursor::setPos(point);
        drain();
        require(canvas.underMouse() && !control.underMouse() &&
                    window.windowHandle()->cursor() == canvas.cursor(),
                "the canvas must initially own hover and the window cursor");
    }
};

void stationaryChildTransitions() {
    StationaryPointer s;
    HoverEvents canvasEvents, controlEvents;
    s.canvas.installEventFilter(&canvasEvents);
    s.control.setMouseTracking(true);
    s.control.installEventFilter(&controlEvents);
    s.control.move(0, 0);
    drain();
    require(s.control.underMouse() && !s.canvas.underMouse() &&
                s.window.windowHandle()->cursor() == s.control.cursor(),
            "moving a control under a stationary pointer must end the canvas hover");
    s.control.move(150, 0);
    drain();
    s.canvas.setCursor(Qt::IBeamCursor);
    drain();
    require(s.canvas.underMouse() && !s.control.underMouse() &&
                s.window.windowHandle()->cursor() == s.canvas.cursor(),
            "moving the control away must restore subsequent canvas cursor changes");
    require(canvasEvents.leaves == 1 && canvasEvents.enters == 1 && controlEvents.leaves == 1 &&
                controlEvents.enters == 1 && !canvasEvents.moves && !controlEvents.moves,
            "layout changes must produce balanced hover transitions without synthetic input");
}

void stationaryNestedControl() {
    StationaryPointer s;
    s.control.setParent(&s.canvas);
    s.control.show();
    drain();
    s.control.move(0, 0);
    drain();
    require(s.canvas.underMouse() && s.control.underMouse() &&
                s.window.windowHandle()->cursor() == s.control.cursor(),
            "a nested control inherits its canvas hover");
    s.control.move(150, 0);
    drain();
    require(s.canvas.underMouse() && !s.control.underMouse() &&
                s.window.windowHandle()->cursor() == s.canvas.cursor(),
            "an already-hovered parent must recover the cursor from a moved descendant");
}

void stationaryWindowBackground() {
    StationaryPointer s;
    s.canvas.hide();
    s.window.setCursor(Qt::CrossCursor);
    s.window.setMouseTracking(true);
    drain();
    require(s.window.underMouse() && !s.window.childAt(s.window.mapFromGlobal(s.point)),
            "the pointer must start over the bare window");
    HoverEvents windowEvents, controlEvents;
    s.window.installEventFilter(&windowEvents);
    s.control.installEventFilter(&controlEvents);
    s.control.move(0, 0);
    drain();
    require(s.control.underMouse() && s.window.windowHandle()->cursor() == s.control.cursor(),
            "a control moving over the bare window must take its cursor");
    s.control.move(150, 0);
    drain();
    require(s.window.underMouse() && !s.control.underMouse() && controlEvents.leaves == 1 &&
                s.window.windowHandle()->cursor() == s.window.cursor(),
            "moving a control away must return hover to the bare window");
    s.window.setCursor(Qt::IBeamCursor);
    drain();
    require(s.window.windowHandle()->cursor() == s.window.cursor() && !windowEvents.enters &&
                !windowEvents.leaves && !windowEvents.moves,
            "the bare window must accept later cursor changes without restarting its hover");
    s.control.move(0, 0);
    drain();
    require(s.control.underMouse() && controlEvents.enters == 2 && controlEvents.leaves == 1,
            "Qt must recognize the same control on its next entry");

    // A modal may open after the coordinator runs but before the next QPA delivery.
    s.control.move(150, 0);
    QCoreApplication::sendPostedEvents(&s.f.coordinator, QEvent::MetaCall);
    QDialog dialog(&s.window);
    dialog.setWindowModality(Qt::ApplicationModal);
    dialog.setGeometry(450, 350, 180, 120);
    dialog.show();
    drain();
    require(!s.window.underMouse() && !s.control.underMouse() && windowEvents.leaves == 1 &&
                controlEvents.leaves == 2,
            "a modal must end the entire hover during a transition to the background");
    dialog.hide();
    drain();
    require(s.window.underMouse() && !s.control.underMouse() && windowEvents.enters == 1 &&
                s.window.windowHandle()->cursor() == s.window.cursor(),
            "closing the modal must restore the bare window's hover");
}

void overlappingWindows(bool nativeEnterFirst) {
    StationaryPointer s;
    QWidget upper, content(&upper);
    upper.setGeometry(450, 50, 300, 200);
    content.setGeometry(upper.rect());
    content.setCursor(Qt::IBeamCursor);
    s.f.coordinator.addWindow(&upper);
    upper.show();
    drain();
    HoverEvents canvasEvents, contentEvents;
    s.canvas.installEventFilter(&canvasEvents);
    content.installEventFilter(&contentEvents);

    // The move can trigger a corrective enter before Cocoa sends either
    // tracking callback. Cocoa can also deliver the new enter first.
    s.f.hovered = &upper;
    upper.move(s.window.pos());
    if (nativeEnterFirst)
        nativeEnter(upper, s.point);
    drain();
    require(!s.window.underMouse() && !s.canvas.underMouse() && canvasEvents.leaves == 1 &&
                upper.underMouse() && content.underMouse() && contentEvents.enters == 1,
            "an unmasked window must finish the previous hover before taking ownership");
    nativeLeave(s.window);
    if (!nativeEnterFirst)
        nativeEnter(upper, s.point);
    drain();
    require(!s.canvas.underMouse() && canvasEvents.leaves == 1 && content.underMouse() &&
                contentEvents.enters == 1 && !contentEvents.leaves &&
                upper.windowHandle()->cursor() == content.cursor(),
            "delayed tracking callbacks must not restart the new window's hover");
    checkModalHover(upper, content);
}

void stationaryClickThrough() {
    StationaryPointer s;
    QScopedValueRollback<QPointer<WindowCursorCoordinator>> install(
        WindowCursorCoordinator::shared(), &s.f.coordinator);
    QWidget pin;
    pin.setGeometry(s.window.geometry());
    pin.setCursor(Qt::OpenHandCursor);
    s.f.coordinator.addWindow(&pin);
    s.f.hovered = &pin;
    pin.show();
    drain();
    require(pin.underMouse() && !s.canvas.underMouse(), "the upper pin must own hover");

    // NSWindow.ignoresMouseEvents can change the native hit with no Qt event.
    s.f.hovered = &s.window;
    snow_shot::platform::macos::notifyWindowInputChanged();
    drain();
    require(!pin.underMouse() && s.canvas.underMouse() && s.f.applied == &s.window,
            "click-through must expose the stationary canvas");
    s.f.hovered = &pin;
    snow_shot::platform::macos::notifyWindowInputChanged();
    drain();
    require(pin.underMouse() && !s.canvas.underMouse() && s.f.applied == &pin,
            "restoring input must return hover to the pin without a move");
}

enum class LateExit { None, Pending, Reconciled };

void modalEndsCanvasHover(LateExit lateExit) {
    StationaryPointer s;
    HoverEvents events;
    s.canvas.installEventFilter(&events);
    if (lateExit != LateExit::None) {
        nativeLeave(s.window);
        if (lateExit == LateExit::Reconciled)
            drain();
        require(s.canvas.underMouse() && events.enters == 0 && events.leaves == 0,
                "repairing a late native exit must not restart the canvas hover");
    }
    checkModalHover(s.window, s.canvas);
}

void layoutChangeDuringCorrectiveEnter(bool rejectFirstEnter) {
    StationaryPointer s;
    s.f.hovered.clear();
    notify(s.window.windowHandle(), QEvent::Leave);
    drain();
    require(!s.canvas.underMouse(), "the canvas must start without a hover receiver");

    struct LayoutOnEnter final : QObject {
        LayoutOnEnter(QWidget& widget, bool reject) : control(widget), rejectFirst(reject) {}
        QWidget& control;
        bool rejectFirst;
        bool eventFilter(QObject*, QEvent* event) override {
            if (event->type() == QEvent::Enter && control.x() != 0) {
                control.move(0, 0);
                return rejectFirst;
            }
            return false;
        }
    } layout(s.control, rejectFirstEnter);
    if (rejectFirstEnter)
        s.window.windowHandle()->installEventFilter(&layout);
    else
        s.canvas.installEventFilter(&layout);
    s.f.hovered = &s.window;
    movePointer(s.window, s.point);
    drain();
    require(s.window.childAt(s.window.mapFromGlobal(s.point)) == &s.control &&
                s.control.underMouse() && !s.canvas.underMouse() &&
                s.window.windowHandle()->cursor() == s.control.cursor(),
            "the queued follow-up must reconcile a different child revealed during enter");
}

void dragAndActivation() {
    Fixture f;
    Surface owner;
    QWidget other, foreign;
    owner.show();
    other.show();
    foreign.show();
    f.coordinator.addWindow(&owner);
    f.coordinator.addWindow(&other);
    f.hovered = &other;
    f.reset();
    mouse(owner, QEvent::MouseButtonPress, Qt::LeftButton, Qt::LeftButton);
    drain();
    require(f.applied == &owner && f.grabbed, "implicit press owner wins over pointer hover");
    mouse(owner, QEvent::MouseButtonPress, Qt::RightButton, Qt::LeftButton | Qt::RightButton);
    mouse(owner, QEvent::MouseButtonRelease, Qt::LeftButton, Qt::RightButton);
    drain();
    require(f.applied == &owner && f.grabbed, "retain the owner until the last button releases");
    mouse(owner, QEvent::MouseButtonRelease, Qt::RightButton, Qt::NoButton);
    drain();
    require(f.applied == &other && !f.grabbed, "release resumes hover ownership");

    f.grabber = &foreign;
    f.reset();
    f.refresh();
    require(f.applications == 0, "an unrelated explicit grab must suppress managed updates");
    f.grabber = &owner;
    f.refresh();
    require(f.applied == &owner && f.grabbed, "explicit managed grabs preserve their cursor");
    f.grabber.clear();
    // Simulate the dispatcher reaching idle with no intervening Qt mouse event.
    QAbstractEventDispatcher::instance()->aboutToBlock();
    drain();
    require(f.applied == &other && !f.grabbed, "stationary release restores hover ownership");
    mouse(foreign, QEvent::MouseButtonPress, Qt::LeftButton, Qt::LeftButton);
    f.reset();
    f.refresh();
    require(f.applications == 0, "unrelated implicit drags must also retain cursor ownership");

    f.active = false;
    notify(qApp, QEvent::ApplicationDeactivate);
    drain();
    f.active = true;
    notify(qApp, QEvent::ApplicationActivate);
    drain();
    require(f.applied == &other && !f.grabbed, "reactivation discards stale press ownership");
    f.reset();
    f.active = false;
    f.refresh();
    require(f.applications == 0 && f.hitTests == 0,
            "inactive apps must not hit-test or set cursors");
    f.active = true;
    mouse(owner, QEvent::MouseButtonPress, Qt::LeftButton, Qt::LeftButton);
    f.reset();
    owner.hide();
    owner.releaseSurface();
    owner.show();
    drain();
    require(f.applications == 0, "a recreated surface must not inherit an unfinished drag");
    mouse(owner, QEvent::MouseButtonRelease, Qt::LeftButton, Qt::NoButton);
    drain();
    require(f.applied == &other, "release resumes hover after the original drag surface is gone");
}

void overrideInvalidation() {
    Fixture f;
    QWidget root;
    root.show();
    f.coordinator.addWindow(&root);
    f.hovered = &root;
    f.reset();
    const auto changeOverride = [&](bool push) {
        QEventLoop loop;
        QTimer::singleShot(0, &loop, [push] {
            if (push)
                QApplication::setOverrideCursor(Qt::CrossCursor);
            else
                QApplication::restoreOverrideCursor();
        });
        QTimer::singleShot(10, &loop, &QEventLoop::quit);
        loop.exec();
    };
    changeOverride(true);
    require(f.applied == &root && QApplication::overrideCursor()->shape() == Qt::CrossCursor,
            "override changes must refresh without altering Qt's cursor stack");
    f.reset();
    changeOverride(false);
    require(f.applied == &root && !QApplication::overrideCursor(),
            "override restoration must refresh a stationary pointer");
}

void nativeReleaseReconciliation() {
    QWidget owner, hovered;
    owner.show();
    hovered.show();
    bool pressed = false;
    QPointer<QWidget> applied;
    WindowCursorCoordinator coordinator(
        {[] { return true; }, [] { return false; },
         [&](std::optional<QPointF>) { return &hovered; }, []() -> QWidget* { return nullptr; },
         [](QWidget*) { return true; }, [&](QWidget* target, bool) { applied = target; },
         [&] { return pressed; }});
    coordinator.addWindow(&owner);
    coordinator.addWindow(&hovered);
    drain();
    pressed = true;
    applied.clear();
    hovered.setCursor(Qt::CrossCursor);
    drain();
    require(!applied, "a native press without a Qt owner must not become a hover update");
    mouse(owner, QEvent::MouseButtonPress, Qt::LeftButton, Qt::LeftButton);
    drain();
    require(applied == &owner, "a Qt press establishes the native gesture's owner");
    // A menu consumes the release, so no Qt MouseButtonRelease is delivered.
    pressed = false;
    hovered.setCursor(Qt::IBeamCursor);
    drain();
    require(applied == &hovered, "a native release must clear stale implicit ownership");
}
} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    registrationAndPooling();
    inputAndLifecycle();
    maskedToolbarHover();
    movesAboveToolbarContent(false);
    movesAboveToolbarContent(true);
    modalEndsForwardedHover();
    toolbarReclaimsForwardedHover();
    canvasHiddenDuringForwardedEnter();
    toolbarGapOverDesktop();
    missingCanvasEnter();
    stationaryChildTransitions();
    stationaryWindowBackground();
    overlappingWindows(false);
    overlappingWindows(true);
    stationaryClickThrough();
    modalEndsCanvasHover(LateExit::None);
    modalEndsCanvasHover(LateExit::Pending);
    modalEndsCanvasHover(LateExit::Reconciled);
    stationaryNestedControl();
    layoutChangeDuringCorrectiveEnter(false);
    layoutChangeDuringCorrectiveEnter(true);
    dragAndActivation();
    overrideInvalidation();
    nativeReleaseReconciliation();
    std::cout << "macOS cursor ownership tests passed\n";
}
