// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace pinned_mouse_operation_tests {
using namespace snow_shot::mouse;
using Access = ScreenshotPinnedWindowTestAccess;

void pointer(QWidget& surface, QEvent::Type type, const QPointF& global, Qt::MouseButton button,
             Qt::MouseButtons held, Qt::KeyboardModifiers keys) {
    QMouseEvent event(type, surface.mapFromGlobal(global), global, button, held, keys);
    QApplication::sendEvent(&surface, &event);
}

void click(QWidget& surface, Qt::MouseButton button, Qt::KeyboardModifiers keys = {}) {
    const QPointF global = surface.mapToGlobal(surface.rect().center());
    pointer(surface, QEvent::MouseButtonPress, global, button, button, keys);
    pointer(surface, QEvent::MouseButtonRelease, global, button, {}, keys);
}

void doubleClick(QWidget& surface, Qt::MouseButton button) {
    const QPointF global = surface.mapToGlobal(surface.rect().center());
    click(surface, button);
    pointer(surface, QEvent::MouseButtonDblClick, global, button, button, {});
    pointer(surface, QEvent::MouseButtonRelease, global, button, {}, {});
}

void wheel(QWidget& surface, QPoint angleDelta, Qt::KeyboardModifiers keys,
           Qt::MouseButtons held = {}) {
    const QPointF local = surface.rect().center();
    QWheelEvent event(local, surface.mapToGlobal(local), {}, angleDelta, held, keys,
                      Qt::NoScrollPhase, false);
    QApplication::sendEvent(&surface, &event);
}

void defaultDoubleClickClosesPin() {
    PinnedSelectionFixture fixture;
    auto& pin = fixture.add({60, 80});
    auto* canvas = pin.findChild<SnowCanvasWidget*>();
    require(pin.isVisible() && canvas, "a fresh pin has a visible window and a canvas");
    auto& peer = fixture.add({260, 80});
    fixture.selection.selectAll({&pin, &peer});
    doubleClick(*canvas, Qt::LeftButton);
    require(!pin.isVisible() && peer.isVisible() && fixture.closed == 1 &&
                fixture.selection.selectedCount() == 0,
            "the first left click clears selection before the double-click closes its pin");
}

void shortcutConfirmsWindowDrag() {
    QPoint cursor;
    PinnedSelectionFixture fixture;
    auto& pin = fixture.add({60, 80}, {240, 180});
    auto* canvas = pin.findChild<SnowCanvasWidget*>();
    require(canvas, "shortcut drag needs a pin canvas");
    pin.activateWindow();
    canvas->setFocus();
    Access::trackPhysicalCursor(pin, cursor);
    const QRect original = pin.currentNativeGeometry();
    const QPointF center = pin.mapToGlobal(pin.rect().center());
    const auto step = [&](const QPointF& origin) {
        const auto before = cursor;
        sendShortcut(*canvas, Qt::Key_Right);
        releaseShortcut(*canvas, Qt::Key_Right);
        require(cursor.x() > before.x(), "the configured shortcut moves the cursor");
        // Deliver the native sample after key release, as a queued mouse move would arrive.
        return origin + QPointF(cursor - before) / pin.devicePixelRatioF();
    };
    const auto press = [&](const QPointF& origin) {
        pointer(*canvas, QEvent::MouseButtonPress, origin, Qt::LeftButton, Qt::LeftButton, {});
    };
    const auto move = [&](const QPointF& position) {
        pointer(*canvas, QEvent::MouseMove, position, Qt::NoButton, Qt::LeftButton, {});
    };
    const auto release = [&](const QPointF& position) {
        pointer(*canvas, QEvent::MouseButtonRelease, position, Qt::LeftButton, {}, {});
    };

    press(center);
    const auto moved = step(center);
    require(!Access::interactionActive(pin), "the shortcut alone does not apply a second delta");
    move(moved);
    require(Access::interactionActive(pin) &&
                pin.currentNativeGeometry() == original.translated(1, 0),
            "one shortcut step starts moving the pin at the original press anchor");
    sendShortcut(*canvas, Qt::Key_Escape);
    releaseShortcut(*canvas, Qt::Key_Escape);
    release(moved);
    require(!Access::interactionActive(pin) && pin.currentNativeGeometry() == original,
            "Escape rolls back the shortcut drag");
    press(center);
    move(moved);
    release(moved);
    require(!Access::interactionActive(pin) && pin.currentNativeGeometry() == original,
            "the next mouse-only press still ignores one step of jitter");

    const auto viewport = Access::contentViewport(pin);
    const auto edge = pin.mapToGlobal(QPointF(viewport.right() - 1, viewport.center().y()));
    Access::setPhysicalCursor(pin,
                              {true, [&] { return cursor; }, [](const QPoint&) { return true; }});
    press(edge);
    sendShortcut(*canvas, Qt::Key_Right);
    releaseShortcut(*canvas, Qt::Key_Right);
    require(Access::resizePressPending(pin), "a clamped shortcut leaves the resize press pending");
    release(edge + QPointF(1, 0));
    require(pin.currentNativeGeometry() == original,
            "jitter after a clamped shortcut is still a click");

    Access::trackPhysicalCursor(pin, cursor);
    press(edge);
    const auto resized = step(edge);
    move(resized);
    require(Access::interactionActive(pin) &&
                pin.currentNativeGeometry().width() == original.width() + 1,
            "one shortcut step starts resizing the pin");
    release(resized);
    require(!Access::interactionActive(pin) &&
                pin.currentNativeGeometry().width() == original.width() + 1,
            "the first resize step commits exactly once");

    const QRect beforeRelease = pin.currentNativeGeometry();
    press(center);
    release(step(center));
    require(pin.currentNativeGeometry() == beforeRelease.translated(1, 0),
            "a release carrying the first shortcut step still moves the pin");
    pointer(*canvas, QEvent::MouseButtonDblClick, center, Qt::LeftButton, Qt::LeftButton, {});
    release(center);
    require(pin.isVisible(), "a confirmed drag cannot count as the first click of a double-click");
}

void shortcutConfirmsCanvasDrag() {
    using canvas_quick_selection_test::mouse;
    QPoint cursor;
    PinnedSelectionFixture fixture;
    // The stroke fixture uses fixed widget coordinates, including its rightmost point.
    const auto scale = snow_shot::presentation::pinnedGeometryScale(
        QGuiApplication::primaryScreen()->devicePixelRatio());
    auto& pin = fixture.add({40, 40}, QSize(360, 220) * scale);
    Access::editSelectionOffscreen(pin, true);
    auto* edit = pin.findChild<ScreenshotPinnedEditController*>();
    auto* canvas = pin.findChild<SnowCanvasWidget*>();
    require(canvas && edit && edit->toolbarWindow(), "shortcut drag needs an editable annotation");
    edit->toolbarWindow()->palette()->brushRequested();
    canvas_quick_selection_test::drawStroke(*canvas);
    pin.activateWindow();
    canvas->setFocus();
    Access::trackPhysicalCursor(pin, cursor);
    auto& runtime = Access::drawingRuntime(pin);
    const auto original = runtime.documentCheckpoint();
    const auto frame = pin.currentNativeGeometry();
    const QPointF start(120, 100);
    mouse(*canvas, QEvent::MouseButtonPress, start, Qt::RightButton, Qt::RightButton);
    sendShortcut(*canvas, Qt::Key_Down);
    releaseShortcut(*canvas, Qt::Key_Down);
    require(cursor.y() > 0, "the shortcut remains available during annotation selection");
    const QPointF end = start + QPointF(cursor) / canvas->devicePixelRatioF();
    mouse(*canvas, QEvent::MouseMove, end, Qt::NoButton, Qt::RightButton);
    mouse(*canvas, QEvent::MouseButtonRelease, end, Qt::RightButton, {});
    require(pin.currentNativeGeometry() == frame && runtime.documentCheckpoint() != original &&
                canvas->undo() && runtime.documentCheckpoint() == original,
            "one shortcut step moves the annotation in one undoable edit and leaves its pin alone");
}

void nativeMoveKeepsPressAnchor() {
    ScreenshotPinnedWindow window;
    auto* platform = Access::installObservedPlatform(window);
    ScreenshotPinnedWindow::Config config;
    config.nativeGeometry = QRect(-350, 40, 160, 100);
    config.initialWindowSize = config.nativeGeometry.size();
    config.canvasSourceRect = QRectF(QPointF(), QSizeF(config.initialWindowSize));
    QImage image(config.initialWindowSize, QImage::Format_ARGB32);
    image.fill(Qt::white);
    config.imageSource = ScreenshotImageSource::fromImage(image, config.canvasSourceRect);
    Access::restoreOffscreen(window, config);
    const QRect original = platform->observed;
    const QPoint press = original.center();
    const QPoint delta(QApplication::startDragDistance() + 25, -9);
    Access::setPhysicalCursor(window, {true, [=] { return std::optional(press + delta); }, {}});
    require(!Access::startNativeMove(window, press) &&
                platform->systemMoveStart == original.translated(delta) &&
                platform->observed == original,
            "a rejected system move restores the press-time geometry for the drag fallback");
    platform->acceptSystemMove = true;
    require(Access::startNativeMove(window, press) &&
                platform->systemMoveStart == original.translated(delta),
            "the system takes over with the grabbed pixel still under the cursor");
    pointer(window, QEvent::MouseButtonRelease, window.mapToGlobal(window.rect().center()),
            Qt::LeftButton, {}, Qt::ControlModifier);
    require(!Access::nativeController(window).hasInteractiveTransaction() &&
                Access::authority(window) == original.translated(delta),
            "releasing without another move keeps the initial displacement");
    require(window.cursor().shape() == Qt::ArrowCursor,
            "a Qt release during a system move honors Ctrl without a separate key event");
}

#ifdef Q_OS_WIN
void shortcutDragWithNativeButtonHeld() {
    const CursorPositionRestorer restore;
    PinnedSelectionFixture fixture;
    auto& pin = fixture.add({180, 170}, {511, 351});
    const HWND hwnd = toNativeHwnd(pin.winId());
    pin.activateWindow();
    waitForUi(90);
    const LPARAM keyData =
        1LL | (static_cast<LPARAM>(MapVirtualKeyW(VK_RIGHT, MAPVK_VK_TO_VSC)) << 16) | (1LL << 24);
    for (const int delay : {20, 110}) {
        const QRect initial = pin.currentNativeGeometry();
        const QPoint start = initial.center() + QPoint(delay == 20 ? 20 : -20, 0);
        setSystemCursorPosition(start);
        waitForUi(30);
        require((GetAsyncKeyState(VK_LBUTTON) & 0x8000) == 0 && systemCursorPosition() == start &&
                    WindowFromPoint(POINT{start.x(), start.y()}) == hwnd,
                "the left button must be free and the cursor over the test pin");
        INPUT button{};
        button.type = INPUT_MOUSE;
        button.mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
        require(SendInput(1, &button, sizeof(button)) == 1, "hold the left button on the pin");
        {
            const auto release = qScopeGuard([&] {
                PostMessageW(hwnd, WM_KEYUP, VK_RIGHT, keyData | (3LL << 30));
                button.mi.dwFlags = MOUSEEVENTF_LEFTUP;
                SendInput(1, &button, sizeof(button));
            });
            waitForUi(delay);
            for (int step = 1; step <= 6; ++step) {
                PostMessageW(hwnd, WM_KEYDOWN, VK_RIGHT, keyData | (step > 1 ? (1LL << 30) : 0LL));
                waitForUi(30);
                pin.repaint();
                waitForUi(10);
                require(systemCursorPosition() == start + QPoint(step, 0) &&
                            pin.currentNativeGeometry() == initial.translated(step, 0),
                        "the held pin must follow each physical cursor step through repaint");
            }
        }
        waitForUi(50);
        require(Access::geometrySettled(pin) &&
                    pin.currentNativeGeometry() == initial.translated(6, 0),
                "button release keeps the last physical step");
    }
}

void nativeMouse(QWindow* window, QEvent::Type type, const QPointF& global,
                 Qt::MouseButtons buttons, Qt::MouseButton button = Qt::LeftButton) {
    QWindowSystemInterface::handleMouseEvent<QWindowSystemInterface::SynchronousDelivery>(
        window, QHighDpi::toNativeLocalPosition(window->mapFromGlobal(global), window),
        QHighDpi::toNativePixels(global, window), buttons,
        type == QEvent::MouseMove ? Qt::NoButton : button, type);
}

struct PhysicalDragFixture {
    QPoint cursor;
    PinnedSelectionFixture fixture;
    ScreenshotPinnedWindow& pin = fixture.add({60, 80}, {240, 180});
    FailingPinnedPlatform* offscreen = nullptr;
    SnowCanvasWidget* canvas = pin.findChild<SnowCanvasWidget*>();
    Qt::MouseButton button = Qt::LeftButton;

    PhysicalDragFixture() {
        if (QGuiApplication::platformName() == QStringLiteral("offscreen")) {
            offscreen = Access::installFailingPlatform(pin);
            offscreen->emulateSystemMove = true;
        }
        require(canvas, "shortcut drag needs a pin canvas");
        pin.activateWindow();
        canvas->setFocus();
        QCoreApplication::processEvents();
        Access::trackPhysicalCursor(pin, cursor);
    }

    void deliver(QEvent::Type type) {
        // Repeated warps can share a logical position. Keep the actual cursor in pixels.
        auto* window = pin.windowHandle();
        const QPointF desktop = QHighDpi::fromNativePixels(QPointF(cursor), window);
        nativeMouse(window, type, type == QEvent::MouseButtonPress ? desktop : desktop.toPoint(),
                    type == QEvent::MouseButtonRelease ? Qt::NoButton : button, button);
    }

    void buttonUp(UINT message, const QPoint& position) {
        MSG native{};
        native.hwnd = toNativeHwnd(pin.winId());
        native.message = message;
        native.pt = {position.x(), position.y()};
        qintptr result = 0;
        require(!PinnedWindowWindowsEvents::handle(pin, QByteArrayLiteral("windows_generic_MSG"),
                                                   &native, &result),
                "Qt still owns button-up delivery");
    }

    void moveRight(int step) {
        const QPoint target = cursor + QPoint(1, 0);
        sendShortcut(*canvas, Qt::Key_Right, Qt::NoModifier, step > 1);
        require(cursor == target, "each repeat moves the cursor one pixel");
        // The initial step and the second repeat can arrive without a new Qt position.
        if (step == 2)
            deliver(QEvent::MouseMove);
    }

    static void simulateRoundedPublication(ScreenshotPinnedWindow& window) {
        // Hold off reconciliation until the next UpdateRequest, even if the
        // offscreen platform delivers a synchronous move during publication.
        const auto shifted = window.currentNativeGeometry().translated(1, 0);
        require(Access::applyStablePlacement(
                    window, snow_shot::presentation::pinnedPlacement(shifted, *window.screen())),
                "simulate a rounded layered-window update");
    }

    void publish(ScreenshotPinnedWindow& window) {
        if (offscreen && &window == &pin)
            simulateRoundedPublication(window);
        window.update();
        QCoreApplication::sendPostedEvents(&window, QEvent::UpdateRequest);
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
    }

    ScreenshotPinnedWindow& selectPeer() {
        auto& peer = fixture.add({350, 85}, {160, 110});
        fixture.selection.selectAll({&pin, &peer});
        pin.activateWindow();
        canvas->setFocus();
        QCoreApplication::processEvents();
        return peer;
    }

    void shortcutThenMouse();
    void mixedDpiMovement();
    void queuedMoveBeforeRelease();
    void repaintFailure(bool shared);
    void delayedRelease();
    void mouseThenShortcut();
    void sharedMovement();
    void remappedDrag();
};

void PhysicalDragFixture::mixedDpiMovement() {
    auto* other = QGuiApplication::screenAt(QPoint(1920, 0));
    require(pin.devicePixelRatioF() == 1 && other && other->devicePixelRatio() == 2,
            "the pin starts on a 1x screen next to a 2x screen");
    const QRect initial = pin.currentNativeGeometry();
    const QPoint origin = initial.center();
    cursor = origin;
    deliver(QEvent::MouseButtonPress);
    moveRight(1);
    releaseShortcut(*canvas, Qt::Key_Right);

    // The last row and column on the 2x display map to half-points that
    // round outside its logical bounds. Feed QPA the original native pixels.
    const auto sample = [&](QEvent::Type type) {
        const bool move = type == QEvent::MouseMove;
        QWindowSystemInterface::handleMouseEvent<QWindowSystemInterface::SynchronousDelivery>(
            pin.windowHandle(), cursor - pin.currentNativeGeometry().topLeft(), cursor,
            move ? button : Qt::NoButton, move ? Qt::NoButton : button, type);
    };
    for (const QPoint edge : {QPoint(2000, 2399), QPoint(2000, 2398), QPoint(5759, 120)}) {
        cursor = edge;
        sample(QEvent::MouseMove);
        require(pin.currentNativeGeometry() == initial.translated(cursor - origin),
                "an edge sample must use the scale of the display under the pointer");
    }
    sample(QEvent::MouseButtonRelease);
    require(Access::geometrySettled(pin) &&
                pin.currentNativeGeometry() == initial.translated(cursor - origin),
            "release at the last physical column retains the full displacement");
}

void PhysicalDragFixture::queuedMoveBeforeRelease() {
    auto& peer = selectPeer();
    const QRect initial = pin.currentNativeGeometry();
    const QRect other = peer.currentNativeGeometry();
    cursor = initial.center();
    deliver(QEvent::MouseButtonPress);
    // Windows can report button-up before Qt drains the preceding moves.
    const auto away = cursor + QPoint(48, 0);
    QWindowSystemInterface::handleMouseEvent<QWindowSystemInterface::AsynchronousDelivery>(
        pin.windowHandle(), away - initial.topLeft(), away, button, Qt::NoButton,
        QEvent::MouseMove);
    buttonUp(WM_LBUTTONUP, cursor);
    QWindowSystemInterface::handleMouseEvent<QWindowSystemInterface::AsynchronousDelivery>(
        pin.windowHandle(), cursor - initial.topLeft(), cursor, Qt::NoButton, button,
        QEvent::MouseButtonRelease);
    QWindowSystemInterface::flushWindowSystemEvents();
    require(fixture.selection.selectedCount() == 2 && !fixture.selection.geometryActive() &&
                pin.currentNativeGeometry() == initial && peer.currentNativeGeometry() == other,
            "a queued drag returning to its origin must not clear the selection as a click");
}

void PhysicalDragFixture::repaintFailure(bool shared) {
    auto& target = shared ? selectPeer() : pin;
    auto* platform = shared ? Access::installFailingPlatform(target) : offscreen;
    platform->emulateSystemMove = true;
    const QRect initial = pin.currentNativeGeometry();
    const QRect targetStart = target.currentNativeGeometry();
    cursor = initial.center();
    deliver(QEvent::MouseButtonPress);
    moveRight(1);
    releaseShortcut(*canvas, Qt::Key_Right);
    require(target.currentNativeGeometry() == targetStart.translated(1, 0),
            "the participant moves before the repaint");
    simulateRoundedPublication(target);
    platform->failNextGeometry = true;
    QEvent update(QEvent::UpdateRequest);
    QCoreApplication::sendEvent(&target, &update);
    QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
    require(!platform->failNextGeometry && pin.isVisible() && target.isVisible() &&
                !fixture.selection.geometryActive() && Access::geometrySettled(pin) &&
                Access::geometrySettled(target) && pin.currentNativeGeometry() == initial &&
                target.currentNativeGeometry() == targetStart,
            "a failed repaint correction rolls back the drag and keeps every pin open");
    deliver(QEvent::MouseButtonRelease);
    require(pin.currentNativeGeometry() == initial && target.currentNativeGeometry() == targetStart,
            "release cannot commit a canceled drag");
}

void PhysicalDragFixture::shortcutThenMouse() {
    const QRect original = pin.currentNativeGeometry();
    const QPoint press = original.center();
    cursor = press;

    // Use spontaneous events. Direct QWidget delivery always skips the Windows move loop.
    deliver(QEvent::MouseButtonPress);
    for (int step = 1; step <= 3; ++step) {
        moveRight(step);
        require(pin.currentNativeGeometry() == original.translated(step, 0),
                "the pin follows each shortcut step while the mouse is held");
        publish(pin);
        require(pin.currentNativeGeometry() == original.translated(step, 0),
                "repainting must not undo a physical shortcut step while held");
    }
    releaseShortcut(*canvas, Qt::Key_Right);
    cursor += QPoint(4, -2);
    deliver(QEvent::MouseMove);
    require(pin.currentNativeGeometry() == original.translated(cursor - press),
            "physical movement continues from the original shortcut drag anchor");
    deliver(QEvent::MouseButtonRelease);
    require(Access::geometrySettled(pin) && !Access::lockInteractionActive(pin) &&
                pin.currentNativeGeometry() == original.translated(cursor - press),
            "releasing the mouse commits the entire drag once");

    const QRect moved = pin.currentNativeGeometry();
    cursor = QPoint(snow_shot::presentation::pinnedContentRect(moved).right(), moved.center().y());
    deliver(QEvent::MouseButtonPress);
    for (int step = 1; step <= 3; ++step) {
        moveRight(step);
        publish(pin);
        require(pin.currentNativeGeometry().width() == moved.width() + step,
                "each shortcut step resizes by one physical pixel");
    }
    releaseShortcut(*canvas, Qt::Key_Right);
    deliver(QEvent::MouseButtonRelease);
    require(Access::geometrySettled(pin) &&
                pin.currentNativeGeometry().width() == moved.width() + 3,
            "releasing the mouse commits the full shortcut resize");

    auto& peer = selectPeer();
    const QRect ownerStart = pin.currentNativeGeometry();
    const QRect peerStart = peer.currentNativeGeometry();
    cursor = ownerStart.center();
    deliver(QEvent::MouseButtonPress);
    for (int step = 1; step <= 3; ++step) {
        moveRight(step);
        publish(pin);
        publish(peer);
        require(pin.currentNativeGeometry() == ownerStart.translated(step, 0) &&
                    peer.currentNativeGeometry() == peerStart.translated(step, 0),
                "each selected pin follows every physical pixel even between mouse events");
    }
    releaseShortcut(*canvas, Qt::Key_Right);
    deliver(QEvent::MouseButtonRelease);
    require(!fixture.selection.geometryActive() &&
                pin.currentNativeGeometry() == ownerStart.translated(3, 0) &&
                peer.currentNativeGeometry() == peerStart.translated(3, 0),
            "a rounded release must preserve the physical displacement of every pin");

    const auto cancel = [&] {
        sendShortcut(*canvas, Qt::Key_Escape);
        releaseShortcut(*canvas, Qt::Key_Escape);
        deliver(QEvent::MouseButtonRelease);
    };
    cursor = pin.currentNativeGeometry().center();
    deliver(QEvent::MouseButtonPress);
    moveRight(1);
    releaseShortcut(*canvas, Qt::Key_Right);
    require(fixture.selection.geometryActive(), "a second shared drag starts on the first step");
    cancel();
    require(!fixture.selection.geometryActive() && pin.isVisible() && peer.isVisible() &&
                Access::geometrySettled(pin) && Access::geometrySettled(peer) &&
                pin.currentNativeGeometry() == ownerStart.translated(3, 0) &&
                peer.currentNativeGeometry() == peerStart.translated(3, 0),
            "Escape rolls back every selected pin when the owner releases capture");

    fixture.selection.clearSelection();
    const QRect beforeCancel = pin.currentNativeGeometry();
    cursor = beforeCancel.center();
    deliver(QEvent::MouseButtonPress);
    sendShortcut(*canvas, Qt::Key_Up);
    sendShortcut(*canvas, Qt::Key_Left);
    require(pin.currentNativeGeometry() == beforeCancel.translated(-1, -2),
            "combined directions move one physical pixel per active axis");
    releaseShortcut(*canvas, Qt::Key_Left);
    releaseShortcut(*canvas, Qt::Key_Up);
    cancel();
    require(Access::geometrySettled(pin) && pin.currentNativeGeometry() == beforeCancel,
            "Escape restores the exact press geometry before queued events arrive");

    cursor = beforeCancel.center();
    deliver(QEvent::MouseButtonPress);
    if (offscreen)
        offscreen->nextPositionDelta = QPointF(-1. / pin.devicePixelRatioF(), 0);
    moveRight(1);
    releaseShortcut(*canvas, Qt::Key_Right);
    require(pin.currentNativeGeometry() == beforeCancel.translated(1, 0),
            "synchronous rounding must not replace the requested physical target");
    // The user moves away after releasing, before Qt dispatches button-up.
    auto* window = pin.windowHandle();
    const auto released = QHighDpi::fromNativePixels(QPointF(cursor), window);
    const int applications = offscreen ? offscreen->geometryApplications : 0;
    cursor += QPoint(40, 10);
    nativeMouse(window, QEvent::MouseButtonRelease, released, Qt::NoButton);
    require(Access::geometrySettled(pin) &&
                pin.currentNativeGeometry() == beforeCancel.translated(1, 0) &&
                (!offscreen || offscreen->geometryApplications == applications),
            "post-release cursor travel must not move the pin even transiently");

    const auto beforeRelease = pin.currentNativeGeometry();
    cursor = beforeRelease.center();
    deliver(QEvent::MouseButtonPress);
    moveRight(1);
    releaseShortcut(*canvas, Qt::Key_Right);
    const auto finalPosition = cursor + QPoint(7, -6);
    cursor += QPoint(35, 20);
    nativeMouse(window, QEvent::MouseButtonRelease,
                QHighDpi::fromNativePixels(QPointF(finalPosition), window), Qt::NoButton);
    require(Access::geometrySettled(pin) &&
                pin.currentNativeGeometry() == beforeRelease.translated(8, -6),
            "a release carrying new movement supplies the last physical position");
}

void PhysicalDragFixture::delayedRelease() {
    auto* window = pin.windowHandle();
    const auto initial = pin.currentNativeGeometry();
    // Start on an integral desktop point. At 200% the first and second physical
    // pixels to its right round to the same desktop point.
    const QPoint press =
        QHighDpi::toNativeGlobalPosition(pin.mapToGlobal(pin.rect().center()), window);
    cursor = press;
    deliver(QEvent::MouseButtonPress);
    moveRight(1);
    releaseShortcut(*canvas, Qt::Key_Right);
    const QPoint released = cursor + QPoint(1, 0);
    buttonUp(WM_RBUTTONUP, cursor);
    cursor += QPoint(40, 10);
    nativeMouse(window, QEvent::MouseButtonRelease,
                QHighDpi::fromNativeGlobalPosition(QPointF(released), window), Qt::NoButton);
    require(Access::geometrySettled(pin) && pin.currentNativeGeometry() == initial.translated(2, 0),
            "a delayed release keeps the final pixel even when it rounds to the last key step");

    // The same rounded Qt coordinate can represent either pixel. The native
    // button-up is authoritative even if the pointer has returned to the key step.
    for (int distance : {1, 2}) {
        const auto before = pin.currentNativeGeometry();
        cursor = press;
        deliver(QEvent::MouseButtonPress);
        moveRight(1);
        releaseShortcut(*canvas, Qt::Key_Right);
        const QPoint finalPosition = press + QPoint(distance, 0);
        buttonUp(WM_LBUTTONUP, finalPosition);
        const int applications = offscreen ? offscreen->geometryApplications : 0;
        if (distance == 1)
            cursor += QPoint(40, 10);
        nativeMouse(window, QEvent::MouseButtonRelease,
                    QHighDpi::fromNativeGlobalPosition(QPointF(finalPosition), window).toPoint(),
                    Qt::NoButton);
        require(Access::geometrySettled(pin) &&
                    pin.currentNativeGeometry() == before.translated(distance, 0) &&
                    (!offscreen || offscreen->geometryApplications == applications + distance - 1),
                "a rounded release applies only the remaining physical displacement");
    }
}

void PhysicalDragFixture::mouseThenShortcut() {
    const auto original = pin.currentNativeGeometry();
    cursor =
        QPoint(snow_shot::presentation::pinnedContentRect(original).right(), original.center().y());
    deliver(QEvent::MouseButtonPress);
    cursor += QPoint(42, 0);
    deliver(QEvent::MouseMove);
    require(Access::interactionActive(pin) &&
                pin.currentNativeGeometry().width() == original.width() + 42,
            "mouse starts a physical resize");
    moveRight(1);
    releaseShortcut(*canvas, Qt::Key_Right);
    require(pin.currentNativeGeometry().width() == original.width() + 43,
            "a shortcut during a mouse resize updates immediately without a move event");
    deliver(QEvent::MouseButtonRelease);
    require(Access::geometrySettled(pin) &&
                pin.currentNativeGeometry().width() == original.width() + 43,
            "a rounded release keeps the last resize step");
}

void PhysicalDragFixture::sharedMovement() {
    auto& peer = selectPeer();
    const QRect initial = pin.currentNativeGeometry();
    const QRect other = peer.currentNativeGeometry();
    const auto translated = [&](int pixels) {
        return pin.currentNativeGeometry() == initial.translated(pixels, 0) &&
               peer.currentNativeGeometry() == other.translated(pixels, 0);
    };
    cursor = initial.center();
    deliver(QEvent::MouseButtonPress);
    cursor += QPoint(42, 0);
    deliver(QEvent::MouseMove);
    require(fixture.selection.geometryActive() && translated(42), "mouse starts a shared move");
    moveRight(1);
    releaseShortcut(*canvas, Qt::Key_Right);
    require(translated(43), "both pins follow a key immediately after a mouse drag");
    deliver(QEvent::MouseButtonRelease);
    require(!fixture.selection.geometryActive() && translated(43),
            "rounding the release must neither add nor lose a pixel");

    cursor = pin.currentNativeGeometry().center();
    deliver(QEvent::MouseButtonPress);
    moveRight(1);
    releaseShortcut(*canvas, Qt::Key_Right);
    const int applied = offscreen ? offscreen->geometryApplications : 0;
    for (int i = 0; i < 8; ++i) {
        cursor += QPoint(4, 0);
        deliver(QEvent::MouseMove);
    }
    require(translated(44) && (!offscreen || offscreen->geometryApplications == applied),
            "a mouse burst after a key queues one shared update");
    moveRight(1);
    releaseShortcut(*canvas, Qt::Key_Right);
    require(translated(77), "the key immediately includes the pending mouse displacement");
    QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
    require(translated(77) && (!offscreen || offscreen->geometryApplications == applied + 1),
            "an obsolete queued update cannot rewind or repeat a key step");
    cursor += QPoint(4, 0);
    deliver(QEvent::MouseMove);
    deliver(QEvent::MouseButtonRelease);
    require(!fixture.selection.geometryActive() && translated(81) &&
                (!offscreen || offscreen->geometryApplications == applied + 2),
            "release flushes the final queued physical position exactly once");

    if (offscreen) {
        auto* follower = Access::installFailingPlatform(peer);
        cursor = pin.currentNativeGeometry().center();
        deliver(QEvent::MouseButtonPress);
        moveRight(1);
        releaseShortcut(*canvas, Qt::Key_Right);
        cursor += QPoint(8, 0);
        deliver(QEvent::MouseMove);
        follower->failNextGeometry = true;
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
        deliver(QEvent::MouseButtonRelease);
        require(!fixture.selection.geometryActive() && translated(81) &&
                    Access::geometrySettled(pin) && Access::geometrySettled(peer),
                "a failed queued translation restores every member and abandons the press");
    }
}

void PhysicalDragFixture::remappedDrag() {
    auto& store = snow_shot::storage::ApplicationStorage::instance().configuration();
    const auto key = definition(Action::Move).key();
    const auto original = store.snapshot().value(key);
    button = Qt::MiddleButton;
    require(store.setValues({{key, encode({Kind::Drag, button})}}), "remap the drag button");
    const auto initial = pin.currentNativeGeometry();
    cursor = initial.center();
    deliver(QEvent::MouseButtonPress);
    moveRight(1);
    releaseShortcut(*canvas, Qt::Key_Right);
    pointer(pin, QEvent::MouseButtonRelease, pin.mapToGlobal(pin.rect().center()), Qt::LeftButton,
            button, Qt::ControlModifier);
    require(Access::interactionActive(pin) && pin.cursor().shape() == Qt::ClosedHandCursor,
            "a left release cannot end a middle-button move or replace its closed hand");
    deliver(QEvent::MouseButtonRelease);
    require(Access::geometrySettled(pin) && pin.currentNativeGeometry() == initial.translated(1, 0),
            "the middle release commits the one-pixel move");

    auto& peer = selectPeer();
    const auto ownerStart = pin.currentNativeGeometry();
    const auto peerStart = peer.currentNativeGeometry();
    cursor = QPoint(snow_shot::presentation::pinnedContentRect(ownerStart).right(),
                    ownerStart.center().y());
    deliver(QEvent::MouseButtonPress);
    for (int step = 1; step <= 3; ++step) {
        moveRight(step);
        publish(pin);
        publish(peer);
        require(fixture.selection.geometryActive() &&
                    pin.currentNativeGeometry().width() == ownerStart.width() + step,
                "the idle left button cannot finish a shared middle-button resize");
    }
    releaseShortcut(*canvas, Qt::Key_Right);
    buttonUp(WM_MBUTTONUP, cursor);
    const auto released = QHighDpi::fromNativeGlobalPosition(QPointF(cursor), pin.windowHandle());
    cursor += QPoint(40, 10);
    nativeMouse(pin.windowHandle(), QEvent::MouseButtonRelease, released.toPoint(), Qt::NoButton,
                button);
    require(!fixture.selection.geometryActive() && Access::geometrySettled(pin) &&
                Access::geometrySettled(peer) &&
                pin.currentNativeGeometry().width() == ownerStart.width() + 3 &&
                peer.currentNativeGeometry().width() == peerStart.width() + 2,
            "the initiating button commits both scaled windows");
    require(store.setValues({{key, original}}), "restore the drag button");
}

void shortcutDragKeepsReceivingInput() {
    if (QGuiApplication::platformName() == QStringLiteral("offscreen")) {
        PhysicalDragFixture().repaintFailure(false);
        PhysicalDragFixture().repaintFailure(true);
    }
    PhysicalDragFixture().shortcutThenMouse();
    PhysicalDragFixture().delayedRelease();
    PhysicalDragFixture().mouseThenShortcut();
    PhysicalDragFixture().sharedMovement();
    PhysicalDragFixture().remappedDrag();
}

void penDragFollowsTabletPosition() {
    // Match the Windows Qt plugin. The offscreen plugin defaults to external mouse synthesis.
    const QScopedValueRollback<bool> synthesize(
        QWindowSystemInterfacePrivate::TabletEvent::platformSynthesizesMouse, false);
    PinnedSelectionFixture fixture;
    auto& pin = fixture.add({60, 80}, {240, 180});
    Access::installFailingPlatform(pin)->emulateSystemMove = true;
    const QRect original = pin.currentNativeGeometry();
    // Ink can deliver pen movement before the system mouse cursor catches up.
    Access::setPhysicalCursor(pin,
                              {true, [original] { return std::optional(original.center()); }, {}});
    auto* window = pin.windowHandle();
    QPointingDevice pen(QStringLiteral("test pen"), 93, QInputDevice::DeviceType::Stylus,
                        QPointingDevice::PointerType::Pen,
                        QInputDevice::Capability::Position | QInputDevice::Capability::Pressure, 1,
                        3);
    const auto tablet = [&](QPointF global, Qt::MouseButtons buttons) {
        QWindowSystemInterface::handleTabletEvent(
            window, &pen, QHighDpi::toNativeLocalPosition(window->mapFromGlobal(global), window),
            QHighDpi::toNativePixels(global, window), buttons, buttons ? 0.5 : 0., 0, 0, 0, 0, 0);
        QWindowSystemInterface::flushWindowSystemEvents();
    };
    const QPointF origin = pin.mapToGlobal(pin.rect().center());
    const QPointF delta(QApplication::startDragDistance() + 4, 0);
    tablet(origin, Qt::LeftButton);
    tablet(origin + QPointF(1, 0), Qt::LeftButton);
    require(!Access::interactionActive(pin) && pin.currentNativeGeometry() == original,
            "pen jitter below the drag threshold leaves the pin in place");
    tablet(origin + delta, Qt::LeftButton);
    require(Access::interactionActive(pin), "the pin retains control of a pen drag");
    require(pin.currentNativeGeometry() ==
                original.translated((delta * pin.devicePixelRatioF()).toPoint()),
            "the first pen drag update moves the pin from its press anchor");
    const QPointF end = delta + QPointF(8, 12);
    tablet(origin + end, Qt::NoButton);
    require(!Access::lockInteractionActive(pin) &&
                pin.currentNativeGeometry() ==
                    original.translated((end * pin.devicePixelRatioF()).toPoint()),
            "lifting the pen commits its final position and ends the drag");

    const QRectF viewport = Access::contentViewport(pin);
    const QPointF right = pin.mapToGlobal(QPointF(viewport.right() - 1, viewport.center().y()));
    tablet(right, Qt::LeftButton);
    tablet(right + delta, Qt::LeftButton);
    tablet(right + delta, Qt::NoButton);
    require(pin.currentNativeGeometry().width() ==
                original.width() + qRound(delta.x() * pin.devicePixelRatioF()),
            "a pen drag on the resize band follows the pen while the mouse stays still");

    const QPointF center = pin.mapToGlobal(pin.rect().center());
    nativeMouse(window, QEvent::MouseButtonPress, center, Qt::LeftButton);
    nativeMouse(window, QEvent::MouseMove, center + delta, Qt::LeftButton);
    require(Access::previewNativeMoveActive(pin) && !Access::interactionActive(pin),
            "an ordinary mouse drag still hands off to the Windows move loop");
    nativeMouse(window, QEvent::MouseButtonRelease, center + delta, Qt::NoButton);
}
#endif

void annotationOnFreshPin() {
    auto& store = snow_shot::storage::ApplicationStorage::instance().configuration();
    const auto annotation = definition(Action::Annotation).key();
    const auto close = definition(Action::Close).key();
    const auto restore = qScopeGuard([&, original = store.snapshot()] {
        store.setValues({{annotation, original.value(annotation)}, {close, original.value(close)}});
    });
    require(store.setValues({{close, QJsonObject{}},
                             {annotation, encode({Kind::DoubleClick, Qt::LeftButton})}}),
            "bind annotation mode to left-button double-click");

    PinnedSelectionFixture fixture;
    for (const bool editingEnabled : {true, false}) {
        auto& pin = fixture.add({60, 80}, {240, 180}, [editingEnabled](auto& config) {
            config.enableEditing = editingEnabled;
        });
        auto* canvas = pin.findChild<SnowCanvasWidget*>();
        require(canvas && !pin.findChild<ScreenshotPinnedEditController*>(),
                "a fresh pin starts with a canvas and a deferred annotation controller");
        doubleClick(*canvas, Qt::LeftButton);
        auto* edit = pin.findChild<ScreenshotPinnedEditController*>();
        if (editingEnabled) {
            require(edit && edit->editMode(), "the first double-click enters annotation mode");
            doubleClick(*canvas, Qt::LeftButton);
            require(!edit->editMode(), "the next double-click exits annotation mode");
        } else {
            require(!edit, "a pin with editing disabled ignores the annotation gesture");
        }
    }
}

void doubleClickModifiers() {
    auto& store = snow_shot::storage::ApplicationStorage::instance().configuration();
    const auto menu = definition(Action::Menu).key();
    const auto multiSelect = definition(Action::MultiSelect).key();
    const auto thumbnail = definition(Action::Thumbnail).key();
    const auto original = store.snapshot();
    require(store.setValues(
                {{menu, QJsonObject{}},
                 {multiSelect, encode({Kind::Click, Qt::RightButton})},
                 {thumbnail, encode({Kind::DoubleClick, Qt::RightButton, Qt::AltModifier})}}),
            "assign one button to separate single and double-click actions");

    PinnedSelectionFixture fixture;
    auto& window = fixture.add({60, 80});
    const QPointF global = window.mapToGlobal(window.rect().center());
    click(window, Qt::RightButton);
    require(fixture.selection.isSelected(&window), "first press is an unmodified single click");
    pointer(window, QEvent::MouseButtonDblClick, global, Qt::RightButton, Qt::RightButton,
            Qt::AltModifier);
    pointer(window, QEvent::MouseButtonRelease, global, Qt::RightButton, {}, Qt::AltModifier);
    require(!window.persistenceSnapshot().thumbnailMode,
            "different modifiers never combine into a double-click action");

    click(window, Qt::RightButton, Qt::AltModifier);
    pointer(window, QEvent::MouseButtonDblClick, global, Qt::RightButton, Qt::RightButton,
            Qt::AltModifier);
    pointer(window, QEvent::MouseButtonRelease, global, Qt::RightButton, {}, Qt::AltModifier);
    require(window.persistenceSnapshot().thumbnailMode,
            "two clicks with matching modifiers trigger the double-click action");
    require(store.setValues({{menu, original.value(menu)},
                             {multiSelect, original.value(multiSelect)},
                             {thumbnail, original.value(thumbnail)}}),
            "restore the mouse bindings after double-click tests");
}

void tapShortcut(QWidget& target, Qt::Key key) {
    sendShortcut(target, key);
    releaseShortcut(target, key);
}

auto textPin(const QString& value) {
    return [value](ScreenshotPinnedWindow::Config& config) {
        config.formattedTextDocument = std::make_shared<QTextDocument>();
        config.formattedTextDocument->setPlainText(value);
        config.formattedPlainText = value;
        config.originalClipboardContent.text = value;
    };
}

void copyTextShortcutAvailability() {
    const snow_shot::storage::PinToScreenShortcutSettings shortcuts;
    const snow_shot::storage::DrawingShortcutSettings drawing;
    const auto id = QStringLiteral("copy_text_to_clipboard");
    const auto brush = QStringLiteral("brush");
    const auto previous = shortcuts.shortcuts(id);
    const auto previousBrush = drawing.shortcuts(brush);
    const auto restore = qScopeGuard([&] {
        shortcuts.setShortcuts(id, previous);
        drawing.setShortcuts(brush, previousBrush);
    });
    const snow_shot::shortcuts::ShortcutBindingList shared{QStringLiteral("P")};
    require(drawing.setShortcuts(brush, shared) && shortcuts.setShortcuts(id, shared),
            "share Copy text with Brush");

    PinnedSelectionFixture fixture;
    auto& image = fixture.add({60, 80}, {200, 140});
    const auto text = QStringLiteral("Selected peer");
    auto& peer = fixture.add({280, 80}, {200, 140}, textPin(text));
    Access::editSelectionOffscreen(image, true);
    auto* canvas = image.findChild<SnowCanvasWidget*>();
    require(canvas && canvas->canvasTool() != SnowCanvasTool::FreeDraw,
            "start with Brush inactive on an image-only pin");
    image.activateWindow();
    canvas->setFocus();
    fixture.selection.selectAll({&image, &peer});
    auto* clipboard = QApplication::clipboard();
    const auto original = QStringLiteral("before Copy text");
    clipboard->setText(original);
    tapShortcut(*canvas, Qt::Key_P);
    require(clipboard->text() == text && canvas->canvasTool() != SnowCanvasTool::FreeDraw,
            "Copy text can use a selected peer when the receiving pin has no text");

    fixture.selection.toggleSelection(&image);
    clipboard->setText(original);
    tapShortcut(*canvas, Qt::Key_P);
    require(canvas->canvasTool() == SnowCanvasTool::FreeDraw && clipboard->text() == original,
            "an image outside the text selection yields the shared shortcut to Brush");
}

void textAndHandleBindings() {
    auto& store = snow_shot::storage::ApplicationStorage::instance().configuration();
    require(store.setValues(
                {{definition(Action::ResetZoom).key(), QJsonObject{}},
                 {definition(Action::Menu).key(), encode({Kind::Click, Qt::ForwardButton})}}),
            "assign the menu to side button 2");
    PinnedSelectionFixture fixture;
    auto& a = fixture.add({40, 60}, {200, 140}, textPin(QStringLiteral("First")));
    auto& b = fixture.add({260, 70}, {200, 140}, textPin(QStringLiteral("Second")));
    auto& c = fixture.add({40, 250}, {210, 160}, textPin(QStringLiteral("Third")));
    auto& empty = fixture.add({280, 250});
    fixture.selection.toggleSelection(&b);
    fixture.selection.toggleSelection(&a);
    const snow_shot::storage::PinToScreenShortcutSettings shortcuts;
    const auto textId = QStringLiteral("copy_text_to_clipboard");
    require(shortcuts.setShortcuts(textId, {QStringLiteral("F6")}),
            "bind Copy text while the pins are open");
    for (const bool keyboard : {false, true}) {
        const auto copy = [keyboard](ScreenshotPinnedWindow& pin) {
            if (keyboard) {
                pin.activateWindow();
                pin.setFocus();
                waitForUi(10);
                tapShortcut(pin, Qt::Key_F6);
            } else {
                click(pin, Qt::RightButton, Qt::ShiftModifier);
            }
        };
        copy(a);
        require(QApplication::clipboard()->text() == QStringLiteral("Second\nFirst"),
                "copy text uses selection order");
        copy(c);
        require(QApplication::clipboard()->text() == QStringLiteral("Third"),
                "unselected text copy targets only the receiving window");
        copy(empty);
        require(QApplication::clipboard()->text() == QStringLiteral("Third") && a.isVisible() &&
                    b.isVisible() && c.isVisible() && empty.isVisible(),
                "unavailable text preserves clipboard contents and all pins stay open");
    }
    a.activateWindow();
    QLineEdit input(&a);
    input.show();
    input.setFocus();
    waitForUi(10);
    tapShortcut(input, Qt::Key_F6);
    require(input.hasFocus() && QApplication::clipboard()->text() == QStringLiteral("Third"),
            "Copy text respects text input focus");
    input.hide();
    a.setFocus();
    require(shortcuts.setShortcuts(textId, {}), "clear Copy text on open pins");
    tapShortcut(a, Qt::Key_F6);
    require(QApplication::clipboard()->text() == QStringLiteral("Third"),
            "clearing Copy text releases its key immediately");
    const auto copyText = definition(Action::CopyText).key();
    const auto menu = definition(Action::Menu).key();
    const auto close = definition(Action::Close).key();
    const auto original = store.snapshot();
    const auto leftDouble = encode({Kind::DoubleClick, Qt::LeftButton});
    require(store.setValues({{close, QJsonObject{}}, {copyText, leftDouble}}),
            "bind Copy text to an unmodified left double-click");
    doubleClick(a, Qt::LeftButton);
    require(QApplication::clipboard()->text() == QStringLiteral("Second\nFirst") &&
                fixture.selection.selectedCount() == 2,
            "both releases of a double-click preserve the selected copy targets");
    require(store.setValues({{copyText, original.value(copyText)}, {menu, leftDouble}}),
            "bind Menu to an unmodified left double-click");
    doubleClick(a, Qt::LeftButton);
    auto* groupMenu = a.findChild<adqt::widgets::AdContextMenu*>(
        QStringLiteral("screenshotPinnedMultiSelectionMenu"));
    require(groupMenu && groupMenu->isPopupVisible(),
            "a double-click opens the multi-selection menu");
    groupMenu->hide();
    click(a, Qt::LeftButton);
    translation_tests::waitUntil([&] { return fixture.selection.selectedCount() == 0; },
                                 "a lone left click still clears the selection");
    require(store.setValues({{menu, original.value(menu)}, {close, original.value(close)}}),
            "restore the Menu and Close bindings");
    click(empty, Qt::RightButton);
    require(!Access::contextMenu(empty)->isPopupVisible(), "the old menu binding is released");
    click(empty, Qt::ForwardButton);
    require(Access::contextMenu(empty)->isPopupVisible(),
            "a side-button click opens the window menu");
    Access::contextMenu(empty)->hide();
    auto& hide = Access::hideToTop(empty);
    require(hide.enter(screenshot_pinned_hide_to_top::screenGeometry(empty.screen())),
            "enter hide-at-top");
    hide.animation().setCurrentTime(250);
    require(hide.handleWidget()->isVisible(), "hidden window provides a visible handle");
    click(*hide.handleWidget(), Qt::ForwardButton);
    require(Access::contextMenu(empty)->isPopupVisible(),
            "the handle resolves the same menu binding while its window is hidden");
    Access::contextMenu(empty)->hide();
}

void recognitionBindings() {
    auto config = cachedOcrPinConfig(nullptr);
    snow_shot::presentation::PinnedWindowSelectionController selection;
    ScreenshotPinnedWindow window;
    const auto close = qScopeGuard([&] { window.close(); });
    auto* session = Access::hiddenSelectionOffscreen(window, config);
    Access::attachSelection(window, selection);
    session->activate(ScreenshotRecognitionSessionController::Mode::Text);
    waitForUi(20);
    auto* content = window.findChild<ScreenshotRecognitionWindow*>();
    require(content && content->isVisible(), "pin displays cached OCR results");
    auto* layer = content->findChild<QGraphicsView*>(QStringLiteral("snowShotOcrTextLayer"));
    require(layer && !ocrGlyphItems(layer).isEmpty(), "recognition text is rendered");
    const QRectF glyph = ocrGlyphItems(layer).front()->sceneBoundingRect();
    const QPoint text = layer->viewport()->mapTo(
        content,
        layer->mapFromScene(QPointF(glyph.left() + glyph.width() / 4, glyph.center().y())));
    require(!content->isOcrBackgroundAt(text), "press targets selectable OCR text");
    const QPointF origin = content->mapToGlobal(text);
    auto& configStore = snow_shot::storage::ApplicationStorage::instance().configuration();
    const auto copyKey = definition(Action::Copy).key();
    const auto restoreCopy =
        qScopeGuard([&, old = configStore.value(copyKey)] { configStore.setValue(copyKey, old); });
    require(
        configStore.setValue(copyKey, encode({Kind::Click, Qt::MiddleButton, Qt::ShiftModifier})),
        "bind regular Copy to Shift+middle");
    QApplication::clipboard()->setText(QStringLiteral("previous clipboard"));
    pointer(*content, QEvent::MouseButtonPress, origin, Qt::MiddleButton, Qt::MiddleButton,
            Qt::ShiftModifier);
    pointer(*content, QEvent::MouseButtonRelease, origin, Qt::MiddleButton, {}, Qt::ShiftModifier);
    require(QApplication::clipboard()->text() == QStringLiteral("Saved OCR"),
            "the configured click copies recognition content over a selectable glyph");

    pointer(*content, QEvent::MouseButtonPress, origin, Qt::LeftButton, Qt::LeftButton,
            Qt::ControlModifier);
    pointer(*content, QEvent::MouseButtonRelease, origin, Qt::LeftButton, {}, Qt::ControlModifier);
    require(selection.isSelected(&window), "the default Multi-select click works over OCR glyphs");

    pointer(*content, QEvent::MouseButtonPress, origin, Qt::LeftButton, Qt::LeftButton,
            Qt::ControlModifier);
    const QPointF end = origin + QPointF(QApplication::startDragDistance() + 24, 0);
    pointer(*content, QEvent::MouseMove, end, Qt::NoButton, Qt::LeftButton, Qt::ControlModifier);
    pointer(*content, QEvent::MouseButtonRelease, end, Qt::LeftButton, {}, Qt::ControlModifier);
    require(selection.isSelected(&window) && content->textSelectionClipboardMimeData(),
            "dragging hands the original press to OCR selection without toggling the pin");

    auto& store = snow_shot::storage::ApplicationStorage::instance().configuration();
    const auto menu = definition(Action::Menu).key();
    const auto multiSelect = definition(Action::MultiSelect).key();
    const auto restore = qScopeGuard([&, old = store.snapshot()] {
        store.setValues({{menu, old.value(menu)}, {multiSelect, old.value(multiSelect)}});
    });
    require(store.setValues({{menu, encode({Kind::Click, Qt::ForwardButton})},
                             {multiSelect, encode({Kind::Click, Qt::RightButton})}}),
            "move the menu and bind right-click to Multi-select");
    for (const bool contextOnPress : {true, false}) {
        const bool wasSelected = selection.isSelected(&window);
        const auto sendContext = [&] {
            QContextMenuEvent context(QContextMenuEvent::Mouse, text, origin.toPoint());
            context.ignore();
            require(QApplication::sendEvent(content, &context) && context.isAccepted(),
                    "the pin suppresses the native mouse context event");
        };
        pointer(*content, QEvent::MouseButtonPress, origin, Qt::RightButton, Qt::RightButton, {});
        if (contextOnPress)
            sendContext();
        pointer(*content, QEvent::MouseButtonRelease, origin, Qt::RightButton, {}, {});
        if (!contextOnPress)
            sendContext();
        require(selection.isSelected(&window) != wasSelected && session->active() &&
                    !QApplication::activePopupWidget(),
                "the rebound right-click executes through OCR without opening its native menu");
    }
}

void displayedTextDragBindings() {
    IsolatedPinnedStorage storage;
    const snow_shot::storage::PinToScreenSettings settings;
    auto& store = snow_shot::storage::ApplicationStorage::instance().configuration();
    auto config = cachedOcrPinConfig(nullptr);
    config.recognitionResults.translatedText =
        std::make_shared<ScreenshotOcrPresentation>(*config.recognitionResults.text->presentation);
    config.recognitionResults.translatedText->setLineText(0, QStringLiteral("Translation"));
    for (const bool translated : {false, true}) {
        ScreenshotPinnedWindow window;
        auto* session = Access::hiddenSelectionOffscreen(window, config);
        session->activate(ScreenshotRecognitionSessionController::Mode::Text);
        if (translated)
            require(session->activateCachedTextTranslation(), "activate translated text");
        Access::installFailingPlatform(window);
        auto* content = window.findChild<ScreenshotRecognitionWindow*>();
        require(content && content->boxSelectionEnabled(), "start with default box selection");
        const auto point = [&](int x, int y) {
            return Access::recognitionPoint(window, *content, x, y);
        };
        const auto gesture = [&](QPoint start, QPoint delta, Qt::KeyboardModifiers keys = {}) {
            const QPointF origin = content->mapToGlobal(start);
            pointer(*content, QEvent::MouseButtonPress, origin, Qt::LeftButton, Qt::LeftButton,
                    keys);
            pointer(*content, QEvent::MouseMove, origin + delta, Qt::NoButton, Qt::LeftButton,
                    keys);
            pointer(*content, QEvent::MouseButtonRelease, origin + delta, Qt::LeftButton, {}, keys);
        };
        const auto blank = point(24, 28);
        const auto text = point(100, 60);
        const auto block = content->mapTo(&window, text);
        const auto background = content->mapTo(&window, blank);
        require(!Access::cropAllowed(window) && !Access::exportEligible(window, background) &&
                    !content->isOcrBackgroundAt(text),
                "visible box selection reserves blank drags");
        pointer(*content, QEvent::MouseButtonPress, content->mapToGlobal(blank), Qt::LeftButton,
                Qt::LeftButton, {});
        require(content->lineBoxSelectionActive() &&
                    settings.setRectangularTextSelectionWhenDisplayed(false) &&
                    !content->lineBoxSelectionActive() && !content->boxSelectionEnabled(),
                "a live switch change releases an in-progress rectangle");
        pointer(*content, QEvent::MouseButtonRelease, content->mapToGlobal(blank), Qt::LeftButton,
                {}, {});
        require(Access::cropAllowed(window) && Access::exportEligible(window, background) &&
                    !Access::exportEligible(window, block),
                "blank space accepts crop and drag image while text stays selectable");
        Access::setLock(window, true);
        const auto locked = window.currentNativeGeometry();
        gesture(blank, {26, 14});
        require(window.currentNativeGeometry() == locked && !Access::cropAllowed(window),
                "disabled rectangles still respect the independent lock");
        Access::setLock(window, false);
        gesture(content->rect().topLeft(), {26, 14});
        const auto moved = window.currentNativeGeometry();
        require(moved.topLeft() != locked.topLeft() && moved.size() == locked.size(),
                "an ordinary corner drag moves the pin without resizing");
        gesture(text, {24, 13}, Qt::AltModifier);
        require(window.currentNativeGeometry().topLeft() != moved.topLeft(),
                "force move still works over text with rectangles disabled");
        const auto move = definition(Action::Move).key();
        const auto crop = definition(Action::Crop).key();
        const auto image = definition(Action::Export).key();
        require(
            store.setValues({{move, QJsonObject{}}, {image, encode({Kind::Drag, Qt::LeftButton})}}),
            "assign the primary drag to image export");
        pointer(*content, QEvent::MouseButtonPress, content->mapToGlobal(blank), Qt::LeftButton,
                Qt::LeftButton, {});
        require(Access::exportGesture(window),
                "the configured export gesture starts on blank space");
        pointer(*content, QEvent::MouseButtonRelease, content->mapToGlobal(blank), Qt::LeftButton,
                {}, {});
        gesture(text, {52, 0});
        require(content->textSelectionClipboardMimeData() && !Access::exportGesture(window),
                "an image drag binding does not steal character selection");
        content->clearOcrSelection();
        require(store.setValues({{image, encode(definition(Action::Export).factory)},
                                 {crop, encode({Kind::Drag, Qt::LeftButton})}}),
                "bind plain left dragging to crop");
        const auto full = Access::visibleCrop(window);
        gesture(text, {52, 0});
        require(content->textSelectionClipboardMimeData() && Access::visibleCrop(window) == full,
                "an unmodified drag over text still selects characters with a custom binding");
        gesture(blank, point(260, 145) - blank);
        const auto cropped = Access::visibleCrop(window);
        require(cropped.width() < full.width() && cropped.height() < full.height() &&
                    session->active(),
                "the configured left drag crops from a blank area");
        gesture(point(44, 116), {16, 0}, Qt::ShiftModifier);
        require(Access::visibleCrop(window).topLeft() != cropped.topLeft(),
                "the configured pan gesture can reposition a crop over displayed text");
        session->deactivate();
        auto* quick = pinnedQuickTextSelectionAction(window);
        require(Access::hiddenSelection(window) && !content->boxSelectionEnabled(),
                "quick selection works while rectangles are disabled");
        quick->trigger();
        require(!Access::hiddenSelection(window), "the pin can disable quick selection");
        quick->trigger();
        require(Access::hiddenSelection(window) && !content->boxSelectionEnabled(),
                "re-enabling quick selection leaves rectangles disabled");
        require(store.setValues({{move, encode(definition(Action::Move).factory)},
                                 {crop, encode(definition(Action::Crop).factory)}}) &&
                    settings.setRectangularTextSelectionWhenDisplayed(true),
                "restore mouse defaults");
    }

    ScreenshotPinnedWindow editing;
    auto* session = Access::hiddenSelectionOffscreen(editing, config);
    require(settings.setRectangularTextSelectionWhenDisplayed(false),
            "disable rectangular selection");
    Access::editSelectionOffscreen(editing, true);
    session->activate(ScreenshotRecognitionSessionController::Mode::Text);
    auto* content = editing.findChild<ScreenshotRecognitionWindow*>();
    require(
        content && content->boxSelectionEnabled() &&
            !Access::decorationResizeHandle(editing, Access::contentViewport(editing).topLeft()),
        "annotation retains rectangular selection and blocks edge resizing");
}

void recognitionResizeEdges() {
    using Mode = ScreenshotRecognitionSessionController::Mode;
    IsolatedPinnedStorage storage;
    snow_shot::presentation::PinnedWindowSelectionController selection;
    ScreenshotPinnedWindow window;
    ScreenshotPinnedWindow peer;
    auto config = cachedOcrPinConfig(nullptr);
    config.recognitionResults.qr = ScreenshotQrRecognitionResult{{QStringLiteral("QR")}, {}, {}};
    config.recognitionResults.translatedText =
        std::make_shared<ScreenshotOcrPresentation>(*config.recognitionResults.text->presentation);
    config.recognitionResults.translatedText->setLineText(0, QStringLiteral("Translation"));
    SnowShotTableResult table;
    table.html = QStringLiteral("<table><tr><td>Cell</td></tr></table>");
    config.recognitionResults.table = table;
    auto* session = Access::hiddenSelectionOffscreen(window, config);
    Access::hiddenSelectionOffscreen(peer, cachedOcrPinConfig(nullptr));
    Access::attachSelection(window, selection);
    Access::attachSelection(peer, selection);
    const auto corner = [](const ScreenshotPinnedWindow& pin) {
        return Access::decorationResizeHandle(pin, Access::contentViewport(pin).topLeft());
    };
    const auto checkEdges = [](ScreenshotPinnedWindow& pin) {
        const auto bounds = Access::contentViewport(pin).toAlignedRect();
        for (const QPoint p : {bounds.topLeft(), bounds.topRight(), bounds.bottomLeft(),
                               bounds.bottomRight(), QPoint(bounds.left(), bounds.center().y()),
                               QPoint(bounds.right(), bounds.center().y()),
                               QPoint(bounds.center().x(), bounds.top()),
                               QPoint(bounds.center().x(), bounds.bottom())}) {
            pointer(pin, QEvent::MouseMove, pin.mapToGlobal(p), Qt::NoButton, {}, {});
            const auto shape = pin.cursor().shape();
            require(!Access::decorationResizeHandle(pin, p) && shape != Qt::SizeHorCursor &&
                        shape != Qt::SizeVerCursor && shape != Qt::SizeFDiagCursor &&
                        shape != Qt::SizeBDiagCursor,
                    "recognition suppresses edge and corner resize cursors");
        }
    };
    selection.selectAll({&window, &peer});
    for (auto mode : {Mode::Text, Mode::Qr, Mode::Table}) {
        const auto handle = corner(peer);
        require(handle && corner(window), "hidden OCR retains normal resize handles");
        session->activate(mode);
        require(session->active() && session->mode() == mode,
                "the selected recognition tool is active");
        checkEdges(window);
        checkEdges(peer);
        require(!selection.beginGeometry(&peer, peer.mapToGlobal(QPoint()), handle) &&
                    !selection.beginGeometry(&window, window.mapToGlobal(QPoint()), handle),
                "a selected peer cannot start a shared edge resize");
        require(selection.beginGeometry(&peer, peer.mapToGlobal(peer.rect().center())),
                "the selection can still move");
        selection.endGeometry(true);
        require(!selection.scaleBy(&peer, 110.0), "plain recognition keeps its zoom restriction");
        if (mode == Mode::Text) {
            require(session->activateCachedTextTranslation(),
                    "show translated text for wheel zoom");
            checkEdges(window);
            checkEdges(peer);
            require(selection.scaleBy(&peer, 110.0) && selection.scaleBy(&peer, 100.0),
                    "shared wheel scaling still works during original-image translation");
        }
        selection.clearSelection();
        require(corner(peer) && !corner(window), "the unselected peer regains its resize handles");
        selection.selectAll({&window, &peer});
        require(!corner(peer), "joining an active recognition pin disables resizing");
        session->deactivate();
        require(corner(window) && corner(peer), "closing recognition restores group resizing");
    }
    selection.clearSelection();
}

void copyAndCloseShortcut() {
    const snow_shot::storage::PinToScreenShortcutSettings shortcuts;
    const auto id = QStringLiteral("copy_to_clipboard_and_close");
    const auto previous = shortcuts.shortcuts(id);
    const auto restore = qScopeGuard([&] { shortcuts.setShortcuts(id, previous); });
    PinnedSelectionFixture fixture;
    auto& source = fixture.add({60, 80});
    auto& peer = fixture.add({260, 80});
    fixture.selection.selectAll({&source, &peer});
    source.activateWindow();
    source.setFocus();
    waitForUi(10);
    require(shortcuts.setShortcuts(id, {QStringLiteral("F7")}),
            "bind Copy and close on the selected pin");
    const auto previousCopy = ScreenshotClipboardService::reservePublication();
    source.setProperty("saveDialogOpen", true);
    tapShortcut(source, Qt::Key_F7);
    source.setProperty("saveDialogOpen", false);
    require(ScreenshotClipboardService::publicationCurrent(previousCopy),
            "a save dialog blocks Copy and close");
    sendShortcut(source, Qt::Key_F7);
    source.setProperty("saveDialogOpen", true);
    releaseShortcut(source, Qt::Key_F7);
    source.setProperty("saveDialogOpen", false);
    require(ScreenshotClipboardService::publicationCurrent(previousCopy),
            "a save dialog opened while the key is held cancels Copy and close");
    sendShortcut(source, Qt::Key_F7);
    sendShortcut(source, Qt::Key_F7, Qt::NoModifier, true);
    require(ScreenshotClipboardService::publicationCurrent(previousCopy) && source.isVisible(),
            "press and auto-repeat leave Copy and close pending until release");
    releaseShortcut(source, Qt::Key_F7);
    require(!ScreenshotClipboardService::publicationCurrent(previousCopy) && source.isVisible(),
            "releasing Copy and close starts the copy before requesting closure");
    Access::copyCurrentViewport(peer);
    translation_tests::waitUntil(
        [&] { return !Access::exportArtifact(source) && !Access::exportArtifact(peer); },
        "a newer clipboard request supersedes the shortcut");
    require(source.isVisible(), "a superseded keyboard copy leaves its pin open");
    QApplication::clipboard()->setText(QStringLiteral("before successful copy"));
    tapShortcut(source, Qt::Key_F7);
    translation_tests::waitUntil([&] { return !source.sourcePinAvailable(); },
                                 "Copy and close finishes the normal close request");
    require(!exportedClipboardImage().isNull() && peer.sourcePinAvailable() && fixture.closed == 1,
            "the shortcut copies the image and closes only the source pin");
}

void failedCopyKeepsSource() {
    const snow_shot::storage::ScreenshotSettings settings;
    require(settings.setCopyImageFileToClipboard(true) &&
                settings.setAutoSaveFilenameFormat(emptyExportFilenameFormat()),
            "configure a file copy with no usable filename");
    PinnedSelectionFixture fixture;
    auto& window = fixture.add({60, 80});
    Access::editSelectionOffscreen(window, true);
    auto* edit = window.findChild<ScreenshotPinnedEditController*>();
    auto* canvas = window.findChild<SnowCanvasWidget*>();
    require(edit && edit->editMode() && canvas, "enter annotation mode before failed copy");
    QApplication::clipboard()->setText(QStringLiteral("previous clipboard"));
    const snow_shot::storage::PinToScreenShortcutSettings shortcuts;
    const auto id = QStringLiteral("copy_to_clipboard_and_close");
    require(shortcuts.setShortcuts(id, {QStringLiteral("F7")}), "bind Copy and close in edit mode");
    for (const bool keyboard : {false, true}) {
        const auto previousCopy = ScreenshotClipboardService::reservePublication();
        if (keyboard) {
            window.activateWindow();
            canvas->setFocus();
            waitForUi(10);
            tapShortcut(*canvas, Qt::Key_F7);
        } else {
            click(*canvas, Qt::MiddleButton);
        }
        require(!ScreenshotClipboardService::publicationCurrent(previousCopy),
                "Copy and close requests a clipboard export from annotation mode");
        translation_tests::waitUntil([&] { return !Access::exportArtifact(window); },
                                     "failed clipboard file export settles");
        QCoreApplication::processEvents();
        require(window.isVisible() && edit->editMode() &&
                    QApplication::clipboard()->text() == QStringLiteral("previous clipboard"),
                "failed copy preserves the annotation mode, window and clipboard");
    }
    require(shortcuts.setShortcuts(id, {}), "clear Copy and close");
}

void wheelCancelsCropGestures() {
    PinnedSelectionFixture fixture;
    auto& window = fixture.add({60, 80}, {240, 180});
    auto* canvas = window.findChild<SnowCanvasWidget*>();
    require(canvas, "pin canvas exists for crop gesture testing");
    const QPointF origin = canvas->mapToGlobal(canvas->rect().center());
    const QPointF end = origin + QPointF(QApplication::startDragDistance() + 15, 25);
    const double initialScale = Access::scale(window);
    pointer(*canvas, QEvent::MouseButtonPress, origin, Qt::RightButton, Qt::RightButton, {});
    pointer(*canvas, QEvent::MouseMove, end, Qt::NoButton, Qt::RightButton, {});
    require(Access::cropSelecting(window), "right drag starts a crop");
    wheel(*canvas, {0, 120}, {}, Qt::RightButton);
    require(!Access::cropSelecting(window) && Access::scale(window) > initialScale,
            "wheel zoom cancels the crop before applying the new scale");
    pointer(*canvas, QEvent::MouseButtonRelease, end, Qt::RightButton, {}, {});
    require(!window.persistenceSnapshot().cropRect,
            "releasing a canceled crop does not commit its rectangle");

    const QPointF nextOrigin = canvas->mapToGlobal(canvas->rect().center());
    const QPointF nextEnd = nextOrigin + (end - origin);
    pointer(*canvas, QEvent::MouseButtonPress, nextOrigin, Qt::RightButton, Qt::RightButton, {});
    wheel(*canvas, {0, 120}, {}, Qt::RightButton);
    pointer(*canvas, QEvent::MouseMove, nextEnd, Qt::NoButton, Qt::RightButton, {});
    require(!Access::cropSelecting(window), "wheel also discards the pending crop origin");
    pointer(*canvas, QEvent::MouseButtonRelease, nextEnd, Qt::RightButton, {}, {});

    require(Access::crop(window, {55, 40, 110, 90}), "set an interior crop before panning");
    const auto crop = window.persistenceSnapshot().cropRect;
    const double croppedScale = Access::scale(window);
    const QPointF center = canvas->mapToGlobal(canvas->rect().center());
    const QPointF panned = center + QPointF(QApplication::startDragDistance() + 8, 4);
    pointer(*canvas, QEvent::MouseButtonPress, center, Qt::LeftButton, Qt::LeftButton,
            Qt::ShiftModifier);
    pointer(*canvas, QEvent::MouseMove, panned, Qt::NoButton, Qt::LeftButton, Qt::ShiftModifier);
    require(window.persistenceSnapshot().cropRect != crop, "the drag pans the cropped image");
    wheel(*canvas, {0, 120}, {}, Qt::LeftButton);
    pointer(*canvas, QEvent::MouseButtonRelease, panned, Qt::LeftButton, {}, {});
    require(window.persistenceSnapshot().cropRect == crop && Access::scale(window) > croppedScale,
            "wheel zoom cancels the pan and keeps the original crop");
}

void cropBindings() {
    const snow_shot::storage::PinToScreenShortcutSettings shortcuts;
    auto& store = snow_shot::storage::ApplicationStorage::instance().configuration();
    const auto applyId = QStringLiteral("apply_crop");
    const auto cancelId = QStringLiteral("cancel_crop");
    const auto applyKey = definition(Action::ApplyCrop).key();
    const auto cancelKey = definition(Action::CancelCrop).key();
    for (const bool live : {false, true}) {
        for (const bool keyboard : {false, true}) {
            ScreenshotPinnedWindow window;
            if (live) {
                live_pinned_tests::present(
                    window,
                    live_pinned_tests::config(std::make_shared<live_pinned_tests::FakeSource>()));
            } else {
                Access::prepareReplacement(window, pinned_crop_tests::config());
                window.show();
            }
            window.activateWindow();
            window.setFocus();
            waitForUi(10);
            const auto full = Access::visibleCrop(window);
            const auto originalSize = Access::originalImage(window).size();
            const auto crop = full.adjusted(20, 10, -20, -10);
            const auto apply = [&] {
                if (keyboard)
                    sendShortcut(window, Qt::Key_F6);
                else
                    click(window, Qt::BackButton, Qt::ShiftModifier);
            };
            const auto cancel = [&] {
                if (keyboard)
                    sendShortcut(window, Qt::Key_F7);
                else
                    doubleClick(window, Qt::ForwardButton);
            };

            require(shortcuts.setShortcuts(applyId, {QStringLiteral("F6")}) &&
                        shortcuts.setShortcuts(cancelId, {QStringLiteral("F7")}) &&
                        store.setValues(
                            {{applyKey, encode({Kind::Click, Qt::BackButton, Qt::ShiftModifier})},
                             {cancelKey, encode({Kind::DoubleClick, Qt::ForwardButton})}}),
                    "bind crop actions before a crop exists");
            apply();
            cancel();
            require(!Access::cropApplying(window) && Access::visibleCrop(window) == full,
                    "crop commands leave an uncropped pin unchanged");
            require(Access::crop(window, crop), "select a crop after binding the actions");
            Access::contextMenu(window);
            auto* applyAction = Access::applyCropAction(window);
            auto* cancelAction = Access::cancelCropAction(window);
            require(applyAction && cancelAction &&
                        applyAction->text().endsWith(QStringLiteral("\tF6")) &&
                        cancelAction->text().endsWith(QStringLiteral("\tF7")),
                    "both crop actions show their configured shortcuts");

            Access::setLock(window, true);
            apply();
            cancel();
            require(!Access::cropApplying(window) && Access::visibleCrop(window) == crop,
                    "locked pins reject crop commands");
            Access::setLock(window, false);
            if (keyboard) {
                const auto center =
                    ScreenshotLivePinnedWindowTestAccess::contentGeometry(window).center();
                require(Access::beginCrop(window, center), "start a nested crop selection");
                apply();
                cancel();
                require(Access::cropSelecting(window) && !Access::cropApplying(window) &&
                            Access::visibleCrop(window) == crop,
                        "crop commands cannot change a crop during selection");
                Access::endCrop(window, center, true);
            }
            cancel();
            require(Access::visibleCrop(window) == full &&
                        Access::originalImage(window).size() == originalSize,
                    "cancel restores the full viewport");
            require(Access::crop(window, crop), "select a second crop without reloading bindings");
            apply();
            translation_tests::waitUntil([&] { return !Access::cropApplying(window); },
                                         "configured apply finishes");
            const auto appliedSize = Access::originalImage(window).size();
            require(appliedSize != originalSize && Access::visibleCrop(window) == crop &&
                        window.isLiveWindow() == live,
                    "apply commits the crop and preserves the source type");

            require(shortcuts.setShortcuts(applyId, {}) && shortcuts.setShortcuts(cancelId, {}) &&
                        store.setValues({{applyKey, QJsonObject{}}, {cancelKey, QJsonObject{}}}) &&
                        !applyAction->text().contains(u'\t') &&
                        !cancelAction->text().contains(u'\t'),
                    "clearing shortcuts updates the existing menu");
            const auto smaller = crop.adjusted(4, 4, -4, -4);
            require(Access::crop(window, smaller), "select a smaller crop");
            apply();
            cancel();
            require(!Access::cropApplying(window) && Access::visibleCrop(window) == smaller &&
                        Access::originalImage(window).size() == appliedSize,
                    "cleared bindings no longer apply or cancel a crop");
        }
    }
}

void selectedLifecycleBindings() {
    const snow_shot::storage::PinToScreenShortcutSettings shortcuts;
    const snow_shot::storage::PinToScreenSettings settings;
    auto& store = snow_shot::storage::ApplicationStorage::instance().configuration();
    const auto original = store.snapshot();
    const bool oldConfirm = settings.confirmBeforeDestroyingWindow();
    const auto closeKey = QStringLiteral("close_window");
    const auto destroyKey = QStringLiteral("destroy_window");
    const auto oldClose = shortcuts.shortcuts(closeKey);
    const auto oldDestroy = shortcuts.shortcuts(destroyKey);
    const auto restore = qScopeGuard([&] {
        for (const auto action : {Action::Close, Action::Destroy}) {
            const auto key = definition(action).key();
            store.setValue(key, original.value(key));
        }
        shortcuts.setShortcuts(closeKey, oldClose);
        shortcuts.setShortcuts(destroyKey, oldDestroy);
        settings.setConfirmBeforeDestroyingWindow(oldConfirm);
    });
    require(shortcuts.setShortcuts(closeKey, {QStringLiteral("F6")}) &&
                shortcuts.setShortcuts(destroyKey, {QStringLiteral("F7")}) &&
                settings.setConfirmBeforeDestroyingWindow(false) &&
                store.setValues(
                    {{definition(Action::Close).key(), encode({Kind::DoubleClick, Qt::BackButton})},
                     {definition(Action::Destroy).key(),
                      encode({Kind::Click, Qt::ForwardButton, Qt::AltModifier})}}),
            "configure independent close and destroy bindings");
    for (const bool keyboard : {false, true}) {
        for (const bool destroy : {false, true}) {
            PinnedSelectionFixture fixture;
            auto& owner = fixture.add({60, 80});
            auto& peer = fixture.add({260, 80});
            auto& other = fixture.add({460, 80});
            fixture.selection.selectAll({&peer, &owner});
            owner.activateWindow();
            owner.setFocus();
            waitForUi(10);
            if (keyboard) {
                const auto key = destroy ? Qt::Key_F7 : Qt::Key_F6;
                sendShortcut(owner, key);
                require(owner.sourcePinAvailable() && peer.sourcePinAvailable(),
                        "closing shortcuts wait for release");
                PhysicalKeyEvent release(QEvent::KeyRelease, key, Qt::NoModifier);
                QCoreApplication::sendEvent(&owner, &release);
            } else if (destroy) {
                click(owner, Qt::ForwardButton, Qt::AltModifier);
            } else {
                doubleClick(owner, Qt::BackButton);
            }
            require(!owner.sourcePinAvailable() && !peer.sourcePinAvailable() &&
                        other.sourcePinAvailable() && fixture.closed == (destroy ? 0 : 2) &&
                        fixture.repository.summaries().size() == (destroy ? 1 : 3),
                    "a configured lifecycle binding acts on both selected pins only");
        }
    }
}

void selectedLockBindings() {
    const snow_shot::storage::PinToScreenShortcutSettings shortcuts;
    const auto id = QStringLiteral("toggle_lock");
    auto& store = snow_shot::storage::ApplicationStorage::instance().configuration();
    const auto gestureKey = definition(Action::Lock).key();
    const auto previousGesture = store.snapshot().value(gestureKey);
    const auto previousKeys = shortcuts.shortcuts(id);
    const auto restore = qScopeGuard([&] {
        store.setValue(gestureKey, previousGesture);
        shortcuts.setShortcuts(id, previousKeys);
    });
    require(
        shortcuts.setShortcuts(id, {QStringLiteral("F6")}) &&
            store.setValue(gestureKey, encode({Kind::Click, Qt::ForwardButton, Qt::AltModifier})),
        "configure lock mode for both input devices");
    PinnedSelectionFixture fixture;
    auto& first = fixture.add({60, 80});
    auto& second = fixture.add({260, 80});
    auto& other = fixture.add({460, 80});
    Access::setLock(first, true);
    fixture.selection.selectAll({&first, &second});
    auto& menu = fixture.menu(first);
    auto& lock = pinnedSelectionAction(menu, QStringLiteral("screenshotPinnedSelectionLock"));
    auto* align = menu.findChild<adqt::widgets::AdContextMenu*>(
        QStringLiteral("screenshotPinnedSelectionAlignmentMenu"));
    require(align && !lock.isChecked() && !align->menuAction()->isEnabled(),
            "a mixed selection leaves lock mode unchecked and disables alignment");
    menu.hide();
    first.activateWindow();
    first.setFocus();
    waitForUi(10);
    sendShortcut(first, Qt::Key_F6);
    require(first.persistenceSnapshot().lockedMode && second.persistenceSnapshot().lockedMode &&
                !other.persistenceSnapshot().lockedMode && lock.isChecked(),
            "a shortcut on the locked member locks the mixed selection");
    click(second, Qt::ForwardButton, Qt::AltModifier);
    require(!first.persistenceSnapshot().lockedMode && !second.persistenceSnapshot().lockedMode &&
                !lock.isChecked() && align->menuAction()->isEnabled(),
            "a configured gesture unlocks the complete selection and refreshes the menu");
    click(other, Qt::ForwardButton, Qt::AltModifier);
    require(other.persistenceSnapshot().lockedMode && !first.persistenceSnapshot().lockedMode &&
                !second.persistenceSnapshot().lockedMode && fixture.selection.selectedCount() == 2,
            "a lock gesture on an unselected pin affects that pin alone");
    materializePinnedMenuTree(first);
    auto* single = first.findChild<QAction*>(QStringLiteral("screenshotPinnedLockAction"));
    require(single, "the ordinary menu exposes lock mode");
    single->trigger();
    require(first.persistenceSnapshot().lockedMode && second.persistenceSnapshot().lockedMode,
            "the ordinary Lock mode action resolves the same selection as other inputs");
}

void windowManagementBindings() {
    auto& store = snow_shot::storage::ApplicationStorage::instance().configuration();
    const snow_shot::storage::PinToScreenShortcutSettings shortcuts;
    const struct {
        Action action;
        Qt::MouseButton button;
        Qt::KeyboardModifiers modifiers;
        Qt::Key key;
    } commands[] = {
        {Action::ShowAllWindows, Qt::BackButton, Qt::ShiftModifier, Qt::Key_F6},
        {Action::HideOtherWindows, Qt::ForwardButton, Qt::ShiftModifier, Qt::Key_F7},
        {Action::CloseOtherWindows, Qt::BackButton, Qt::AltModifier, Qt::Key_F8},
        {Action::CloseAllWindows, Qt::ForwardButton, Qt::AltModifier, Qt::Key_F9},
    };
    for (const auto& cmd : commands) {
        const auto& action = definition(cmd.action);
        require(
            shortcuts.setShortcuts(QString::fromLatin1(action.id),
                                   {QKeySequence(cmd.key).toString(QKeySequence::PortableText)}) &&
                store.setValue(action.key(), encode({Kind::Click, cmd.button, cmd.modifiers})),
            "configure both inputs for a window management command");
    }
    require(
        store.setValues(
            {{definition(Action::ClickThrough).key(), encode({Kind::DoubleClick, Qt::BackButton})},
             {definition(Action::Lock).key(), encode({Kind::Click, Qt::ForwardButton})}}),
        "configure click-through and lock gestures");

    for (bool keyboard : {false, true}) {
        PinnedSelectionFixture fixture;
        auto& pin = fixture.add({60, 80});
        auto& other = fixture.add({260, 80});
        const auto groupId = fixture.groups.createGroup(QStringLiteral("Parked"));
        require(groupId.has_value(), "create an inactive group");
        auto& parked = fixture.add({450, 80});
        parked.setGroupId(*groupId);
        const auto invoke = [keyboard, &other](ScreenshotPinnedWindow& target, const auto& cmd) {
            if (keyboard) {
                sendShortcut(target, cmd.key);
                if (cmd.action == Action::CloseOtherWindows)
                    require(other.isVisible(),
                            "close others keeps its target visible until release");
                if (cmd.action == Action::CloseAllWindows)
                    require(target.isVisible(),
                            "close all keeps the invoking pin visible until release");
                PhysicalKeyEvent release(QEvent::KeyRelease, cmd.key, Qt::NoModifier);
                QCoreApplication::sendEvent(&target, &release);
            } else {
                click(target, cmd.button, cmd.modifiers);
            }
        };
        {
            ScreenshotPinnedWindow live;
            int visibilityRequests = 0;
            auto config =
                live_pinned_tests::config(std::make_shared<live_pinned_tests::FakeSource>());
            config.showAllWindowsRequested = [&] { ++visibilityRequests; };
            config.hideOtherWindowsRequested = [&](const QString&) { ++visibilityRequests; };
            live_pinned_tests::present(live, config);
            live.activateWindow();
            live.setFocus();
            waitForUi(10);
            for (const auto& cmd : commands)
                invoke(live, cmd);
            require(visibilityRequests == 0 && live.isVisible() && pin.isVisible() &&
                        other.isVisible(),
                    "live pin input cannot invoke the omitted management commands");
            live.closeLiveWindow();
        }
        pin.activateWindow();
        pin.setFocus();
        waitForUi(10);
        int shows = 0;
        QString exceptId;
        QObject::connect(
            &fixture.groups,
            &snow_shot::presentation::PinnedWindowGroupManager::showAllWindowsRequested, &pin,
            [&] { ++shows; });
        QObject::connect(
            &fixture.groups,
            &snow_shot::presentation::PinnedWindowGroupManager::hideOtherWindowsRequested, &pin,
            [&](const QString& id) { exceptId = id; });
        invoke(pin, commands[0]);
        invoke(pin, commands[1]);
        require(shows == 1 && exceptId == pin.persistenceId(),
                "show all and hide others reach the group manager with the invoking pin");
        if (!keyboard) {
            click(pin, Qt::ForwardButton);
            require(pin.persistenceSnapshot().lockedMode && !other.persistenceSnapshot().lockedMode,
                    "the lock gesture targets only its pin");
            doubleClick(pin, Qt::BackButton);
            auto* exit = Access::clickThroughExitButton(pin);
            require(Access::clickThroughActive(pin) && exit && exit->isVisible(),
                    "the click-through gesture exposes the exit button");
            click(*exit, Qt::LeftButton);
            click(pin, Qt::ForwardButton);
            require(!Access::clickThroughActive(pin) && !pin.persistenceSnapshot().lockedMode,
                    "the exit button restores pointer input for unlocking");
        }
        auto& peer = fixture.add({260, 240});
        fixture.selection.selectAll({&peer, &pin});
        pin.activateWindow();
        pin.setFocus();
        waitForUi(10);
        invoke(pin, commands[2]);
        require(pin.isVisible() && peer.isVisible() && !other.isVisible(),
                "Close Other Windows keeps both selected pins open");
        invoke(pin, commands[3]);
        require(!pin.isVisible() && !peer.isVisible() && parked.isVisible(),
                "close all includes the invoking pin and preserves other groups");
    }
    for (const auto& cmd : commands) {
        const auto& action = definition(cmd.action);
        require(shortcuts.setShortcuts(QString::fromLatin1(action.id), {}) &&
                    store.setValue(action.key(), QJsonObject{}),
                "clear management bindings");
    }
    require(store.setValues({{definition(Action::ClickThrough).key(), QJsonObject{}},
                             {definition(Action::Lock).key(), QJsonObject{}}}),
            "clear mode gestures");
}

void run() {
#ifdef Q_OS_WIN
    PhysicalDragFixture().queuedMoveBeforeRelease();
    penDragFollowsTabletPosition();
#endif
    defaultDoubleClickClosesPin();
    cropBindings();
    selectedLifecycleBindings();
    selectedLockBindings();
    windowManagementBindings();
    annotationOnFreshPin();
    wheelCancelsCropGestures();
    auto& config = snow_shot::storage::ApplicationStorage::instance().configuration();
    require(config.setValues(
                {{definition(Action::MultiSelect).key(), encode({Kind::Click, Qt::BackButton})},
                 {definition(Action::ResetZoom).key(), encode({Kind::Click, Qt::ForwardButton})},
                 {definition(Action::PanCrop).key(), encode({Kind::Drag, Qt::ForwardButton})},
                 {definition(Action::FineOpacity).key(),
                  encode({Kind::Wheel, Qt::NoButton, Qt::ShiftModifier})},
                 {definition(Action::CopyClose).key(), encode({Kind::Click, Qt::MiddleButton})}}),
            "install independent pin bindings");

    PinnedSelectionFixture fixture;
    ScreenshotPinnedWindow::Config sourceConfig;
    auto& first = fixture.add({40, 60}, {240, 180}, [&](auto& config) {
        auto source = config.imageSource.materializedImage;
        for (int y = 0; y < source.height(); ++y)
            for (int x = 0; x < source.width(); ++x)
                source.setPixelColor(x, y, QColor(x, y, 50));
        config.imageSource = ScreenshotImageSource::fromImage(source, config.canvasSourceRect);
        sourceConfig = config;
    });
    auto& second = fixture.add({390, 100}, {150, 100});
    auto* canvas = first.findChild<SnowCanvasWidget*>();
    require(canvas, "pin canvas exists");
    click(*canvas, Qt::BackButton, Qt::ControlModifier);
    require(!fixture.selection.isSelected(&first), "extra modifiers do not select a pin");
    click(*canvas, Qt::BackButton);
    click(second, Qt::BackButton);
    require(fixture.selection.selectedCount() == 2, "rebound side clicks toggle pins");
#ifdef Q_OS_WIN
    // Qt's Windows plugin puts Alt+vertical wheel notches on the X axis.
    const QPoint modifiedNotch(120, 0);
#else
    const QPoint modifiedNotch(0, 120);
#endif
    auto* peerCanvas = second.findChild<SnowCanvasWidget*>();
    require(peerCanvas, "the selected peer has a canvas");
    const auto firstZoom = canvas->canvasToViewTransform().m11();
    const auto secondZoom = peerCanvas->canvasToViewTransform().m11();
    wheel(*canvas, modifiedNotch, Qt::AltModifier);
    require(Access::scale(first) == 101 && Access::scale(second) == 101 &&
                canvas->canvasToViewTransform().m11() > firstZoom &&
                peerCanvas->canvasToViewTransform().m11() > secondZoom,
            "a fine wheel step commits both selected viewports before returning");
    Access::setGeneralOpacity(first, 85);
    wheel(*canvas, {0, -120}, Qt::ShiftModifier);
    require(Access::opacity(first) == 84 && Access::opacity(second) == 100,
            "fine opacity changes only the target");
    wheel(*canvas, {0, 120}, Qt::ControlModifier | Qt::ShiftModifier);
    require(Access::opacity(first) == 84 && Access::scale(first) == 101,
            "unassigned modifier combination is inert");
    fixture.selection.clearSelection();

    Access::scaleBorderFixture(first, 150);
    wheel(*canvas, modifiedNotch, Qt::AltModifier);
    require(Access::scale(first) == 151, "fine zoom advances one percentage point from 150");
    require(config.setValues(
                {{definition(Action::FineOpacity).key(),
                  encode({Kind::Wheel, Qt::NoButton, Qt::ControlModifier | Qt::AltModifier})},
                 {definition(Action::FineZoom).key(),
                  encode({Kind::Wheel, Qt::NoButton, Qt::ShiftModifier})}}),
            "rebind both fine wheel actions on a visible pin");
    wheel(*canvas, -modifiedNotch / 2, Qt::ControlModifier | Qt::AltModifier);
    require(Access::opacity(first) == 84, "fine opacity waits for a complete notch");
    wheel(*canvas, -modifiedNotch / 2, Qt::ControlModifier | Qt::AltModifier);
    require(Access::opacity(first) == 83 && Access::scale(first) == 151,
            "two half notches with Ctrl+Alt change only opacity by one point");
    wheel(*canvas, {0, -240}, Qt::ShiftModifier);
    require(Access::scale(first) == 149, "rebound fine zoom applies both downward notches");
    wheel(*canvas, modifiedNotch * 2, Qt::ShiftModifier);
    require(Access::scale(first) == 151, "modified scrolling restores both fine zoom steps");
    wheel(*canvas, {-120, 0}, Qt::NoModifier);
    require(Access::scale(first) == 151, "an ordinary horizontal scroll leaves zoom unchanged");
    const auto fullViewport = Access::visibleCrop(first);
    require(Access::crop(first, {55, 40, 110, 90}), "create an interior crop");
    Access::contextMenu(first);
    auto* cancelCrop = Access::cancelCropAction(first);
    require(cancelCrop && cancelCrop->isEnabled(), "Cancel crop is available before panning");
    const auto before = first.persistenceSnapshot();
    const auto originalPixels =
        pinned_crop_tests::exportImage(first, Access::viewportExport(first));
    const QRect frame = first.currentNativeGeometry();
    const QPointF origin = canvas->mapToGlobal(canvas->rect().center());
    const QPointF delta(24, 3);
    pointer(*canvas, QEvent::MouseButtonPress, origin, Qt::ForwardButton, Qt::ForwardButton, {});
    cancelCrop->trigger();
    require(first.persistenceSnapshot().cropRect == before.cropRect,
            "a pending pan keeps the crop when the menu action is triggered");
    pointer(*canvas, QEvent::MouseMove, origin + delta, Qt::NoButton, Qt::ForwardButton,
            Qt::AltModifier);
    pointer(*canvas, QEvent::MouseButtonRelease, origin + delta, Qt::ForwardButton, {},
            Qt::AltModifier);
    auto after = first.persistenceSnapshot();
    require(after.cropRect && before.cropRect && after.cropRect->x() < before.cropRect->x() &&
                after.cropRect->size() == before.cropRect->size() &&
                first.currentNativeGeometry() == frame && Access::scale(first) == 151,
            "panning changes persisted source coordinates and consumes the click");
    const auto pixels = pinned_crop_tests::exportImage(first, Access::viewportExport(first));
    require(pixels != originalPixels &&
                pixels == pinnedExportSnapshotPixels(Access::fileSave(first), first),
            "copy and save render the changed source pixels");
    Access::persistNow(first);
    require(fixture.repository.flush().success, "flush the finished pan to disk");
    const auto saved = fixture.repository.loadRecord(first.persistenceId());
    require(saved && saved->cropRect == after.cropRect, "persist the source region on release");
    sourceConfig.restorePersistentState = true;
    sourceConfig.persistedCropRect = saved->cropRect;
    sourceConfig.persistedOpacityPercent = saved->opacityPercent;
    sourceConfig.persistedExactInitialWindowSize = saved->exactInitialWindowSize;
    sourceConfig.initialWindowSize = saved->initialWindowSize;
    sourceConfig.imageSource =
        ScreenshotImageSource::fromImage(saved->image, saved->canvasSourceRect);
    sourceConfig.persistedScalePercent = saved->scalePercent;
    sourceConfig.nativeGeometry = saved->nativeGeometry;
    ScreenshotPinnedWindow reopened;
    reopened.setAttribute(Qt::WA_DeleteOnClose, false);
    require(reopened.present(sourceConfig), "reopen the panned viewport");
    translation_tests::waitUntil([&] { return Access::shakeContentReady(reopened); },
                                 "reopened crop ready");
    const auto reopenedPixels =
        pinned_crop_tests::exportImage(reopened, Access::viewportExport(reopened));
    require(pixels.size() == reopenedPixels.size() &&
                Access::visibleCrop(first) == Access::visibleCrop(reopened),
            "reopening preserves the extent and source coordinates of the pan");
    for (int y = 0; y < pixels.height(); ++y)
        for (int x = 0; x < pixels.width(); ++x)
            require(pixels.pixel(x, y) == reopenedPixels.pixel(x, y),
                    "reopened crop pixels match the copied viewport");
    reopened.close();
    pointer(*canvas, QEvent::MouseButtonPress, origin, Qt::ForwardButton, Qt::ForwardButton, {});
    pointer(*canvas, QEvent::MouseButtonRelease, origin + QPointF(900, 900), Qt::ForwardButton, {},
            {});
    const auto edge = first.persistenceSnapshot().cropRect;
    require(edge && edge->topLeft() == QPointF() && edge->size() == before.cropRect->size() &&
                first.currentNativeGeometry() == frame,
            "crop panning clamps both axes without moving the frame");
    click(*canvas, Qt::ForwardButton);
    require(Access::scale(first) == 100, "release below threshold executes only reset zoom");
    pinned_crop_tests::cancelThroughMenu(first);
    require(!first.persistenceSnapshot().cropRect && Access::visibleCrop(first) == fullViewport &&
                Access::scale(first) == 100,
            "canceling a panned crop restores the full viewport at the current zoom");

    const snow_shot::storage::PinToScreenSettings settings;
    require(settings.setExitAnnotationModeBeforeClosing(true) &&
                settings.setConfirmBeforeClosingWindow(false),
            "enable normal annotation close behavior");
    Access::editSelectionOffscreen(second, true);
    auto* edit = second.findChild<ScreenshotPinnedEditController*>();
    require(edit && edit->editMode(), "enter annotation mode");
    auto* secondCanvas = second.findChild<SnowCanvasWidget*>();
    fixture.selection.selectAll({&first, &second});
    click(*secondCanvas, Qt::MiddleButton);
    translation_tests::waitUntil([&] { return !edit->editMode(); },
                                 "successful copy exits annotation mode");
    require(first.isVisible() && second.isVisible() && !exportedClipboardImage().isNull(),
            "copy-and-close exits annotation on its source and leaves the selected peer open");
    click(first, Qt::MiddleButton);
    Access::copyCurrentViewport(second);
    translation_tests::waitUntil(
        [&] { return !Access::exportArtifact(first) && !Access::exportArtifact(second); },
        "superseded copy settles");
    require(first.isVisible(), "a superseded copy does not close the source");
    nativeMoveKeepsPressAnchor();
    copyTextShortcutAvailability();
    copyAndCloseShortcut();
    failedCopyKeepsSource();
    textAndHandleBindings();
    doubleClickModifiers();
    require(config.setValues({{definition(Action::MultiSelect).key(),
                               encode(definition(Action::MultiSelect).factory)}}),
            "restore the default Multi-select binding before testing OCR input");
    recognitionBindings();
}
} // namespace pinned_mouse_operation_tests
