#include "canvas_automatic_selection_test_support.h"
#include "angle_wheel_host_test_support.h"
#include "canvas_preferences_test_support.h"
#include "../../test-support/canvas_quick_selection_test_support.h"
#include "snow_shot/presentation/globalcanvascontroller.h"
#include "snow_shot/presentation/crosshaircursor.h"
#include "snow_shot/presentation/screenshotcanvastoolstyles.h"
#include "eraser_toolbar_test_support.h"
#include "../src/presentation/globalcanvas/globalcanvasplatform.h"
#include "snow_shot/presentation/screenshotfloatingtoolpalettewindow.h"
#include "snow_shot/presentation/shortcutdisplaytext.h"
#include "snow_shot/presentation/styles/thememanager.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/settingsadapters.h"
#include "snow_shot/shortcuts/globalactioncatalog.h"
#include "snow_draw_qt/snow_canvas_widget.h"
#include "snow_draw_qt/snow_canvas_runtime.h"
#include "widgets/button.h"
#include "widgets/color_picker.h"
#include "widgets/popover.h"
#include "widgets/select.h"
#include "widgets/slider.h"
#include "theme/theme_manager.h"
#include <QApplication>
#include <QCursor>
#include <QDir>
#include <QLineEdit>
#include <QFontDatabase>
#include "physical_key_test_support.h"
#include <QMouseEvent>
#include <QTabletEvent>
#include <QPainter>
#include <QScreen>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTimer>
#include <QTranslator>
#include <qpa/qplatformscreen.h>
#include <qpa/qwindowsysteminterface.h>
#include <cstdlib>
#include <iostream>
#include <QElapsedTimer>
#include <QThread>
#include <QWindow>
#include <QWheelEvent>
#ifdef Q_OS_MACOS
#include "../src/platform/macos/capturewindowlayers_p.h"
#include "safe_area_test_support.h"
#endif
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

#ifdef Q_OS_MACOS
namespace platform = snow_shot::platform;
#endif
namespace presentation = snow_shot::presentation;
namespace storage = snow_shot::storage;
void canvasLaserPointer(QApplication& app);
#ifdef Q_OS_WIN
bool nativeCanvasLaserPointer(QApplication& app);
#endif
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}
void mouse(QWidget* widget, QEvent::Type type, QPointF point, Qt::MouseButton button,
           Qt::MouseButtons buttons) {
    QMouseEvent event(type, point, widget->mapToGlobal(point), button, buttons, Qt::NoModifier);
    QApplication::sendEvent(widget, &event);
}
class SignalConnectionProbe : public QObject {
  public:
    static int count(const QObject& object, const char* signal) {
        const auto receivers = &SignalConnectionProbe::receivers;
        return (object.*receivers)(signal);
    }
};

void canvasColorSamplingLifecycle(QApplication& app) {
    presentation::GlobalCanvasController controller(
        nullptr, {[&]() { return app.primaryScreen(); }, [](QWidget*, bool) { return true; }});
    controller.activate();
    app.processEvents();
    auto* canvas = controller.canvas();
    auto* palette = controller.toolbar()->palette();
    const Qt::CursorShape idleCursor = canvas->cursor().shape();
    adqt::widgets::AdColorPicker picker;
    adqt::widgets::AdColorPicker replacement;
    int observerCalls = 0;
    const auto observer =
        QObject::connect(&picker, &QObject::destroyed, &app, [&]() { ++observerCalls; });
    const char* signal = SIGNAL(destroyed(QObject*));
    const int baseline = SignalConnectionProbe::count(picker, signal);
    const int replacementBaseline = SignalConnectionProbe::count(replacement, signal);
    const auto requireReleased = [&]() {
        require(controller.active(), "ending sampling retains the canvas session");
        require(SignalConnectionProbe::count(picker, signal) == baseline &&
                    SignalConnectionProbe::count(replacement, signal) == replacementBaseline,
                "completed sampling releases only its picker destruction observer");
        require(canvas->cursor().shape() == idleCursor, "ending sampling releases the host cursor");
    };
    const auto begin = [&](adqt::widgets::AdColorPicker& target) {
        palette->canvasColorSamplingRequested(&target);
        require(canvas->cursor().shape() == Qt::BitmapCursor ||
                    canvas->cursor().shape() == Qt::CrossCursor,
                "sampling owns the host cursor while pending");
    };
    for (int iteration = 0; iteration < 32; ++iteration) {
        begin(picker);
        require(SignalConnectionProbe::count(picker, signal) == baseline + 1,
                "sampling owns exactly one picker destruction observer");
        begin(picker);
        require(SignalConnectionProbe::count(picker, signal) == baseline + 1,
                "restarting on the same picker replaces the pending observer");
        begin(replacement);
        require(SignalConnectionProbe::count(picker, signal) == baseline &&
                    SignalConnectionProbe::count(replacement, signal) == replacementBaseline + 1,
                "replacing the target releases the previous observer");
        QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QApplication::sendEvent(canvas, &escape);
        requireReleased();

        begin(picker);
        mouse(canvas, QEvent::MouseButtonPress, {100, 100}, Qt::LeftButton, Qt::LeftButton);
        require(picker.value().isSolid() && picker.value().solidColor.alpha() == 0,
                "successful sampling commits the transparent canvas color");
        requireReleased();

        begin(picker);
        mouse(canvas, QEvent::MouseButtonPress, {100, 100}, Qt::RightButton, Qt::RightButton);
        requireReleased();

        begin(picker);
        controller.activate();
        require(controller.clickThrough(), "click-through begins after sampling cancellation");
        requireReleased();
        palette->canvasColorSamplingRequested(&picker);
        requireReleased();
        controller.activate();
    }
    auto* transient = new adqt::widgets::AdColorPicker;
    begin(*transient);
    delete transient;
    requireReleased();
    begin(picker);
    controller.window()->close();
    require(SignalConnectionProbe::count(picker, signal) == baseline,
            "closing the canvas immediately ends pending sampling");
    app.processEvents();
    require(!controller.active(), "close destroys the sampling session");

    controller.activate();
    controller.toolbar()->palette()->canvasColorSamplingRequested(&picker);
    controller.shutdown();
    require(SignalConnectionProbe::count(picker, signal) == baseline,
            "shutdown releases an observer on a picker that outlives the session");
    {
        presentation::GlobalCanvasController temporary(
            nullptr, {[&]() { return app.primaryScreen(); }, [](QWidget*, bool) { return true; }});
        temporary.activate();
        temporary.toolbar()->palette()->canvasColorSamplingRequested(&picker);
    }
    require(SignalConnectionProbe::count(picker, signal) == baseline && observerCalls == 0,
            "controller destruction releases only its pending observer");
    QObject::disconnect(observer);
}
class CanvasTestScreen final : public QPlatformScreen {
  public:
    QRect bounds{-1600, -100, 1600, 1000};
    QRect geometry() const override {
        return bounds;
    }
    QRect availableGeometry() const override {
        return bounds.adjusted(0, 0, 0, -40);
    }
    int depth() const override {
        return 32;
    }
    QImage::Format format() const override {
        return QImage::Format_ARGB32_Premultiplied;
    }
    qreal devicePixelRatio() const override {
        return 1.5;
    }
    QString name() const override {
        return QStringLiteral("GlobalCanvasTestDisplay");
    }
};
void displayLifecycle() {
    auto* native = new CanvasTestScreen;
    QWindowSystemInterface::handleScreenAdded(native);
    QScreen* selected = native->screen();
    presentation::GlobalCanvasController controller(
        nullptr, {[&]() { return selected; }, [](QWidget*, bool) { return true; }});
    controller.activate();
    QApplication::processEvents();
    require(controller.window()->geometry() == selected->geometry(),
            "create on injected pointer display at negative coordinates");
    auto* window = controller.window();
    auto* canvas = controller.canvas();
    const QRectF annotation(60, 80, 30, 20);
    const QRect originalMapping = canvas->viewRectForCanvasRect(annotation);
    native->bounds = QRect(-1900, -200, 1900, 1200);
    QWindowSystemInterface::handleScreenGeometryChange(selected, native->geometry(),
                                                       native->availableGeometry());
    QApplication::processEvents();
    require(window->geometry() == selected->geometry() &&
                canvas->viewRectForCanvasRect(annotation) == originalMapping,
            "display resize preserves document coordinates");
    selected = QGuiApplication::primaryScreen();
    controller.activate();
    require(controller.window() == window && window->geometry() == native->screen()->geometry(),
            "moving pointer to another display toggles the original singleton");
    QWindowSystemInterface::handleScreenRemoved(native);
    QApplication::processEvents();
    require(controller.active() && controller.clickThrough() && controller.window() == window &&
                window->isVisible() && controller.toolbar()->isVisible() &&
                window->geometry() == selected->geometry(),
            "removed display migrates the session to primary");
    controller.shutdown();
}

class CanvasTranslator final : public QTranslator {
  public:
    bool isEmpty() const override {
        return false;
    }
    QString translate(const char* context, const char* source, const char*, int) const override {
        if (QString::fromLatin1(context) == QStringLiteral("ScreenshotToolPalette") &&
            (QString::fromLatin1(source) == QStringLiteral("Click-through") ||
             QString::fromLatin1(source) == QStringLiteral("Exit")))
            return QStringLiteral("Translated ") + QString::fromLatin1(source);
        return {};
    }
};
#ifdef Q_OS_WIN
void settle() {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 150) {
        QApplication::processEvents();
        QThread::msleep(5);
    }
}
class InputProbe final : public QWidget {
  public:
    InputProbe() : QWidget(nullptr, Qt::Tool | Qt::FramelessWindowHint) {}
    int presses = 0;
    void mousePressEvent(QMouseEvent*) override {
        ++presses;
    }
};
void nativeInput() {
    POINT oldCursor{};
    GetCursorPos(&oldCursor);
    const HWND foreground = GetForegroundWindow();
    for (QScreen* screen : QGuiApplication::screens()) {
        InputProbe underlay;
        underlay.setGeometry(QRect(screen->geometry().topLeft() + QPoint(40, 40), QSize(260, 220)));
        underlay.show();
        underlay.raise();
        settle();
        presentation::GlobalCanvasController controller(nullptr,
                                                        {[screen]() { return screen; }, {}});
        controller.activate();
        settle();
        const HWND canvasHandle = reinterpret_cast<HWND>(controller.window()->winId());
        const HWND toolbarHandle = reinterpret_cast<HWND>(controller.toolbar()->winId());
        const HWND probeHandle = reinterpret_cast<HWND>(underlay.winId());
        RECT bounds{};
        GetWindowRect(canvasHandle, &bounds);
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        GetMonitorInfoW(MonitorFromWindow(canvasHandle, MONITOR_DEFAULTTONULL), &info);
        require(EqualRect(&bounds, &info.rcMonitor), "native canvas covers exact monitor pixels");
        POINT point{80, 80};
        ClientToScreen(probeHandle, &point);
        require(WindowFromPoint(point) == canvasHandle,
                "blank editing pixels intercept native input");
        require(SetCursorPos(point.x, point.y) != FALSE, "position pointer over input probe");
        INPUT click[2]{};
        click[0].type = INPUT_MOUSE;
        click[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
        click[1].type = INPUT_MOUSE;
        click[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
        require(SendInput(2, click, sizeof(INPUT)) == 2, "send canvas click");
        settle();
        require(underlay.presses == 0, "editing canvas blocks underlying input");
        controller.activate();
        settle();
        require((GetWindowLongPtr(canvasHandle, GWL_EXSTYLE) & WS_EX_TRANSPARENT) != 0,
                "native click-through flag enabled");
        require(WindowFromPoint(point) == probeHandle,
                "click-through reaches only the test underlay");
        require(SendInput(2, click, sizeof(INPUT)) == 2, "send click-through click");
        settle();
        require(underlay.presses == 1, "underlying window receives native click");
        auto* dragHandle = controller.toolbar()->palette()->dragHandle();
        const QPoint gripLocal =
            dragHandle->mapTo(controller.toolbar(), dragHandle->rect().center());
        const qreal dragScale = controller.toolbar()->devicePixelRatioF();
        POINT gripPoint{qRound(gripLocal.x() * dragScale), qRound(gripLocal.y() * dragScale)};
        ClientToScreen(toolbarHandle, &gripPoint);
        require(GetAncestor(WindowFromPoint(gripPoint), GA_ROOT) == toolbarHandle,
                "drag handle is an interactive native target");
        const QPoint beforeDrag = controller.toolbar()->contentPosition();
        require(SetCursorPos(gripPoint.x, gripPoint.y) != FALSE,
                "position pointer over drag handle");
        require(SendInput(1, &click[0], sizeof(INPUT)) == 1, "press drag handle");
        settle();
        require(SetCursorPos(gripPoint.x - 40, gripPoint.y - 25) != FALSE, "move toolbar pointer");
        settle();
        require(SendInput(1, &click[1], sizeof(INPUT)) == 1, "release drag handle");
        settle();
        require(controller.toolbar()->contentPosition() != beforeDrag,
                "native toolbar drag changes placement during click-through");
        auto* toggle = controller.toolbar()->palette()->findChild<adqt::widgets::AdButton*>(
            QStringLiteral("globalCanvasClickThroughButton"));
        RECT toolbarBounds{};
        GetClientRect(toolbarHandle, &toolbarBounds);
        const QPoint toggleLocal = toggle->mapTo(controller.toolbar(), toggle->rect().center());
        const qreal scale = controller.toolbar()->devicePixelRatioF();
        POINT togglePoint{qRound(toggleLocal.x() * scale), qRound(toggleLocal.y() * scale)};
        ClientToScreen(toolbarHandle, &togglePoint);
        require(GetAncestor(WindowFromPoint(togglePoint), GA_ROOT) == toolbarHandle,
                "toolbar remains a native input target during click-through");
        require(SetCursorPos(togglePoint.x, togglePoint.y) != FALSE,
                "position pointer over toolbar");
        require(SendInput(2, click, sizeof(INPUT)) == 2, "click toolbar toggle");
        settle();
        require(!controller.clickThrough() && GetForegroundWindow() == canvasHandle,
                "toolbar restores native canvas focus");
        require(WindowFromPoint(point) == canvasHandle, "restored editing intercepts blank pixels");
        controller.shutdown();
    }
    SetCursorPos(oldCursor.x, oldCursor.y);
    if (IsWindow(foreground))
        SetForegroundWindow(foreground);
}
#endif

#ifdef Q_OS_MACOS
void canvasCollectionBehavior() {
    using namespace platform::detail;
    const auto canvasLevel = captureWindowLevel({CaptureFamily::GlobalCanvas, kOverlayLayer});
    require(canvasLevel > CGWindowLevelForKey(kCGMainMenuWindowLevelKey) &&
                canvasLevel > CGWindowLevelForKey(kCGDockWindowLevelKey),
            "canvas covers system chrome");
    require(canvasLevel < captureWindowLevel({CaptureFamily::GlobalCanvas, kToolbarLayer}) &&
                captureWindowLevel({CaptureFamily::GlobalCanvas, 1000}) <
                    captureWindowLevel({CaptureFamily::Screenshot, 0}) &&
                pinnedWindowLevel() < captureWindowLevel({CaptureFamily::Recording, 0}) &&
                captureWindowLevel({CaptureFamily::Recording, 1000}) <
                    captureWindowLevel({CaptureFamily::Screenshot, 0}),
            "canvas tools remain above the canvas and below screenshot windows");
    for (int layer : {kOverlayLayer, kToolbarLayer, kPopupLayer, 1000})
        require(captureWindowLevel({CaptureFamily::GlobalCanvas, layer}) ==
                    captureWindowLevel({CaptureFamily::Recording, layer}),
                "canvas and recording share native levels including nested tools");
    const auto screenshotLevel = CGWindowLevelForKey(kCGScreenSaverWindowLevelKey);
    require(captureWindowLevel({CaptureFamily::Screenshot, 0}) == screenshotLevel &&
                captureWindowLevel({CaptureFamily::Recording, 0}) ==
                    screenshotLevel - kCaptureBandSize &&
                pinnedWindowLevel() > captureWindowLevel({CaptureFamily::DesktopToolbar, 1000}) &&
                captureWindowLevel({CaptureFamily::Pinned, 1000}) <
                    CGWindowLevelForKey(kCGDraggingWindowLevelKey),
            "screenshot, recording, and pin windows use separate native level bands");
    QWindow canvas;
    canvas.setProperty(kScreenshotLayer, kOverlayLayer);
    canvas.setProperty(kCaptureFamily, static_cast<int>(CaptureFamily::GlobalCanvas));
    QWindow toolbar;
    toolbar.setTransientParent(&canvas);
    QWindow popup;
    popup.setTransientParent(&toolbar);
    require(captureLayer(&toolbar).family == CaptureFamily::GlobalCanvas &&
                captureWindowLevel(captureLayer(&toolbar)) > canvasLevel &&
                captureWindowLevel(captureLayer(&popup)) >
                    captureWindowLevel(captureLayer(&toolbar)),
            "transient canvas tools and popups inherit the canvas band");
    constexpr NSWindowCollectionBehavior unrelated =
        NSWindowCollectionBehaviorTransient | NSWindowCollectionBehaviorIgnoresCycle |
        NSWindowCollectionBehaviorFullScreenDisallowsTiling;
    for (const auto space :
         {NSWindowCollectionBehaviorDefault, NSWindowCollectionBehaviorMoveToActiveSpace,
          NSWindowCollectionBehaviorCanJoinAllSpaces}) {
        for (const auto role :
             {NSWindowCollectionBehaviorDefault, NSWindowCollectionBehaviorFullScreenPrimary,
              NSWindowCollectionBehaviorFullScreenAuxiliary,
              NSWindowCollectionBehaviorFullScreenNone}) {
            const auto result =
                presentation::globalCanvasCollectionBehavior(unrelated | space | role);
            require(result == (unrelated | NSWindowCollectionBehaviorCanJoinAllSpaces |
                               NSWindowCollectionBehaviorFullScreenAuxiliary),
                    "canvas replaces conflicting policies and preserves unrelated window behavior");
            require(presentation::globalCanvasCollectionBehavior(result) == result,
                    "reapplying canvas policy is idempotent");
        }
    }
}

void nativeCanvasLifecycle() {
    for (int session = 0; session < 2; ++session) {
        presentation::GlobalCanvasController controller;
        controller.activate();
        QApplication::processEvents();
        require(controller.active(), "native canvas opens");
        NSWindow* native = reinterpret_cast<NSView*>(controller.window()->winId()).window;
        require(native != nil, "canvas has a native window");
        const auto verify = [&](bool transparent) {
            using namespace platform::detail;
            NSWindow* toolbar = reinterpret_cast<NSView*>(controller.toolbar()->winId()).window;
            require(native.level == captureWindowLevel({CaptureFamily::Recording, 0}) &&
                        toolbar.level > native.level &&
                        toolbar.level < captureWindowLevel({CaptureFamily::Screenshot, 0}),
                    "canvas uses the recording level with its toolbar above it");
            require(NSEqualRects(native.frame, native.screen.frame),
                    "canvas covers the display including the menu bar and notch area");
            const NSRect notchFrame = NSMakeRect(-1920, -80, 1920, 1200);
            require(NSEqualRects([native constrainFrameRect:notchFrame toScreen:native.screen],
                                 notchFrame),
                    "canvas frame bypasses AppKit visible-frame constraints");
            const auto behavior = native.collectionBehavior;
            require((behavior & NSWindowCollectionBehaviorCanJoinAllSpaces) != 0 &&
                        (behavior & NSWindowCollectionBehaviorFullScreenAuxiliary) != 0 &&
                        (behavior & NSWindowCollectionBehaviorMoveToActiveSpace) == 0 &&
                        (behavior & NSWindowCollectionBehaviorFullScreenPrimary) == 0 &&
                        (behavior & NSWindowCollectionBehaviorFullScreenNone) == 0,
                    "native canvas has compatible Space and fullscreen policies");
            require(native.ignoresMouseEvents == transparent && !native.hidesOnDeactivate,
                    "native canvas input mode matches the controller");
        };
        verify(false);
        controller.activate();
        QApplication::processEvents();
        verify(true);
        require(controller.clickThrough() && controller.toolbar()->isVisible(),
                "click-through retains the toolbar");
        controller.activate();
        QApplication::processEvents();
        verify(false);
        native.level = NSFloatingWindowLevel;
        controller.toolbar()->raise();
        QApplication::processEvents();
        verify(false);
        native.collectionBehavior =
            NSWindowCollectionBehaviorMoveToActiveSpace | NSWindowCollectionBehaviorFullScreenNone;
        QEvent surfaceChanged(QEvent::WinIdChange);
        QApplication::sendEvent(controller.window(), &surfaceChanged);
        QApplication::processEvents();
        verify(false);
        controller.window()->close();
        QApplication::processEvents();
        require(!controller.active(), "native canvas closes");
    }
}
#endif

void canvasWindowHasNoNativeShadow() {
    for (int session = 0; session < 2; ++session) {
        presentation::GlobalCanvasController controller;
        controller.activate();
        QApplication::processEvents();
        QWidget* window = controller.window();
        const auto verify = [&]() {
            require(window != nullptr && window->isVisible(), "canvas window is visible");
#ifdef Q_OS_MACOS
            require(window->windowFlags().testFlag(Qt::NoDropShadowWindowHint),
                    "canvas must disable native shadows at opaque/transparent boundaries");
            if (QGuiApplication::platformName() == QStringLiteral("cocoa")) {
                NSWindow* native = reinterpret_cast<NSView*>(window->winId()).window;
                require(native != nil && !native.hasShadow,
                        "canvas native surface must not cast a shadow");
            }
#endif
        };
        verify();
        controller.activate();
        QApplication::processEvents();
        require(controller.clickThrough(), "canvas enters click-through mode");
        verify();
        controller.activate();
        QApplication::processEvents();
        require(!controller.clickThrough(), "canvas returns to editing mode");
        verify();
        window->hide();
        window->show();
        QApplication::processEvents();
        verify();
        controller.shutdown();
    }
}

void toolbarPlacement(QApplication& app) {
    presentation::GlobalCanvasController controller(
        nullptr, {[&]() { return app.primaryScreen(); }, [](QWidget*, bool) { return true; }});
    controller.activate();
    auto* palette = controller.toolbar()->palette();
    palette->brushRequested();
    const auto requireStyleBelowMain = [&]() {
        app.processEvents();
        QWidget* main = palette->mainPanel();
        QWidget* style = palette->stylePanel();
        require(style != nullptr && style->isVisible(), "canvas style toolbar is visible");
        require(style->mapToGlobal(QPoint()).y() >
                    main->mapToGlobal(QPoint(0, main->height() - 1)).y(),
                "canvas style toolbar stays below the main toolbar");
    };
    requireStyleBelowMain();
    controller.activate();
    controller.activate();
    requireStyleBelowMain();
    palette->rectangleFilterRequested();
    requireStyleBelowMain();
    controller.window()->close();
    app.processEvents();
}

void canvasColorSampling(QApplication& app, QScreen* screen) {
    presentation::GlobalCanvasController controller(
        nullptr, {[screen]() { return screen; }, [](QWidget*, bool) { return true; }});
    controller.activate();
    auto* canvas = controller.canvas();
    auto* palette = controller.toolbar()->palette();
    palette->shapeRequested();
    require(canvas->setViewportCamera(5000, -3000, 2.0), "pan and zoom the sampling fixture");
    SnowCanvasShapeStyle style = canvas->canvasStyleToolbarState().shapeStyle;
    const QColor color(32, 96, 192);
    style.fill = color;
    style.fillStyle = SnowCanvasFillStyle::Solid;
    style.stroke = Qt::transparent;
    require(canvas->setCanvasShapeStylePatch(style,
                                             SnowCanvasShapeStylePropertyFillColor |
                                                 SnowCanvasShapeStylePropertyFillStyle |
                                                 SnowCanvasShapeStylePropertyStrokeColor,
                                             SnowCanvasShapeKind::Rectangle),
            "set sampling fixture color");
    mouse(canvas, QEvent::MouseButtonPress, {140, 140}, Qt::LeftButton, Qt::LeftButton);
    mouse(canvas, QEvent::MouseMove, {240, 240}, Qt::NoButton, Qt::LeftButton);
    mouse(canvas, QEvent::MouseButtonRelease, {240, 240}, Qt::LeftButton, Qt::NoButton);
    app.processEvents();
    adqt::widgets::AdColorPicker* picker = nullptr;
    for (auto* candidate : palette->findChildren<adqt::widgets::AdColorPicker*>()) {
        if (candidate->isVisible()) {
            picker = candidate;
            break;
        }
    }
    require(picker != nullptr, "canvas exposes its style color picker");
    picker->setPopupVisible(true);
    auto* samplerButton = qobject_cast<QAbstractButton*>(picker->previewContent());
    require(samplerButton != nullptr, "color picker exposes the canvas eyedropper");
    samplerButton->click();
    mouse(canvas, QEvent::MouseMove, {190, 190}, Qt::NoButton, Qt::NoButton);
    QWidget* preview = nullptr;
    for (QWidget* widget : app.topLevelWidgets()) {
        if (widget->objectName() == QStringLiteral("screenshotCanvasColorSamplerWindow"))
            preview = widget;
    }
    require(preview && preview->isVisible(),
            "canvas eyedropper shows the magnified sampling window");
    require(preview->windowHandle()->transientParent() == controller.toolbar()->windowHandle(),
            "sampling window belongs to the canvas toolbar");
#ifdef Q_OS_WIN
    if (QGuiApplication::platformName() == QStringLiteral("windows")) {
        const HWND handle = reinterpret_cast<HWND>(preview->winId());
        require(GetWindow(handle, GW_OWNER) ==
                        reinterpret_cast<HWND>(controller.toolbar()->winId()) &&
                    (GetWindowLongPtr(handle, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0,
                "sampling window joins the full-screen canvas native hierarchy");
    }
#endif
    const QImage paintedPreview = preview->grab().toImage();
    mouse(canvas, QEvent::MouseMove, {80, 80}, Qt::NoButton, Qt::NoButton);
    require(preview->isVisible() && preview->grab().toImage() != paintedPreview,
            "sampling window updates as the pointer crosses canvas colors");
    mouse(canvas, QEvent::MouseButtonPress, {190, 190}, Qt::LeftButton, Qt::LeftButton);
    mouse(canvas, QEvent::MouseButtonRelease, {190, 190}, Qt::LeftButton, Qt::NoButton);
    require(picker->value().solidColor == color && !preview->isVisible(),
            "eyedropper commits the canvas color and hides its preview");
    adqt::widgets::AdColorPicker tabletPicker;
    tabletPicker.setValue(adqt::widgets::AdColorValue::solid(Qt::red));
    palette->canvasColorSamplingRequested(&tabletPicker);
    QPointingDevice pen(QStringLiteral("global canvas tablet"), 93,
                        QInputDevice::DeviceType::Stylus, QPointingDevice::PointerType::Pen,
                        QInputDevice::Capability::Position | QInputDevice::Capability::Pressure, 1,
                        3);
    for (const auto type : {QEvent::TabletMove, QEvent::TabletPress, QEvent::TabletRelease}) {
        const auto button = type == QEvent::TabletMove ? Qt::NoButton : Qt::LeftButton;
        const auto buttons = type == QEvent::TabletPress ? Qt::LeftButton : Qt::NoButton;
        QTabletEvent event(type, &pen, {190, 190}, canvas->mapToGlobal(QPoint(190, 190)), 0.5, 0, 0,
                           0, 0, 0, Qt::NoModifier, button, buttons);
        event.setAccepted(false);
        QApplication::sendEvent(canvas, &event);
        require(event.isAccepted(), "canvas color sampling consumes native tablet input");
    }
    require(tabletPicker.value().solidColor == color && !preview->isVisible(),
            "native tablet color sampling commits and consumes its release without drawing");
    const QColor committed = picker->value().solidColor;
    palette->canvasColorSamplingRequested(picker);
    mouse(canvas, QEvent::MouseMove, {80, 80}, Qt::NoButton, Qt::NoButton);
    mouse(canvas, QEvent::MouseButtonPress, {80, 80}, Qt::RightButton, Qt::RightButton);
    mouse(canvas, QEvent::MouseButtonRelease, {80, 80}, Qt::RightButton, Qt::NoButton);
    require(!preview->isVisible() && picker->value().solidColor == committed,
            "right-click cancels sampling without changing the color");
    palette->canvasColorSamplingRequested(picker);
    mouse(canvas, QEvent::MouseMove, {190, 190}, Qt::NoButton, Qt::NoButton);
    require(preview->isVisible(), "canvas sampling preview can reopen");
    PhysicalKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(canvas, &escape);
    app.processEvents();
    require(controller.active() && !preview->isVisible(),
            "Escape cancels color sampling without closing the canvas");
    PhysicalKeyEvent release(QEvent::KeyRelease, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(canvas, &release);
    palette->canvasColorSamplingRequested(picker);
    mouse(canvas, QEvent::MouseMove, {190, 190}, Qt::NoButton, Qt::NoButton);
    controller.activate();
    require(!preview->isVisible(), "click-through cancels the sampling preview");
    palette->canvasColorSamplingRequested(picker);
    mouse(canvas, QEvent::MouseMove, {190, 190}, Qt::NoButton, Qt::NoButton);
    require(!preview->isVisible(), "click-through does not start canvas sampling");
    controller.activate();
    auto* temporaryPicker = new adqt::widgets::AdColorPicker(controller.toolbar());
    palette->canvasColorSamplingRequested(temporaryPicker);
    mouse(canvas, QEvent::MouseMove, {190, 190}, Qt::NoButton, Qt::NoButton);
    require(preview->isVisible(), "temporary picker starts sampling");
    delete temporaryPicker;
    require(!preview->isVisible(), "destroying the target cancels the sampling preview");
    palette->canvasColorSamplingRequested(picker);
    mouse(canvas, QEvent::MouseMove, {190, 190}, Qt::NoButton, Qt::NoButton);
    controller.shutdown();
    for (QWidget* widget : app.topLevelWidgets())
        require(widget->objectName() != QStringLiteral("screenshotCanvasColorSamplerWindow"),
                "closing the canvas destroys its sampling window");
}

void canvasNavigation(QApplication& app) {
    presentation::GlobalCanvasController controller(
        nullptr, {[&]() { return app.primaryScreen(); }, [](QWidget*, bool) { return true; }});
    controller.activate();
    app.processEvents();
    auto* canvas = controller.canvas();
    const QPointF pointer(170, 130);
    const auto wheel = [&](Qt::KeyboardModifiers modifiers, QPoint angle, QPoint pixel = {}) {
        QWheelEvent event(pointer, canvas->mapToGlobal(pointer), pixel, angle, Qt::NoButton,
                          modifiers, Qt::NoScrollPhase, false);
        QApplication::sendEvent(canvas, &event);
    };
    const auto closePoint = [](QPointF a, QPointF b) { return QLineF(a, b).length() < 0.001; };
    const QTransform initial = canvas->canvasToViewTransform();
    wheel(Qt::NoModifier, QPoint(0, 120));
    require(canvas->canvasToViewTransform() == initial, "plain wheel does not navigate");
    const QPointF anchor = initial.inverted().map(pointer);
    wheel(Qt::ControlModifier, QPoint(0, 120));
    QTransform zoomed = canvas->canvasToViewTransform();
    require(zoomed.m11() > initial.m11() && closePoint(zoomed.map(anchor), pointer),
            "Ctrl wheel zooms around the pointer");
    wheel(Qt::ControlModifier, QPoint(0, -120));
    require(closePoint(canvas->canvasToViewTransform().map(anchor), initial.map(anchor)) &&
                qAbs(canvas->canvasToViewTransform().m11() - initial.m11()) < 0.001,
            "reverse Ctrl wheel restores zoom");
    canvas->setCanvasTool(SnowCanvasTool::Text);
    const double fontSize = canvas->canvasStyleToolbarState().textStyle.fontSize;
    wheel(Qt::ControlModifier, QPoint(0, 120));
    require(canvas->canvasStyleToolbarState().textStyle.fontSize == fontSize &&
                canvas->canvasToViewTransform().m11() > initial.m11(),
            "fullscreen navigation takes precedence over text font wheel shortcuts");
    zoomed = canvas->canvasToViewTransform();
    wheel(Qt::ShiftModifier, QPoint(0, 120));
    require(closePoint(canvas->canvasToViewTransform().map(anchor),
                       zoomed.map(anchor) + QPointF(40, 0)),
            "Shift wheel pans horizontally in view pixels at any zoom");
    zoomed = canvas->canvasToViewTransform();
    wheel(Qt::ControlModifier | Qt::ShiftModifier, QPoint(), QPoint(0, -17));
    require(closePoint(canvas->canvasToViewTransform().map(anchor),
                       zoomed.map(anchor) + QPointF(0, -17)),
            "Ctrl Shift precise wheel pans vertically without changing zoom");
    zoomed = canvas->canvasToViewTransform();
    mouse(canvas, QEvent::MouseButtonPress, pointer, Qt::MiddleButton, Qt::MiddleButton);
    mouse(canvas, QEvent::MouseMove, pointer + QPointF(23, 31), Qt::NoButton, Qt::MiddleButton);
    mouse(canvas, QEvent::MouseButtonRelease, pointer + QPointF(29, 37), Qt::MiddleButton,
          Qt::NoButton);
    require(closePoint(canvas->canvasToViewTransform().map(anchor),
                       zoomed.map(anchor) + QPointF(29, 37)) &&
                !canvas->canvasHistoryState().canUndo &&
                canvas->canvasTool() == SnowCanvasTool::Text,
            "middle drag pans without drawing or changing the tool");
    zoomed = canvas->canvasToViewTransform();
    controller.window()->resize(controller.window()->size() + QSize(20, 30));
    app.processEvents();
    require(closePoint(canvas->canvasToViewTransform().map(anchor), zoomed.map(anchor)) &&
                qAbs(canvas->canvasToViewTransform().m11() - zoomed.m11()) < 0.001,
            "resize preserves pan and zoom");
    mouse(canvas, QEvent::MouseButtonPress, pointer, Qt::MiddleButton, Qt::MiddleButton);
    controller.activate();
    zoomed = canvas->canvasToViewTransform();
    wheel(Qt::ControlModifier, QPoint(0, 120));
    mouse(canvas, QEvent::MouseMove, pointer + QPointF(50, 50), Qt::NoButton, Qt::MiddleButton);
    require(canvas->canvasToViewTransform() == zoomed,
            "click-through disables navigation and cancels dragging");
    controller.activate();
    mouse(canvas, QEvent::MouseMove, pointer + QPointF(60, 60), Qt::NoButton, Qt::NoButton);
    require(canvas->canvasToViewTransform() == zoomed, "restoring input does not resume old drag");
    controller.shutdown();
}

void textEscapePreservesAnnotations(QApplication& app) {
    presentation::GlobalCanvasController controller(
        nullptr, {[&]() { return app.primaryScreen(); }, [](QWidget*, bool) { return true; }});
    controller.activate();
    app.processEvents();
    auto* canvas = controller.canvas();
    canvas->setCanvasTool(SnowCanvasTool::FreeDraw);
    mouse(canvas, QEvent::MouseButtonPress, {100, 100}, Qt::LeftButton, Qt::LeftButton);
    mouse(canvas, QEvent::MouseMove, {180, 140}, Qt::NoButton, Qt::LeftButton);
    mouse(canvas, QEvent::MouseButtonRelease, {180, 140}, Qt::LeftButton, Qt::NoButton);
    require(canvas->canvasHistoryState().canUndo, "create annotation before text editing");
    canvas->setCanvasTool(SnowCanvasTool::Text);
    mouse(canvas, QEvent::MouseButtonPress, {220, 180}, Qt::LeftButton, Qt::LeftButton);
    mouse(canvas, QEvent::MouseButtonRelease, {220, 180}, Qt::LeftButton, Qt::NoButton);
    require(canvas->hasActiveTextEditing(), "begin global canvas text draft");
    QKeyEvent text(QEvent::KeyPress, Qt::Key_A, Qt::NoModifier, QStringLiteral("a"));
    QApplication::sendEvent(canvas, &text);
    QKeyEvent select(QEvent::KeyPress, Qt::Key_A, Qt::ControlModifier, 0x10, 12, 0);
    QApplication::sendEvent(canvas, &select);
    QInputMethodQueryEvent query(Qt::ImCurrentSelection);
    QApplication::sendEvent(canvas, &query);
    require(query.value(Qt::ImCurrentSelection).toString() == QStringLiteral("a"),
            "native Select All must work from the physical Q position during annotation editing");
    PhysicalKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(canvas, &escape);
    app.processEvents();
    require(controller.active(), "Escape commits text without destroying annotations");
    require(!canvas->hasActiveTextEditing() && canvas->canvasHistoryState().canUndo,
            "Escape ends the draft and retains annotation history");
    require(canvas->undo() && canvas->canvasHistoryState().canUndo,
            "undo removes committed text while retaining the original annotation");
    require(canvas->undo() && !canvas->canvasHistoryState().canUndo,
            "a second undo removes the original annotation");
    PhysicalKeyEvent release(QEvent::KeyRelease, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(canvas, &release);
    PhysicalKeyEvent exit(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(canvas, &exit);
    app.processEvents();
    require(!controller.active(), "Escape still closes canvas after text commitment");
}

void savedToolbarLayout(QApplication& app) {
    const storage::ScreenshotToolbarSettings settings;
    const auto kind = storage::ScreenshotToolbarLayoutKind::DrawingTools;
    const auto original = settings.layout(kind);
    const storage::DrawingShortcutSettings shortcuts;
    const auto originalArrow = shortcuts.arrow();
    auto visible = original;
    for (auto& position : visible.positions)
        position.removeAll(QStringLiteral("arrow"));
    visible.positions.prepend({QStringLiteral("arrow")});
    visible.hidden.removeAll(QStringLiteral("arrow"));
    auto hidden = visible;
    for (auto& position : hidden.positions)
        position.removeAll(QStringLiteral("arrow"));
    hidden.hidden.append(QStringLiteral("arrow"));
    require(settings.setLayout(kind, visible), "save standalone arrow tool");
    presentation::GlobalCanvasController controller(
        nullptr, {[&]() { return app.primaryScreen(); }, [](QWidget*, bool) { return true; }});
    controller.activate();
    app.processEvents();
    auto* palette = controller.toolbar()->palette();
    auto* arrow =
        palette->findChild<adqt::widgets::AdButton*>(QStringLiteral("screenshotArrowButton"));
    require(arrow && arrow->isVisible(), "canvas loads saved drawing tool layout");
    require(settings.setLayout(kind, hidden), "hide arrow tool");
    const auto savedHiddenLayout = settings.layout(kind);
    app.processEvents();
    require(!arrow->isVisible(), "open canvas hides tools removed from the layout");
    require(shortcuts.setArrow({QStringLiteral("Ctrl+Alt+F12")}), "assign hidden arrow hotkey");
    const auto press = [&](Qt::Key key) {
        PhysicalKeyEvent down(QEvent::KeyPress, key, Qt::ControlModifier | Qt::AltModifier);
        QApplication::sendEvent(controller.canvas(), &down);
        PhysicalKeyEvent up(QEvent::KeyRelease, key, Qt::ControlModifier | Qt::AltModifier);
        QApplication::sendEvent(controller.canvas(), &up);
    };
    int arrows = 0;
    QObject::connect(palette, &ScreenshotToolPalette::arrowRequested, [&] { ++arrows; });
    press(Qt::Key_F12);
    require(arrows == 1 && controller.canvas()->canvasTool() == SnowCanvasTool::Arrow &&
                palette->stylePanel()->isVisible() && arrow->isHidden() &&
                settings.layout(kind) == savedHiddenLayout,
            "hidden canvas hotkey activates once with settings and preserves the layout");
    press(Qt::Key_F12);
    require(arrows == 1 && controller.canvas()->canvasTool() == SnowCanvasTool::Select &&
                arrow->isHidden(),
            "hidden canvas hotkey toggles back to Select without revealing the button");
    require(shortcuts.setArrow({QStringLiteral("Ctrl+Alt+F11")}), "remap hidden arrow hotkey");
    press(Qt::Key_F12);
    require(arrows == 1, "old hidden canvas hotkey stops activating after remapping");
    press(Qt::Key_F11);
    require(arrows == 2, "new hidden canvas hotkey activates without restoring the button");
    palette->globalCanvasClickThroughRequested();
    press(Qt::Key_F11);
    require(arrows == 2, "hidden drawing hotkeys respect canvas click-through mode");
    controller.activate();
    {
        QLineEdit input(controller.window());
        input.show();
        controller.window()->activateWindow();
        input.setFocus();
        app.processEvents();
        require(input.hasFocus(), "hidden hotkey fixture focuses a text field");
        PhysicalKeyEvent down(QEvent::KeyPress, Qt::Key_F11, Qt::ControlModifier | Qt::AltModifier);
        QApplication::sendEvent(&input, &down);
        PhysicalKeyEvent up(QEvent::KeyRelease, Qt::Key_F11, Qt::ControlModifier | Qt::AltModifier);
        QApplication::sendEvent(&input, &up);
        require(arrows == 2, "hidden drawing hotkeys leave focused text input untouched");
    }
    require(shortcuts.setArrow(originalArrow), "restore arrow hotkey");
    require(settings.setLayout(kind, visible), "restore visible arrow tool");
    app.processEvents();
    require(arrow->isVisible(), "open canvas follows drawing layout changes");
    for (const auto* name : {"globalCanvasClickThroughButton", "globalCanvasExitButton"}) {
        auto* button = palette->findChild<adqt::widgets::AdButton*>(QString::fromLatin1(name));
        require(button && button->isVisible(), "layout changes retain canvas actions");
    }
    require(settings.setLayout(kind, original), "restore drawing layout");
}

void magnifierUnavailableWithoutImageSources(QApplication& app) {
    const storage::ScreenshotToolbarSettings settings;
    const storage::DrawingSettings drawingSettings;
    const storage::DrawingShortcutSettings shortcuts;
    const auto kind = storage::ScreenshotToolbarLayoutKind::DrawingTools;
    const auto originalLayout = settings.layout(kind);
    const auto originalShortcut = shortcuts.shortcuts(QStringLiteral("magnifier"));
    const auto originalLastTool = settings.lastDrawingTool();
    const bool originalRemember = drawingSettings.rememberLastUsedTool();
    const auto restore = qScopeGuard([&] {
        static_cast<void>(settings.setLayout(kind, originalLayout));
        static_cast<void>(shortcuts.setShortcuts(QStringLiteral("magnifier"), originalShortcut));
        static_cast<void>(settings.setLastDrawingTool(originalLastTool));
        static_cast<void>(drawingSettings.setRememberLastUsedTool(originalRemember));
    });
    auto savedLayout = originalLayout;
    for (auto& position : savedLayout.positions)
        position.removeAll(QStringLiteral("magnifier"));
    savedLayout.positions.prepend({QStringLiteral("magnifier")});
    savedLayout.hidden.removeAll(QStringLiteral("magnifier"));
    require(
        settings.setLayout(kind, savedLayout) &&
            shortcuts.setShortcuts(QStringLiteral("magnifier"), {QStringLiteral("Ctrl+Alt+F12")}) &&
            drawingSettings.setRememberLastUsedTool(true),
        "save screenshot magnifier preferences before opening a global canvas");
    savedLayout = settings.layout(kind);
    presentation::GlobalCanvasController controller(
        nullptr, {[&]() { return app.primaryScreen(); }, [](QWidget*, bool) { return true; }});
    for (int session = 0; session < 2; ++session) {
        require(settings.setLastDrawingTool(QStringLiteral("magnifier")),
                "remember an image-backed tool before opening a global canvas");
        controller.activate();
        app.processEvents();
        auto* tools = controller.toolbar()->palette();
        auto* canvas = controller.canvas();
        require(!tools->findChild<adqt::widgets::AdButton*>(
                    QStringLiteral("screenshotMagnifierButton")) &&
                    !tools->canActivateDrawingShortcut(QStringLiteral("magnifier")) &&
                    !tools->activateDrawingShortcut(QStringLiteral("magnifier")) &&
                    !tools->activateToolShortcut(ScreenshotToolPalette::Tool::Magnifier) &&
                    !tools->activateRememberedDrawingTool(),
                "a global canvas cannot expose or activate a tool requiring captured pixels");
        PhysicalKeyEvent override(QEvent::ShortcutOverride, Qt::Key_F12,
                                  Qt::ControlModifier | Qt::AltModifier);
        override.ignore();
        QApplication::sendEvent(canvas, &override);
        require(!override.isAccepted(), "unavailable global canvas shortcuts must not claim keys");
        PhysicalKeyEvent press(QEvent::KeyPress, Qt::Key_F12,
                               Qt::ControlModifier | Qt::AltModifier);
        QApplication::sendEvent(canvas, &press);
        PhysicalKeyEvent release(QEvent::KeyRelease, Qt::Key_F12,
                                 Qt::ControlModifier | Qt::AltModifier);
        QApplication::sendEvent(canvas, &release);
        tools->magnifierRequested();
        require(canvas->canvasTool() == SnowCanvasTool::Select &&
                    settings.layout(kind) == savedLayout,
                "global canvas capability filtering must preserve screenshot preferences");
        auto groupedLayout = savedLayout;
        for (auto& position : groupedLayout.positions) {
            for (const auto* id : {"magnifier", "spotlight", "highlighter"})
                position.removeAll(QString::fromLatin1(id));
        }
        groupedLayout.positions.prepend({QStringLiteral("magnifier"), QStringLiteral("spotlight"),
                                         QStringLiteral("highlighter")});
        groupedLayout.hidden.removeAll(QStringLiteral("spotlight"));
        groupedLayout.hidden.removeAll(QStringLiteral("highlighter"));
        require(settings.setLayout(kind, groupedLayout), "save an image-backed tool in a stack");
        savedLayout = settings.layout(kind);
        app.processEvents();
        require(!tools->canActivateDrawingShortcut(QStringLiteral("magnifier")),
                "a live layout rebuild cannot enable unsupported global canvas tools");
        controller.shutdown();
        app.processEvents();
    }
}

void templateInsertionAfterNavigation(QApplication& app) {
    SnowCanvasRuntime source;
    SnowCanvasWidget sourceCanvas(source);
    sourceCanvas.resize(400, 300);
    sourceCanvas.show();
    app.processEvents();
    sourceCanvas.setCanvasTool(SnowCanvasTool::Shape);
    mouse(&sourceCanvas, QEvent::MouseButtonPress, {100, 100}, Qt::LeftButton, Qt::LeftButton);
    mouse(&sourceCanvas, QEvent::MouseMove, {180, 140}, Qt::NoButton, Qt::LeftButton);
    mouse(&sourceCanvas, QEvent::MouseButtonRelease, {180, 140}, Qt::LeftButton, Qt::NoButton);
    sourceCanvas.setCanvasTool(SnowCanvasTool::Select);
    mouse(&sourceCanvas, QEvent::MouseButtonPress, {140, 100}, Qt::LeftButton, Qt::LeftButton);
    mouse(&sourceCanvas, QEvent::MouseButtonRelease, {140, 100}, Qt::LeftButton, Qt::NoButton);
    const QByteArray payload = source.serializeSelectedDrawTemplate();
    require(!payload.isEmpty(), "serialize a real drawing template");
    const storage::DrawTemplateSettings settings;
    const auto original = settings.templates();
    require(settings.setTemplates({{QStringLiteral("Rectangle"), payload}}), "save test template");
    presentation::GlobalCanvasController controller(
        nullptr, {[&]() { return app.primaryScreen(); }, [](QWidget*, bool) { return true; }});
    controller.activate();
    app.processEvents();
    auto* canvas = controller.canvas();
    auto* select = controller.toolbar()->palette()->findChild<adqt::widgets::AdSelect*>(
        QStringLiteral("screenshotDrawTemplateSelect"));
    require(select != nullptr, "canvas exposes saved templates");
    for (const double zoom : {0.5, 1.0, 2.0}) {
        canvas->clearDocument();
        canvas->setViewportCamera(5000, -3000, zoom);
        select->selected(QStringLiteral("draw-template:0"), QStringLiteral("Rectangle"));
        require(canvas->canvasHistoryState().canUndo, "template insertion creates history");
        canvas->resetEditingState();
        const QImage image = canvas->grab().toImage();
        QRect painted;
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x)
                if (image.pixelColor(x, y).alpha() > 10)
                    painted = painted.united(QRect(x, y, 1, 1));
        require(!painted.isEmpty() &&
                    QLineF(QRectF(painted).center(), QRectF(image.rect()).center()).length() < 4,
                "templates remain centered in the visible viewport after pan and zoom");
    }
    require(settings.setTemplates(original), "restore template library");
}

void canvasEraserTools(QApplication& app) {
    presentation::GlobalCanvasController controller(
        nullptr, {[&]() { return app.primaryScreen(); }, [](QWidget*, bool) { return true; }});
    controller.activate();
    app.processEvents();
    verifyEraserToolbarHost(*controller.toolbar()->palette(), *controller.canvas(), require);
    controller.shutdown();
    controller.activate();
    app.processEvents();
    auto* palette = controller.toolbar()->palette();
    require(palette->activateDrawingShortcut(QStringLiteral("eraser")) &&
                controller.canvas()->canvasTool() == SnowCanvasTool::BrushEraser &&
                controller.canvas()->canvasStyleToolbarState().brushEraserStyle.strokeWidth == 31,
            "new canvas sessions restore the eraser variant and independent width");
}

void savedCanvasStylesSurviveReopening(QApplication& app) {
    const auto original = presentation::screenshotCanvasToolStyleDefaults();
    const auto restore = qScopeGuard(
        [&] { static_cast<void>(presentation::persistScreenshotCanvasToolStyles(original)); });
    auto expected = original;
    expected.watermark.color = QColor(25, 51, 77, 128);
    expected.watermark.fontSize = 41;
    expected.watermark.fontFamily = QStringLiteral("Helvetica");
    expected.watermark.angle = -35;
    expected.watermark.gap = 88;
    expected.watermark.opacity = 0.31;
    expected.spotlight.color = QColor(21, 43, 65, 160);
    expected.spotlight.opacity = 0.24;
    expected.spotlightShape = SnowCanvasRectangleShape::Diamond;
    expected.arrow.arrowShaftType = SnowCanvasArrowShaftType::Tapered;
    expected.arrow.arrowRatio = 2.3;
    require(presentation::persistScreenshotCanvasToolStyles(expected), "save canvas style fixture");
    presentation::GlobalCanvasController controller(
        nullptr, {[&]() { return app.primaryScreen(); }, [](QWidget*, bool) { return true; }});
    for (int session = 0; session < 2; ++session) {
        controller.activate();
        app.processEvents();
        auto* canvas = controller.canvas();
        auto* palette = controller.toolbar()->palette();
        require(canvas->canvasWatermarkConfig() == expected.watermark,
                "new global canvas sessions must restore every saved watermark appearance field");
        require(canvas->canvasSpotlightConfig() == expected.spotlight,
                "new global canvas sessions must restore saved spotlight color and opacity");
        require(palette->creationStyleDefaults().watermark == expected.watermark &&
                    palette->creationStyleDefaults().spotlight == expected.spotlight,
                "canvas and palette must start with matching saved appearance preferences");
        require(!canvas->canvasHistoryState().canUndo,
                "restoring saved appearance must not add document history");
        require(palette->activateDrawingShortcut(QStringLiteral("watermark")),
                "activate restored watermark controls");
        auto* watermarkColor = palette->findChild<adqt::widgets::AdColorPicker*>(
            QStringLiteral("screenshotWatermarkColorPicker"));
        auto* watermarkOpacity = palette->findChild<adqt::widgets::AdSlider*>(
            QStringLiteral("screenshotWatermarkOpacitySlider"));
        require(watermarkColor && watermarkColor->value().solidColor == expected.watermark.color &&
                    watermarkOpacity && watermarkOpacity->value() == 31,
                "watermark controls must display the saved color and opacity");
        require(palette->activateToolShortcut(ScreenshotToolPalette::Tool::Spotlight),
                "activate restored spotlight controls");
        auto* spotlightColor = palette->findChild<adqt::widgets::AdColorPicker*>(
            QStringLiteral("screenshotSpotlightColorPicker"));
        auto* spotlightOpacity = palette->findChild<adqt::widgets::AdSlider*>(
            QStringLiteral("screenshotSpotlightOpacitySlider"));
        require(spotlightColor && spotlightColor->value().solidColor == expected.spotlight.color &&
                    spotlightOpacity &&
                    spotlightOpacity->value() == expected.spotlight.opacity * 100,
                "spotlight controls must display the saved color and opacity");
        require(canvas->canvasStyleToolbarState().shapeStyle.shape == expected.spotlightShape,
                "restoring spotlight appearance must retain its saved cutout shape");
        require(palette->activateDrawingShortcut(QStringLiteral("arrow")),
                "activate restored arrow defaults");
        const auto arrow = canvas->canvasStyleToolbarState().shapeStyle;
        require(arrow.arrowShaftType == expected.arrow.arrowShaftType &&
                    arrow.arrowRatio == expected.arrow.arrowRatio,
                "global canvas sessions must also restore saved arrow shaft and ratio");
        if (session == 0) {
            require(palette->activateDrawingShortcut(QStringLiteral("watermark")),
                    "activate watermark for an appearance edit");
            expected.watermark.fontSize = 53;
            require(canvas->commitStyleEdit(
                        SnowCanvasWatermarkEdit{expected.watermark, SnowCanvasWatermarkFontSize}),
                    "commit watermark appearance through the shared style binding");
            require(palette->activateToolShortcut(ScreenshotToolPalette::Tool::Spotlight),
                    "activate spotlight for an appearance edit");
            expected.spotlight.opacity = 0.42;
            require(canvas->commitStyleEdit(
                        SnowCanvasSpotlightEdit{expected.spotlight, SnowCanvasSpotlightOpacity}),
                    "commit spotlight appearance through the shared style binding");
            const auto saved = presentation::screenshotCanvasToolStyleDefaults();
            require(saved.watermark == expected.watermark && saved.spotlight == expected.spotlight,
                    "explicit appearance edits must preserve the other saved fields");
        }
        controller.shutdown();
    }
}

void canvasHistoryShortcuts(QApplication& app) {
    presentation::GlobalCanvasController controller(
        nullptr, {[&]() { return app.primaryScreen(); }, [](QWidget*, bool) { return true; }});
    storage::ScreenshotShortcutSettings settings;
    const storage::DrawingShortcutSettings drawing;
    const auto originalArrow = drawing.arrow();
    const auto originalReset = drawing.shortcuts(QStringLiteral("reset_canvas"));
    const auto originalUndo = settings.shortcuts(QStringLiteral("undo"));
    const auto originalRedo = settings.shortcuts(QStringLiteral("redo"));
    const auto press = [](QWidget* receiver, Qt::Key key, Qt::KeyboardModifiers modifiers) {
        PhysicalKeyEvent down(QEvent::KeyPress, key, modifiers);
        QApplication::sendEvent(receiver, &down);
        PhysicalKeyEvent up(QEvent::KeyRelease, key, modifiers);
        QApplication::sendEvent(receiver, &up);
    };
    require(settings.setShortcuts(QStringLiteral("undo"), {QStringLiteral("Ctrl+Z")}) &&
                settings.setShortcuts(QStringLiteral("redo"), {QStringLiteral("Ctrl+Y")}),
            "set default history keys");
    for (int session = 0; session < 2; ++session) {
        controller.activate();
        app.processEvents();
        auto* canvas = controller.canvas();
        auto* toolbar = controller.toolbar();
        int resets = 0;
        QObject::connect(toolbar->palette(), &ScreenshotToolPalette::resetCanvasRequested, canvas,
                         [&resets]() { ++resets; });
        auto initial = canvas->canvasWatermarkConfig();
        auto edited = initial;
        edited.text = QStringLiteral("GLOBAL HISTORY");
        require(canvas->setCanvasWatermarkConfig(edited), "commit history edit");
        for (const auto type : {QEvent::KeyPress, QEvent::KeyRelease}) {
            QKeyEvent undo(type, Qt::Key_Y, Qt::ControlModifier, 0x2c, 6, 0);
            QApplication::sendEvent(canvas, &undo);
        }
        require(canvas->canvasWatermarkConfig().text == initial.text,
                "canvas undo uses the physical Z position on QWERTZ");
        press(toolbar, Qt::Key_Y, Qt::ControlModifier);
        require(canvas->canvasWatermarkConfig().text == edited.text, "toolbar keyboard redo");
        require(storage::ApplicationStorage::instance().configuration().setValue(
                    QStringLiteral("drawing_shortcuts/reset_canvas"),
                    QJsonArray{QStringLiteral("Ctrl+Y"), QStringLiteral("Ctrl+F4")}),
                "simulate an older configuration sharing Reset canvas with Redo");
        press(canvas, Qt::Key_Y, Qt::ControlModifier);
        require(resets == 0, "unavailable Redo must not invoke a legacy Reset canvas binding");
        press(canvas, Qt::Key_F4, Qt::ControlModifier);
        require(resets == 1 && controller.active(),
                "modified F4 must reset the canvas once and leave the session open");
        require(drawing.setShortcuts(QStringLiteral("reset_canvas"), originalReset),
                "restore the canvas reset shortcut");
        require(settings.setShortcuts(QStringLiteral("undo"), {QStringLiteral("Ctrl+F10")}),
                "remap undo while the canvas is open");
        press(toolbar, Qt::Key_Z, Qt::ControlModifier);
        press(canvas, Qt::Key_Z, Qt::ControlModifier);
        require(canvas->canvasWatermarkConfig().text == edited.text,
                "neither the toolbar nor the drawing engine may run a remapped history key");
        {
            QLineEdit input(controller.window());
            input.show();
            controller.window()->activateWindow();
            input.setFocus();
            app.processEvents();
            require(input.hasFocus(), "text input owns keyboard focus");
            press(&input, Qt::Key_F10, Qt::ControlModifier);
            require(canvas->canvasWatermarkConfig().text == edited.text,
                    "text fields retain history input");
        }
        canvas->setFocus();
        toolbar->palette()->globalCanvasClickThroughRequested();
        press(toolbar, Qt::Key_F10, Qt::ControlModifier);
        require(canvas->canvasWatermarkConfig().text == edited.text,
                "click-through blocks drawing history shortcuts");
        controller.activate();
        adqt::widgets::AdColorPicker picker;
        toolbar->palette()->canvasColorSamplingRequested(&picker);
        press(canvas, Qt::Key_F10, Qt::ControlModifier);
        require(canvas->canvasWatermarkConfig().text == edited.text,
                "color sampling blocks history shortcuts");
        press(canvas, Qt::Key_Escape, Qt::NoModifier);
        press(toolbar, Qt::Key_F10, Qt::ControlModifier);
        require(canvas->canvasWatermarkConfig().text == initial.text, "remapped undo works");
        require(drawing.setShortcuts(QStringLiteral("reset_canvas"), {}) &&
                    settings.setShortcuts(QStringLiteral("redo"), {}),
                "clear Reset canvas and disable redo");
        press(toolbar, Qt::Key_Y, Qt::ControlModifier);
        press(canvas, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        require(canvas->canvasWatermarkConfig().text == initial.text,
                "disabled redo must also suppress the drawing engine's default");
        require(settings.setShortcuts(QStringLiteral("redo"),
                                      {QStringLiteral("Ctrl+F11"), QStringLiteral("Ctrl+Shift+Z")}),
                "remap redo while the canvas is open");
        press(canvas, Qt::Key_F11, Qt::ControlModifier);
        require(canvas->canvasWatermarkConfig().text == edited.text, "remapped redo works");
        press(canvas, Qt::Key_F10, Qt::ControlModifier);
        require(canvas->canvasWatermarkConfig().text == initial.text, "undo the edit again");
        press(canvas, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        require(canvas->canvasWatermarkConfig().text == edited.text,
                "Ctrl+Shift+Z must redo the edit immediately after reassignment");
        const auto previousTool = canvas->canvasTool();
        require(!drawing.setArrow({QStringLiteral("Ctrl+F11")}) && drawing.arrow() == originalArrow,
                "an Arrow binding that can never beat Redo must be rejected");
        press(canvas, Qt::Key_F11, Qt::ControlModifier);
        require(canvas->canvasTool() == previousTool,
                "unavailable Redo must leave the current tool selected");
        require(settings.setShortcuts(QStringLiteral("undo"), {QStringLiteral("Ctrl+Shift+C")}) &&
                    settings.setShortcuts(QStringLiteral("redo"), {QStringLiteral("Ctrl+Alt+Z")}),
                "assign modified copy and undo keys while the canvas is open");
        press(canvas, Qt::Key_C, Qt::ControlModifier | Qt::ShiftModifier);
        require(canvas->canvasWatermarkConfig().text == initial.text,
                "Ctrl+Shift+C must dispatch the configured Undo");
        press(canvas, Qt::Key_Z, Qt::ControlModifier | Qt::AltModifier);
        require(canvas->canvasWatermarkConfig().text == edited.text,
                "Ctrl+Alt+Z must dispatch Redo without invoking the engine's Undo");
        require(settings.setShortcuts(QStringLiteral("undo"), {QStringLiteral("Ctrl+Z")}) &&
                    settings.setShortcuts(QStringLiteral("redo"), {QStringLiteral("Ctrl+Y")}) &&
                    drawing.setShortcuts(QStringLiteral("reset_canvas"), originalReset),
                "restore default keys before recreating session");
        controller.shutdown();
    }
    require(settings.setShortcuts(QStringLiteral("undo"), originalUndo) &&
                settings.setShortcuts(QStringLiteral("redo"), originalRedo),
            "restore settings");
}

void canvasRightQuickSelection(QApplication& app) {
    presentation::GlobalCanvasController controller(
        nullptr, {[&]() { return app.primaryScreen(); }, [](QWidget*, bool) { return true; }});
    controller.activate();
    app.processEvents();
    auto* canvas = controller.canvas();
    canvas_quick_selection_test::drawStroke(*canvas);
    canvas_quick_selection_test::selectAndDragStroke(*canvas);
    require(controller.active(), "right selection preserves global canvas session");
    controller.shutdown();
}

void canvasQuickSelectionSettings(QApplication& app) {
    const storage::DrawingSettings settings;
    const QStringList original = settings.quickSelectionDisabledTools();
    const auto restore = qScopeGuard([&]() {
        require(settings.setQuickSelectionDisabledTools(original),
                "restore quick-selection settings");
    });
    require(settings.setQuickSelectionDisabledTools({QStringLiteral("free-draw")}),
            "disable pen quick selection before opening canvas");
    presentation::GlobalCanvasController controller(
        nullptr, {[&]() { return app.primaryScreen(); }, [](QWidget*, bool) { return true; }});
    for (int session = 0; session < 2; ++session) {
        controller.activate();
        app.processEvents();
        auto* canvas = controller.canvas();
        canvas_quick_selection_test::drawStroke(*canvas);
        require(!canvas->hasQuickSelectionTargetAt({120, 100}, Qt::LeftButton),
                "new full-screen sessions apply saved pen quick-selection exclusions");
        const auto clickStroke = [&]() {
            require(canvas->resetEditingState() && canvas->setCanvasTool(SnowCanvasTool::FreeDraw),
                    "restart pen creation without a selection");
            mouse(canvas, QEvent::MouseButtonPress, {120, 100}, Qt::LeftButton, Qt::LeftButton);
            mouse(canvas, QEvent::MouseButtonRelease, {120, 100}, Qt::LeftButton, Qt::NoButton);
        };
        clickStroke();
        require(canvas->canvasStyleToolbarState().source ==
                    SnowCanvasStyleToolbarSource::DefaultFreeDraw,
                "disabled left quick selection creates instead of selecting a pen stroke");
        require(canvas->undo(), "remove the dot created while quick selection is disabled");

        require(settings.setQuickSelectionDisabledTools({QStringLiteral("shape")}),
                "replace live exclusions with the shape tool");
        require(canvas->hasQuickSelectionTargetAt({120, 100}, Qt::LeftButton),
                "replacing exclusions immediately enables pen quick selection");
        clickStroke();
        require(canvas->canvasStyleToolbarState().source ==
                    SnowCanvasStyleToolbarSource::SelectedFreeDraw,
                "enabled left quick selection selects the existing pen stroke");
        require(canvas->resetEditingState() && canvas->setCanvasTool(SnowCanvasTool::Shape),
                "activate shape fixture");
        mouse(canvas, QEvent::MouseButtonPress, {60, 170}, Qt::LeftButton, Qt::LeftButton);
        mouse(canvas, QEvent::MouseMove, {180, 230}, Qt::NoButton, Qt::LeftButton);
        mouse(canvas, QEvent::MouseButtonRelease, {180, 230}, Qt::LeftButton, Qt::NoButton);
        require(canvas->resetEditingState() && canvas->setCanvasTool(SnowCanvasTool::Shape),
                "clear shape fixture selection");
        require(!canvas->hasQuickSelectionTargetAt({120, 170}, Qt::LeftButton) &&
                    canvas->hasQuickSelectionTargetAt({120, 170}, Qt::RightButton),
                "shape exclusions disable left selection while retaining right selection");
        require(settings.setQuickSelectionDisabledTools({}), "clear live exclusions");
        mouse(canvas, QEvent::MouseButtonPress, {120, 170}, Qt::LeftButton, Qt::LeftButton);
        mouse(canvas, QEvent::MouseButtonRelease, {120, 170}, Qt::LeftButton, Qt::NoButton);
        require(canvas->canvasStyleToolbarState().source ==
                    SnowCanvasStyleToolbarSource::SelectedRectangle,
                "clearing exclusions immediately restores shape quick selection");

        require(settings.setQuickSelectionDisabledTools({QStringLiteral("free-draw")}),
                "disable pen quick selection again while the canvas is open");
        clickStroke();
        require(canvas->canvasStyleToolbarState().source ==
                    SnowCanvasStyleToolbarSource::DefaultFreeDraw,
                "live pen exclusions reach the full-screen canvas input path");
        require(canvas->undo() && canvas->resetEditingState() &&
                    canvas->setCanvasTool(SnowCanvasTool::FreeDraw),
                "remove the second dot and prepare right selection");
        canvas_quick_selection_test::selectAndDragStroke(*canvas);
        controller.activate();
        controller.activate();
        require(!canvas->hasQuickSelectionTargetAt({120, 135}, Qt::LeftButton) &&
                    canvas->hasQuickSelectionTargetAt({120, 135}, Qt::RightButton),
                "click-through transitions preserve quick-selection preferences");
        controller.toolbar()->palette()->resetCanvasRequested();
        canvas_quick_selection_test::drawStroke(*canvas);
        require(!canvas->hasQuickSelectionTargetAt({120, 100}, Qt::LeftButton),
                "resetting the canvas preserves quick-selection preferences");
        controller.shutdown();
    }
}

void angleCanvasWheel(QApplication& app) {
    presentation::GlobalCanvasController controller(
        nullptr, {[&]() { return app.primaryScreen(); }, [](QWidget*, bool) { return true; }});
    controller.activate();
    app.processEvents();
    require(controller.canvas() != nullptr && controller.toolbar() != nullptr,
            "create global angle host fixture");
    controller.toolbar()->palette()->angleToolRequested();
    require(controller.canvas()->canvasTool() == SnowCanvasTool::Angle,
            "global angle toolbar activation reaches the canvas");
    angle_wheel_host_test_support::exercise(*controller.canvas());
    controller.shutdown();
}

void canvasClickThroughToolbarOpacity(QApplication& app) {
    const QPoint originalCursor = QCursor::pos();
    const auto restoreCursor = qScopeGuard([&]() { QCursor::setPos(originalCursor); });
    bool failTransition = false;
    presentation::GlobalCanvasController controller(
        nullptr,
        {[&]() { return app.primaryScreen(); }, [&](QWidget*, bool) { return !failTransition; }});
    controller.activate();
    app.processEvents();
    auto* toolbar = controller.toolbar();
    auto* toggle = toolbar->palette()->findChild<adqt::widgets::AdButton*>(
        QStringLiteral("globalCanvasClickThroughButton"));
    auto* timer =
        controller.window()->findChild<QTimer*>(QStringLiteral("globalCanvasToolbarOpacityTimer"));
    require(toggle && timer, "opacity fixture requires the click-through button and hover timer");
    const QPoint inside = toggle->mapToGlobal(toggle->rect().center());
    const QPoint outside = toolbar->geometry().topLeft() - QPoint(20, 20);
    const auto hover = [&](const QPoint& position) {
        QCursor::setPos(position);
        require(QMetaObject::invokeMethod(timer, "timeout", Qt::DirectConnection),
                "toolbar opacity refresh must be deterministic");
    };
    const auto requireOpacity = [&](qreal opacity, const char* message) {
        require(qAbs(toolbar->windowOpacity() - opacity) < 0.01, message);
        require(controller.window()->windowOpacity() == 1.0,
                "toolbar fading must preserve the canvas and annotation opacity");
    };
    hover(outside);
    require(!timer->isActive(), "drawing mode does not poll for toolbar hover");
    requireOpacity(1.0, "drawing toolbar remains opaque away from the pointer");
    failTransition = true;
    toggle->click();
    require(!controller.clickThrough() && !timer->isActive(),
            "failed click-through entry does not enable toolbar fading");
    requireOpacity(1.0, "failed click-through entry preserves toolbar opacity");
    failTransition = false;
    toggle->click();
    require(controller.clickThrough() && timer->isActive(),
            "click-through starts watching hover even without a canvas mouse event");
    requireOpacity(0.32, "click-through immediately fades a toolbar outside the pointer");
    hover(inside);
    requireOpacity(1.0, "entering the click-through toolbar restores full opacity");
    require(!toolbar->testAttribute(Qt::WA_TransparentForMouseEvents),
            "the faded toolbar must retain its input controls");
    hover(outside);
    requireOpacity(0.32, "leaving the click-through toolbar makes it semi-transparent");
    // The fixed native frame includes unused transparent space around the rows.
    const QPoint unused = toolbar->mapToGlobal(QPoint(0, 0));
    require(!toolbar->containsInteractiveGlobalPoint(unused),
            "opacity fixture requires unused toolbar frame space");
    hover(unused);
    requireOpacity(0.32, "unused toolbar frame space must not count as hovering controls");
    toolbar->palette()->brushRequested();
    app.processEvents();
    auto* style = toolbar->palette()->stylePanel();
    require(style && style->isVisible(), "opacity fixture requires a visible style row");
    hover(style->mapToGlobal(style->rect().center()));
    requireOpacity(1.0, "hovering the secondary style toolbar restores full opacity");
    {
        adqt::widgets::AdPopover popover(toolbar);
        popover.setSourceWidget(toggle);
        auto* content = new QWidget;
        content->setFixedSize(160, 80);
        popover.setContentWidget(content);
        popover.show();
        app.processEvents();
        auto* surface = popover.surfaceWidget();
        require(surface && surface->isVisible(), "opacity fixture opens an owned toolbar popup");
        hover(surface->mapToGlobal(surface->rect().center()));
        requireOpacity(1.0, "hovering an owned popup keeps its toolbar fully opaque");
        popover.hide();
    }
    hover(outside);
    failTransition = true;
    controller.activate();
    require(controller.clickThrough() && timer->isActive(),
            "failed click-through exit retains hover tracking");
    requireOpacity(0.32, "failed click-through exit preserves the faded toolbar");
    hover(inside);
    requireOpacity(1.0, "hover still restores opacity after a failed mode transition");
    hover(outside);
    toolbar->hide();
    require(!timer->isActive(), "a hidden toolbar stops polling for hover");
    toolbar->show();
    require(timer->isActive(), "showing the click-through toolbar resumes hover tracking");
    requireOpacity(0.32, "showing the toolbar refreshes its opacity from the current pointer");
    failTransition = false;
    controller.activate();
    require(!controller.clickThrough() && !timer->isActive(),
            "exiting click-through stops hover polling");
    requireOpacity(1.0, "exiting click-through restores full opacity outside the toolbar");
    hover(inside);
    toggle->click();
    require(controller.clickThrough() && timer->isActive(), "re-enter click-through while hovered");
    requireOpacity(1.0, "enabling click-through under the pointer keeps the toolbar opaque");
    controller.shutdown();
    controller.activate();
    require(controller.toolbar()->windowOpacity() == 1.0 && !controller.clickThrough(),
            "a new canvas session starts with an opaque toolbar");
    controller.shutdown();
}

void canvasClickThroughButtonStyle(QApplication& app) {
    using adqt::widgets::AdButton;
    using presentation::styles::ThemeMode;
    auto& theme = presentation::styles::ThemeManager::instance();
    const auto originalMode = theme.themeMode();
    const auto restoreTheme = qScopeGuard([&]() {
        theme.setThemeMode(originalMode);
        adqt::theme::ThemeManager::instance().applyTo(app);
    });
    bool failTransition = false;
    presentation::GlobalCanvasController controller(
        nullptr,
        {[&]() { return app.primaryScreen(); }, [&](QWidget*, bool) { return !failTransition; }});
    controller.activate();
    auto* palette = controller.toolbar()->palette();
    auto* toggle = palette->findChild<AdButton*>(QStringLiteral("globalCanvasClickThroughButton"));
    AdButton* select = nullptr;
    for (auto* button : palette->findChildren<AdButton*>()) {
        if (button->accessibleName() == QStringLiteral("Select elements"))
            select = button;
    }
    require(toggle && select, "click-through style test requires both toolbar buttons");
    const auto background = [](AdButton* button) {
        QImage image(button->size(), QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        button->render(&painter);
        painter.end();
        return image.pixelColor(qMax(1, image.width() / 8), image.height() / 2);
    };
    const auto requireStyle = [&](bool enabled) {
        require(controller.clickThrough() == enabled && toggle->isChecked() == enabled,
                "click-through checked state must reflect the committed canvas state");
        if (enabled)
            palette->setActiveTool(ScreenshotToolPalette::Tool::Select);
        else
            palette->clearActiveTool();
        require(toggle->buttonStyle() == select->buttonStyle() &&
                    toggle->accentRole() == select->accentRole(),
                "click-through must use the same active and inactive style as drawing tools");
        for (const bool hovered : {false, true}) {
            toggle->setAttribute(Qt::WA_UnderMouse, hovered);
            select->setAttribute(Qt::WA_UnderMouse, hovered);
            for (const bool pressed : {false, true}) {
                toggle->setDown(pressed);
                select->setDown(pressed);
                require(
                    background(toggle) == background(select),
                    "click-through backgrounds must match drawing tools at rest, hover and press");
            }
        }
        toggle->setDown(false);
        select->setDown(false);
        toggle->setAttribute(Qt::WA_UnderMouse, false);
        select->setAttribute(Qt::WA_UnderMouse, false);
        const auto scheme = theme.themeColorScheme();
        const QColor expected = enabled ? scheme.map.colorWhite : scheme.map.colorText;
        const QImage icon =
            toggle->icon().pixmap(toggle->iconSize(), QIcon::Normal, QIcon::Off).toImage();
        bool hasForeground = false;
        for (int y = 0; y < icon.height(); ++y) {
            for (int x = 0; x < icon.width(); ++x) {
                const QColor pixel = icon.pixelColor(x, y);
                hasForeground |= pixel.alpha() >= 200 && pixel.rgb() == expected.rgb();
            }
        }
        require(hasForeground, "click-through icon must follow the toolbar foreground and theme");
    };
    for (const auto mode : {ThemeMode::Light, ThemeMode::Dark, ThemeMode::Light}) {
        theme.setThemeMode(mode);
        adqt::theme::ThemeManager::instance().applyTo(app);
        app.processEvents();
        requireStyle(false);
        toggle->click();
        requireStyle(true);
        failTransition = true;
        toggle->click();
        requireStyle(true);
        failTransition = false;
        controller.activate();
        requireStyle(false);
    }
    controller.shutdown();
}

#ifdef Q_OS_MACOS
void canvasSafeAreaChangesPreserveDrawing(QApplication& app) {
    presentation::GlobalCanvasController controller(
        nullptr, {[&]() { return app.primaryScreen(); }, [](QWidget*, bool) { return true; }});
    controller.activate();
    app.processEvents();
    auto* window = controller.window();
    auto* canvas = controller.canvas();
    canvas->setViewportCamera(237, 159, 1.5);
    const QTransform camera = canvas->canvasToViewTransform();
    const QRect geometry = window->geometry();
    const QCursor idleCursor = canvas->cursor();
    adqt::widgets::AdColorPicker picker;
    controller.toolbar()->palette()->canvasColorSamplingRequested(&picker);
    const QCursor samplingCursor = canvas->cursor();
    require(samplingCursor.shape() == Qt::BitmapCursor || samplingCursor.shape() == Qt::CrossCursor,
            "safe-area fixture must start canvas color sampling");
    safe_area_tests::exercise(*window->windowHandle(), [&](QMargins margins) {
        require(window->windowHandle()->safeAreaMargins() == margins,
                "canvas fixture must expose logical safe-area margins");
        require(window->geometry() == geometry && canvas->geometry() == window->rect(),
                "safe-area changes must retain the full-screen drawing surface");
        require(canvas->cursor() == samplingCursor,
                "safe-area notifications must not cancel color sampling on an unchanged canvas");
        require(canvas->canvasToViewTransform() == camera,
                "safe-area changes must preserve the canvas camera and coordinate mapping");
    });
    window->resize(window->size() + QSize(20, 30));
    require(canvas->geometry() == window->rect() && canvas->cursor() == idleCursor,
            "a real canvas resize must still resize the drawing surface and cancel sampling");
    const QPointF landmark(17, 19);
    require(
        (canvas->canvasToViewTransform().map(landmark) - camera.map(landmark)).manhattanLength() <
                0.001 &&
            qAbs(canvas->canvasToViewTransform().m11() - camera.m11()) < 0.001,
        "a real canvas resize must preserve pan and zoom");
    controller.shutdown();
}
#endif

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
#ifdef Q_OS_WIN
    // Static Qt's offscreen font database does not discover Windows fonts.
    require(
        QFontDatabase::addApplicationFont(
            QDir(qEnvironmentVariable("WINDIR")).filePath(QStringLiteral("Fonts/segoeui.ttf"))) >=
            0,
        "load a font for inline text editing");
#endif
#ifdef Q_OS_MACOS
    canvasCollectionBehavior();
    if (app.arguments().contains(QStringLiteral("--platform-only")))
        return 0;
#endif
    QTemporaryDir directory;
    auto& storage = storage::ApplicationStorage::instance();
    require(storage
                .initialize({directory.filePath(QStringLiteral("bin")),
                             directory.filePath(QStringLiteral("data")), 60000})
                .success,
            "initialize storage");
#ifdef Q_OS_MACOS
    if (app.arguments().contains(QStringLiteral("--safe-area-only"))) {
        canvasSafeAreaChangesPreserveDrawing(app);
        storage.shutdown();
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--native-only"))) {
        nativeCanvasLifecycle();
        storage.shutdown();
        return 0;
    }
#endif
#ifdef Q_OS_WIN
    if (app.arguments().contains(QStringLiteral("--laser-native-only"))) {
        const bool success = nativeCanvasLaserPointer(app);
        storage.shutdown();
        return success ? 0 : 1;
    }
    if (app.arguments().contains(QStringLiteral("--native-only"))) {
        nativeInput();
        storage.shutdown();
        return 0;
    }
#endif
    if (app.arguments().contains(QStringLiteral("--crosshair-only"))) {
        presentation::GlobalCanvasController controller(
            nullptr, {[&]() { return app.primaryScreen(); }, [](QWidget*, bool) { return true; }});
        controller.activate();
        require(controller.active(), "global crosshair fixture must create its canvas");
        auto* canvas = controller.canvas();
        require(canvas->setCanvasTool(SnowCanvasTool::Shape), "activate a global crosshair tool");
        require(canvas->cursor().shape() == Qt::BitmapCursor &&
                    canvas->cursor() != presentation::crosshairCursor(canvas->devicePixelRatioF()),
                "global drawing tools must show the stroke on the crosshair");
        mouse(canvas, QEvent::MouseButtonPress, {60, 100}, Qt::LeftButton, Qt::LeftButton);
        mouse(canvas, QEvent::MouseMove, {180, 160}, Qt::NoButton, Qt::LeftButton);
        mouse(canvas, QEvent::MouseButtonRelease, {180, 160}, Qt::LeftButton, Qt::NoButton);
        require(canvas->resetEditingStatePreservingTool(), "clear the rectangle selection");
        const QPointF start(120, 100);
        const QPointF end(120, 190);
        mouse(canvas, QEvent::MouseMove, start, Qt::NoButton, Qt::NoButton);
        require(canvas->cursor().shape() == Qt::SizeAllCursor, "hover the rectangle edge");
        mouse(canvas, QEvent::MouseButtonPress, start, Qt::MiddleButton, Qt::MiddleButton);
        mouse(canvas, QEvent::MouseMove, {120, 150}, Qt::NoButton, Qt::MiddleButton);
        mouse(canvas, QEvent::MouseButtonRelease, end, Qt::MiddleButton, Qt::NoButton);
        require(canvas->cursor().shape() == Qt::SizeAllCursor,
                "global pan release must resolve hover after applying the final camera delta");
        mouse(canvas, QEvent::MouseMove, start, Qt::NoButton, Qt::NoButton);
        QWheelEvent zoom(end, canvas->mapToGlobal(end), {}, {0, 120}, Qt::NoButton,
                         Qt::ControlModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(canvas, &zoom);
        require(canvas->cursor().shape() == Qt::SizeAllCursor,
                "global zoom must resolve hover at the wheel anchor");
        controller.shutdown();
        storage.shutdown();
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--click-through-opacity-only"))) {
        canvasClickThroughToolbarOpacity(app);
        storage.shutdown();
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--click-through-style-only"))) {
        canvasClickThroughButtonStyle(app);
        storage.shutdown();
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--laser-pointer-only"))) {
        canvasLaserPointer(app);
        storage.shutdown();
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--angle-wheel-only"))) {
        angleCanvasWheel(app);
        storage.shutdown();
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--right-quick-selection-only"))) {
        canvasRightQuickSelection(app);
        storage.shutdown();
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--automatic-selection-only"))) {
        canvas_automatic_selection_test::exercise([&](auto verify) {
            presentation::GlobalCanvasController controller(
                nullptr,
                {[&] { return app.primaryScreen(); }, [](QWidget*, bool) { return true; }});
            controller.activate();
            require(controller.canvas() != nullptr, "create global canvas");
            verify(*controller.canvas());
            controller.shutdown();
        });
        storage.shutdown();
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--canvas-preferences-only"))) {
        canvas_preferences_test::exercise([&](auto verify) {
            presentation::GlobalCanvasController controller(
                nullptr,
                {[&] { return app.primaryScreen(); }, [](QWidget*, bool) { return true; }});
            controller.activate();
            require(controller.canvas() != nullptr, "create global canvas for preferences");
            verify(*controller.canvas());
            controller.shutdown();
        });
        storage.shutdown();
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--quick-selection-settings-only"))) {
        canvasQuickSelectionSettings(app);
        storage.shutdown();
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--saved-styles-only"))) {
        savedCanvasStylesSurviveReopening(app);
        storage.shutdown();
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--history-shortcuts-only"))) {
        canvasHistoryShortcuts(app);
        storage.shutdown();
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--eraser-only"))) {
        canvasEraserTools(app);
        storage.shutdown();
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--window-shadow-only"))) {
        canvasWindowHasNoNativeShadow();
        storage.shutdown();
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--text-escape-only"))) {
        textEscapePreservesAnnotations(app);
        storage.shutdown();
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--color-sampling-only"))) {
        canvasColorSamplingLifecycle(app);
        canvasColorSampling(app, app.primaryScreen());
        auto* native = new CanvasTestScreen;
        QWindowSystemInterface::handleScreenAdded(native);
        canvasColorSampling(app, native->screen());
        QWindowSystemInterface::handleScreenRemoved(native);
        storage.shutdown();
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--color-sampling-native-only"))) {
        for (QScreen* screen : app.screens())
            canvasColorSampling(app, screen);
        storage.shutdown();
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--saved-layout-only")) ||
        app.arguments().contains(QStringLiteral("--hidden-tools-only"))) {
        savedToolbarLayout(app);
        storage.shutdown();
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--magnifier-availability-only"))) {
        magnifierUnavailableWithoutImageSources(app);
        storage.shutdown();
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--template-navigation-only"))) {
        templateInsertionAfterNavigation(app);
        storage.shutdown();
        return 0;
    }
    savedCanvasStylesSurviveReopening(app);
    canvasQuickSelectionSettings(app);
    canvasColorSamplingLifecycle(app);
    textEscapePreservesAnnotations(app);
    savedToolbarLayout(app);
    magnifierUnavailableWithoutImageSources(app);
    templateInsertionAfterNavigation(app);
    toolbarPlacement(app);
    canvasNavigation(app);
    if (app.arguments().contains(QStringLiteral("--toolbar-placement-only"))) {
        storage.shutdown();
        return 0;
    }
    canvasClickThroughButtonStyle(app);
    canvasLaserPointer(app);
    bool nativeTransparent = false;
    bool failTransition = false;
    int pointerReads = 0;
    presentation::GlobalCanvasController controller(nullptr, {[&]() {
                                                                  ++pointerReads;
                                                                  return app.primaryScreen();
                                                              },
                                                              [&](QWidget*, bool enabled) {
                                                                  if (failTransition)
                                                                      return false;
                                                                  nativeTransparent = enabled;
                                                                  return true;
                                                              }});
    int errors = 0;
    QObject::connect(&controller, &presentation::GlobalCanvasController::errorOccurred, &app,
                     [&](const QString&) { ++errors; });
    controller.activate();
    app.processEvents();
    require(controller.active() && !controller.clickThrough() && pointerReads == 1,
            "create editing canvas once");
    auto* canvas = controller.canvas();
    auto* window = controller.window();
    auto* toolbar = controller.toolbar();
    auto* palette = toolbar->palette();
    require(window->geometry() == app.primaryScreen()->geometry(), "canvas covers pointer display");
    require(canvas->canvasTool() == SnowCanvasTool::Select, "initial selection tool");
    auto* toggle = palette->findChild<adqt::widgets::AdButton*>(
        QStringLiteral("globalCanvasClickThroughButton"));
    auto* exit =
        palette->findChild<adqt::widgets::AdButton*>(QStringLiteral("globalCanvasExitButton"));
    require(toggle && exit && toggle->isVisible() && exit->isVisible(), "canvas actions visible");
    require(toggle->mapToGlobal(QPoint()).x() < exit->mapToGlobal(QPoint()).x(),
            "exit follows click-through");
    require(toggle->toolTip() == QStringLiteral("Click-through"), "unset shortcut has no hint");
    const QString escapeHint = presentation::formatShortcutListDisplayText({QStringLiteral("Esc")});
    require(exit->toolTip() == QStringLiteral("Exit (%1)").arg(escapeHint),
            "exit tooltip displays the fixed Escape shortcut");
    require(storage::GlobalShortcutSettings().setBindings(
                presentation::GlobalShortcutAction::GlobalCanvas, {QStringLiteral("Ctrl+F8")}),
            "set shortcut");
    require(toggle->toolTip().contains(presentation::formatShortcutListDisplayText(
                storage::GlobalShortcutSettings().bindings(
                    presentation::GlobalShortcutAction::GlobalCanvas))),
            "shortcut hint updates immediately");
    CanvasTranslator translator;
    app.installTranslator(&translator);
    app.processEvents();
    require(toggle->toolTip().startsWith(QStringLiteral("Translated Click-through")) &&
                exit->accessibleName() == QStringLiteral("Translated Exit") &&
                exit->toolTip() == QStringLiteral("Translated Exit (%1)").arg(escapeHint),
            "live toolbar retranslation");
    app.removeTranslator(&translator);
    app.processEvents();
    const QImage emptyCanvas = canvas->grab().toImage();
    require(emptyCanvas.pixelColor(10, 10).alpha() <= 2,
            "canvas background is transparent, not a screenshot");
    const QPoint moved = toolbar->constrainedContentPosition(QPoint(70, 90));
    toolbar->moveContentTo(moved);
    QWidget* handle = palette->dragHandle();
    require(handle != nullptr, "drawing toolbar provides a drag handle");
    // The native test exercises dragging: Windows placement reads the physical
    // cursor rather than synthetic mouse-event positions.
    palette->brushRequested();
    const double widthBefore = canvas->canvasStyleToolbarState().shapeStyle.strokeWidth;
    require(palette->stepStrokeWidth(1) &&
                canvas->canvasStyleToolbarState().shapeStyle.strokeWidth > widthBefore,
            "toolbar style edits reach the canvas");
    mouse(canvas, QEvent::MouseButtonPress, QPointF(100, 100), Qt::LeftButton, Qt::LeftButton);
    mouse(canvas, QEvent::MouseMove, QPointF(180, 140), Qt::NoButton, Qt::LeftButton);
    mouse(canvas, QEvent::MouseButtonRelease, QPointF(200, 160), Qt::LeftButton, Qt::NoButton);
    require(canvas->canvasHistoryState().canUndo, "drawing commits a stroke");
    const QPoint beforeToggle = toolbar->contentPosition();
    toggle->click();
    require(controller.clickThrough() && nativeTransparent && !canvas->interactionEnabled(),
            "button enables native click-through");
    require(toolbar->isVisible() && !toolbar->testAttribute(Qt::WA_TransparentForMouseEvents),
            "toolbar remains interactive");
    require(canvas->canvasHistoryState().canUndo, "toggle preserves annotations");
    require(canvas->grab().toImage().pixelColor(10, 10).alpha() == 0,
            "click-through removes the minimal input surface");
    controller.activate();
    require(!controller.clickThrough() && !nativeTransparent && canvas->interactionEnabled(),
            "hotkey restores drawing");
    require(pointerReads == 1 && controller.window() == window &&
                toolbar->contentPosition() == beforeToggle,
            "hotkey retains singleton, display and toolbar placement");
    failTransition = true;
    toggle->click();
    require(!controller.clickThrough() && !toggle->isChecked() && canvas->interactionEnabled() &&
                errors == 1,
            "native failure preserves state and reports error");
    failTransition = false;
    canvas->setCanvasTool(SnowCanvasTool::Select);
    require(palette->activeTool() == ScreenshotToolPalette::Tool::Select,
            "canvas keyboard tool changes synchronize toolbar selection");
    palette->undoRequested();
    require(canvas->canvasHistoryState().canRedo, "undo available");
    palette->redoRequested();
    require(canvas->canvasHistoryState().canUndo, "redo available");
    palette->rectangleFilterRequested();
    require(canvas->canvasTool() == SnowCanvasTool::RectangleFilter, "filter tool reaches canvas");
    mouse(canvas, QEvent::MouseButtonPress, QPointF(500, 300), Qt::LeftButton, Qt::LeftButton);
    mouse(canvas, QEvent::MouseMove, QPointF(600, 400), Qt::NoButton, Qt::LeftButton);
    mouse(canvas, QEvent::MouseButtonRelease, QPointF(600, 400), Qt::LeftButton, Qt::NoButton);
    const QImage filtered = canvas->grab().toImage();
    const QPoint sample = (QPointF(550, 350) * canvas->devicePixelRatioF()).toPoint();
    require(filtered.pixelColor(sample).alpha() <= 2,
            "filtering an empty area preserves transparency and does not capture desktop pixels");
    palette->setToolbarLayout(storage::ScreenshotToolbarSettings().layout(
        storage::ScreenshotToolbarLayoutKind::DrawingTools));
    require(toggle->isVisible() && exit->isVisible(), "layout rebuild retains canvas actions");
    exit->click();
    app.processEvents();
    require(!controller.active(), "exit destroys session");
    controller.activate();
    require(pointerReads == 2 && !controller.clickThrough() &&
                !controller.canvas()->canvasHistoryState().canUndo,
            "reopen creates empty editing session on current display");
    PhysicalKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(controller.canvas(), &escape);
    app.processEvents();
    require(!controller.active(), "Escape on the canvas exits the session");
    controller.activate();
    controller.activate();
    require(controller.clickThrough(), "enable click-through before toolbar Escape");
    PhysicalKeyEvent toolbarEscape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(controller.toolbar()->palette(), &toolbarEscape);
    app.processEvents();
    require(!controller.active(), "Escape on the toolbar exits a click-through session");
#ifdef Q_OS_MACOS
    for (bool clickThrough : {false, true}) {
        controller.activate();
        if (clickThrough)
            controller.activate();
        QWidget* receiver = clickThrough ? static_cast<QWidget*>(controller.toolbar()->palette())
                                         : static_cast<QWidget*>(controller.canvas());
        PhysicalKeyEvent plainW(QEvent::KeyPress, Qt::Key_W, Qt::NoModifier);
        QApplication::sendEvent(receiver, &plainW);
        PhysicalKeyEvent plainWRelease(QEvent::KeyRelease, Qt::Key_W, Qt::NoModifier);
        QApplication::sendEvent(receiver, &plainWRelease);
        require(controller.active(), "unmodified W does not close the canvas");
        // Qt maps the macOS Command key to ControlModifier.
        PhysicalKeyEvent closePress(QEvent::KeyPress, Qt::Key_W, Qt::ControlModifier);
        QApplication::sendEvent(receiver, &closePress);
        require(controller.active(), "Command+W waits for release before closing");
        PhysicalKeyEvent closeRelease(QEvent::KeyRelease, Qt::Key_W, Qt::ControlModifier);
        QApplication::sendEvent(receiver, &closeRelease);
        app.processEvents();
        require(!controller.active(),
                "Command+W exits from the canvas or the click-through toolbar");
    }
#endif
    presentation::GlobalCanvasController noDisplay(nullptr,
                                                   {[]() -> QScreen* { return nullptr; }, {}});
    noDisplay.activate();
    require(!noDisplay.active(), "missing display does not create a broken session");
    displayLifecycle();
    ScreenshotToolPalette ordinary(ScreenshotToolPalette::Options{});
    require(!ordinary.findChild<adqt::widgets::AdButton*>(QStringLiteral("globalCanvasExitButton")),
            "existing palettes unchanged");
    storage.shutdown();
    return 0;
}
