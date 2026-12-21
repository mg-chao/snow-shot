#include "snow_shot/platform/screenshotnative.h"
#include "platform/macos/capturewindowlayers_p.h"
#include "platform/macos/capturewindowanimation_p.h"
#include "presentation/pinned/pinnedwindowplatform.h"
#include "snow_shot/presentation/screenshotdisplaysession.h"
#include "snow_shot/presentation/screenshotgeometry.h"

#import <AppKit/AppKit.h>
#import <objc/runtime.h>
#include "widgets/modal.h"
#include "widgets/popover.h"
#include <QApplication>
#include <QAbstractEventDispatcher>
#include <QEventLoop>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QTimer>
#include <QEvent>
#include <QScreen>
#include <QWidget>
#include <QWindow>
#include <cstdlib>
#include <iostream>

@interface ScreenshotLevelChanges : NSObject {
  @public
    bool changed;
}
@end
@implementation ScreenshotLevelChanges
- (void)observeValueForKeyPath:(NSString*)keyPath
                      ofObject:(id)object
                        change:(NSDictionary*)change
                       context:(void*)context {
    Q_UNUSED(keyPath);
    Q_UNUSED(object);
    Q_UNUSED(context);
    changed |= [change[NSKeyValueChangeOldKey] integerValue] !=
               [change[NSKeyValueChangeNewKey] integerValue];
}
@end

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}
class OverlayFixture final : public QWidget {
  public:
    OverlayFixture()
        : QWidget(nullptr, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint) {}
    void recreateSurface() {
        destroy();
    }

  protected:
    bool event(QEvent* event) override {
        const bool handled = QWidget::event(event);
        if (event->type() == QEvent::Show)
            snow_shot::platform::configureScreenshotOverlayWindow(this);
        return handled;
    }
};
class ToolFixture final : public QWidget {
  public:
    explicit ToolFixture(QWidget* parent = nullptr)
        : QWidget(parent, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint) {
        resize(32, 32);
    }
    void recreateSurface() {
        hide();
        destroy();
    }
};

void finishNativeModalTransition() {
    // Unlike processEvents(), an event loop drives Cocoa's native modal session
    // and its deferred cleanup. Wait for its idle boundary, not a timer delay.
    QEventLoop loop;
    QObject::connect(QAbstractEventDispatcher::instance(), &QAbstractEventDispatcher::aboutToBlock,
                     &loop, &QEventLoop::quit, Qt::QueuedConnection);
    loop.exec();
}

void screenshotLayersSurviveNativeViewDetachment() {
    using namespace snow_shot::platform;
    using namespace snow_shot::platform::detail;
    struct Configuration {
        void (*configure)(QWidget*);
        CaptureLayer role;
    };
    for (const auto configuration :
         {Configuration{configureScreenshotOverlayWindow,
                        {CaptureFamily::Screenshot, kOverlayLayer}},
          Configuration{configureScreenshotToolbarWindow,
                        {CaptureFamily::Screenshot, kToolbarLayer}},
          Configuration{configureScreenshotColorPickerWindow,
                        {CaptureFamily::Screenshot, kPopupLayer}},
          Configuration{configureGlobalCanvasWindow, {CaptureFamily::GlobalCanvas, kOverlayLayer}},
          Configuration{configureScreenRecordingAreaWindow,
                        {CaptureFamily::Recording, kOverlayLayer}},
          Configuration{configureScreenRecordingToolbarWindow,
                        {CaptureFamily::Recording, kToolbarLayer}},
          Configuration{configureScreenshotRecognitionWindow,
                        {CaptureFamily::Screenshot, kRecognitionLayer}}}) {
        for (const bool configureBeforeDetachment : {false, true}) {
            @autoreleasepool {
                ToolFixture tool;
                // Exercise Qt's primary-screen fallback without depending on the
                // physical monitor layout or restoring any persisted settings.
                const QPoint outside =
                    QGuiApplication::primaryScreen()->virtualGeometry().bottomRight() +
                    QPoint(1000, 1000);
                tool.setGeometry(QRect(outside, QSize(160, 214)));
                static_cast<void>(tool.winId());
                if (configureBeforeDetachment)
                    configuration.configure(&tool);
                NSView* view = [reinterpret_cast<NSView*>(tool.internalWinId()) retain];
                NSWindow* native = [view.window retain];
                require(native != nil,
                        "the capture fixture must start with an attached native window");
                native.contentView = nil;
                require(tool.internalWinId() != 0 && view.window == nil,
                        "a detached Qt view must retain its native ID without an NSWindow");
                if (!configureBeforeDetachment)
                    configuration.configure(&tool);
                for (const auto type :
                     {QEvent::ZOrderChange, QEvent::Expose, QEvent::ParentChange}) {
                    QEvent event(type);
                    QCoreApplication::sendEvent(&tool, &event);
                }
                // Reattach without another configure call. Normal presentation
                // must recover all policy settings after skipping the detached view.
                native.contentView = view;
                tool.show();
                require(native.level == captureWindowLevel(configuration.role) &&
                            !native.hidesOnDeactivate &&
                            native.collectionBehavior ==
                                (NSWindowCollectionBehaviorCanJoinAllSpaces |
                                 NSWindowCollectionBehaviorFullScreenAuxiliary),
                        "reattached capture views must recover their complete native policy");
                if (configuration.role.family == CaptureFamily::GlobalCanvas) {
                    const NSRect frame = NSMakeRect(outside.x(), outside.y(), 320, 240);
                    require(NSEqualRects([native constrainFrameRect:frame toScreen:native.screen],
                                         frame),
                            "reattached global canvases must retain unconstrained frame geometry");
                }
                [view release];
                tool.recreateSurface();
                [native release];
                require(tool.internalWinId() == 0 && tool.windowHandle() == nullptr,
                        "retiring the fixture must release its Qt native surface");
                static_cast<void>(tool.winId());
                NSWindow* replacement = reinterpret_cast<NSView*>(tool.internalWinId()).window;
                require(replacement != nil &&
                            replacement.level == captureWindowLevel(configuration.role) &&
                            !replacement.hidesOnDeactivate,
                        "replacement native surfaces must acquire their saved role before showing");
            }
        }
    }
}

void recordingOwnsNativeGeometry() {
    ToolFixture recording;
    recording.setGeometry(200, 200, 320, 240);
    recording.winId();
    snow_shot::platform::configureScreenRecordingAreaWindow(&recording);
    for (int attempt = 0; attempt < 2; ++attempt) {
        recording.show();
        QCoreApplication::processEvents();
        NSWindow* window = reinterpret_cast<NSView*>(recording.winId()).window;
        require(!(window.styleMask & NSWindowStyleMaskResizable) && !window.movable &&
                    !window.movableByWindowBackground,
                "recording borders must reach Qt's minimum-size and edge-crossing controller");
        recording.setGeometry(220, 210, 16, 16);
        QCoreApplication::processEvents();
        require(recording.geometry() == QRect(220, 210, 16, 16),
                "disabling AppKit resizing must preserve application-controlled geometry");
        recording.recreateSurface();
    }
}

void captureInteractionSurvivesNativeUpdates(bool cocoa) {
    using namespace snow_shot::platform;
    using Configure = void (*)(QWidget*);
    const Configure configurations[]{
        configureScreenRecordingToolbarWindow,
        configureScreenshotToolbarWindow,
        [](QWidget* widget) { configureFloatingToolbarWindow(widget); },
        configureScreenshotOverlayWindow,
        configureGlobalCanvasWindow,
        configureScreenRecordingAreaWindow};
    for (auto configure : configurations) {
        ToolFixture tool;
        configure(&tool);
        tool.show();
        const QRect placement(120, 120, 160, 48);
        tool.setGeometry(placement);
        require(tool.geometry() == placement,
                "Qt must still be able to move and resize application-controlled windows");
        if (!cocoa)
            continue;
        QWindow* handle = tool.windowHandle();
        const WId identity = tool.internalWinId();
        auto verify = [&] {
            NSWindow* window = reinterpret_cast<NSView*>(identity).window;
            require(window && !(window.styleMask & NSWindowStyleMaskResizable) && !window.movable &&
                        !window.movableByWindowBackground,
                    "capture geometry ownership must survive native flag and attachment changes");
        };
        verify();
        for (const bool transparent : {true, false}) {
            setScreenshotInputTransparent(&tool, transparent);
            verify();
        }
        // Cocoa changes NSWindow class when revealing a different window type,
        // retaining the same QWindow and QNSView. No QWidget show/ID event occurs.
        NSWindow* previous = [reinterpret_cast<NSView*>(identity).window retain];
        handle->hide();
        handle->setFlags(Qt::Window | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
        handle->show();
        require(tool.internalWinId() == identity && tool.windowHandle() == handle &&
                    reinterpret_cast<NSView*>(identity).window != previous,
                "the fixture must replace NSWindow without replacing its Qt identity");
        verify();
        [previous release];
    }
    if (!cocoa)
        return;
    ToolFixture toolbar;
    configureScreenshotToolbarWindow(&toolbar);
    auto* auxiliary = snow_shot::presentation::configurePinnedAuxiliary(&toolbar);
    toolbar.show();
    toolbar.windowHandle()->setFlag(Qt::WindowDoesNotAcceptFocus, true);
    NSWindow* native = reinterpret_cast<NSView*>(toolbar.internalWinId()).window;
    using namespace snow_shot::platform::detail;
    require(!native.movable &&
                captureLayer(toolbar.windowHandle()).family == CaptureFamily::Screenshot,
            "pinned auxiliary interaction must preserve the toolbar's explicit capture role");
    delete auxiliary;
    require(!native.movable &&
                captureLayer(toolbar.windowHandle()).family == CaptureFamily::Screenshot,
            "releasing an auxiliary must preserve the toolbar's remaining policy owners");
}

void captureFamiliesFollowOwnership() {
    using namespace snow_shot::platform::detail;
    const auto pinLevel = pinnedWindowLevel();
    require(pinLevel > CGWindowLevelForKey(kCGMainMenuWindowLevelKey) &&
                pinLevel > CGWindowLevelForKey(kCGDockWindowLevelKey),
            "topmost pins must cover both the menu bar and Dock");
    require(captureWindowLevel({CaptureFamily::Pinned, 1000}) <
                CGWindowLevelForKey(kCGDraggingWindowLevelKey),
            "pins and their deepest descendants must accept native content drags");
    require(pinLevel < captureWindowLevel({CaptureFamily::Recording, kOverlayLayer}) &&
                captureWindowLevel({CaptureFamily::Recording, 1000}) <
                    captureWindowLevel({CaptureFamily::Screenshot, kOverlayLayer}),
            "native bands must preserve screenshot > recording descendants > pin");
    QWindow screenshot;
    screenshot.setProperty(kScreenshotLayer, kOverlayLayer);
    QWindow recording;
    recording.setProperty(kScreenshotLayer, kOverlayLayer);
    recording.setProperty(kCaptureFamily, static_cast<int>(CaptureFamily::Recording));
    QWindow toolbar;
    toolbar.setProperty(kScreenshotLayer, kToolbarLayer);
    toolbar.setProperty(kCaptureFamily, static_cast<int>(CaptureFamily::Recording));
    QWindow pin;
    pin.setProperty(kScreenshotLayer, kOverlayLayer);
    pin.setProperty(kCaptureFamily, static_cast<int>(CaptureFamily::Pinned));
    QWindow popup;
    QWindow nested;
    nested.setTransientParent(&popup);
    for (QWindow* owner : {&pin, &recording, &screenshot, &toolbar}) {
        popup.setTransientParent(owner);
        const auto parent = captureLayer(owner);
        const auto child = captureLayer(&popup);
        require(child.family == parent.family && child.offset() > parent.offset(),
                "pooled popups must inherit their current owner's capture family");
        require(captureLayer(&nested).offset() > child.offset(),
                "nested popups must remain above their parent");
    }
    popup.setModality(Qt::WindowModal);
    const ModalFloors floors{20, 7, 3, 11};
    require(captureLayer(&popup, floors).layer == 7,
            "recording modals must not inherit the screenshot modal floor");
    popup.setTransientParent(&screenshot);
    require(captureLayer(&popup, floors).layer == 20,
            "reparented modals must use the new family's floor");
    popup.setTransientParent(&pin);
    require(captureLayer(&popup, floors).layer == 11 &&
                captureWindowLevel(captureLayer(&nested, floors)) > pinLevel &&
                captureWindowLevel({CaptureFamily::Pinned, 1000}) <
                    captureWindowLevel({CaptureFamily::Recording, kOverlayLayer}),
            "pin modals and nested popups must share an inherited band below recording");
    popup.setTransientParent(nullptr);
    require(!captureLayer(&popup).valid() && !captureLayer(&nested).valid(),
            "detached popups must release inherited capture roles");
    require(captureLayer(&recording).offset() == -128 && captureLayer(&screenshot).offset() == 0,
            "recording must occupy the reserved band below screenshots");
    require(CaptureLayer{CaptureFamily::Recording, 1000}.offset() == -1,
            "deep recording descendants must never enter the screenshot band");
    const auto candidateLevel = CGWindowLevelForKey(kCGPopUpMenuWindowLevelKey);
    const auto textEditingOverlay =
        inputMethodSafeCaptureWindowLevel({CaptureFamily::Screenshot, kOverlayLayer});
    require(textEditingOverlay < candidateLevel &&
                textEditingOverlay > CGWindowLevelForKey(kCGMainMenuWindowLevelKey) &&
                textEditingOverlay > CGWindowLevelForKey(kCGDockWindowLevelKey),
            "inline text editing must keep the overlay above system chrome and below "
            "input-method candidates");
    require(inputMethodSafeCaptureWindowLevel({CaptureFamily::Screenshot, kToolbarLayer}) ==
                    captureWindowLevel({CaptureFamily::Screenshot, kToolbarLayer}) &&
                inputMethodSafeCaptureWindowLevel({CaptureFamily::Screenshot, kPopupLayer}) ==
                    captureWindowLevel({CaptureFamily::Screenshot, kPopupLayer}) &&
                inputMethodSafeCaptureWindowLevel({CaptureFamily::Recording, kOverlayLayer}) ==
                    captureWindowLevel({CaptureFamily::Recording, kOverlayLayer}) &&
                inputMethodSafeCaptureWindowLevel({CaptureFamily::Pinned, kOverlayLayer}) ==
                    pinnedWindowLevel(),
            "only the screenshot overlay yields its level to input-method candidates");
}

void captureFamiliesKeepNativeOrder() {
    using namespace snow_shot::platform;
    using namespace snow_shot::presentation;
    OverlayFixture screenshot;
    ToolFixture pin;
    ToolFixture pinPopup;
    ToolFixture recording;
    ToolFixture toolbar;
    ToolFixture popup;
    ToolFixture nested;
    for (QWidget* widget : {static_cast<QWidget*>(&screenshot), static_cast<QWidget*>(&pin),
                            static_cast<QWidget*>(&recording), static_cast<QWidget*>(&toolbar),
                            static_cast<QWidget*>(&popup), static_cast<QWidget*>(&nested)}) {
        widget->setGeometry(100, 100, 80, 80);
        static_cast<void>(widget->winId());
    }
    auto pinnedPlatform = createPinnedWindowPlatform(static_cast<QWidget*>(&pin));
    require(pinnedPlatform->attach(), "pin must attach to its real Cocoa policy");
    pinPopup.winId();
    pinPopup.windowHandle()->setTransientParent(pin.windowHandle());
    pinPopup.show();
    configureScreenRecordingAreaWindow(static_cast<QWidget*>(&recording));
    configureScreenRecordingToolbarWindow(static_cast<QWidget*>(&toolbar));
    toolbar.windowHandle()->setTransientParent(recording.windowHandle());
    popup.windowHandle()->setTransientParent(toolbar.windowHandle());
    nested.windowHandle()->setTransientParent(popup.windowHandle());
    auto native = [](QWidget& widget) { return reinterpret_cast<NSView*>(widget.winId()).window; };
    bool pinTopmost = true;
    auto verify = [&] {
        // Let Cocoa commit newly shown windows before querying WindowServer order.
        finishNativeModalTransition();
        require(native(pin).level < native(recording).level &&
                    native(recording).level < native(toolbar).level &&
                    native(toolbar).level < native(popup).level &&
                    native(popup).level < native(nested).level &&
                    native(nested).level < native(screenshot).level,
                "native levels must enforce screenshot > recording and its popups > pin");
        if (pinTopmost)
            require(native(pin).level > CGWindowLevelForKey(kCGMainMenuWindowLevelKey) &&
                        native(pin).level > CGWindowLevelForKey(kCGDockWindowLevelKey),
                    "raising capture windows must leave topmost pins above system chrome");
        require(native(pinPopup).level > native(pin).level &&
                    native(pinPopup).level < native(recording).level,
                "pin popups must inherit their owner's band below recording windows");
        if (!pinTopmost)
            require(native(pinPopup).level < detail::pinnedWindowLevel(),
                    "disabling pin topmost must also release its descendants' elevated levels");
        require(native(recording).level > CGWindowLevelForKey(kCGMainMenuWindowLevelKey) &&
                    native(recording).level > CGWindowLevelForKey(kCGDockWindowLevelKey),
                "recording must retain its position above system chrome");
        CFArrayRef windows =
            CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID);
        auto position = [&](NSWindow* window) {
            for (CFIndex i = 0; i < CFArrayGetCount(windows); ++i) {
                auto* info = static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(windows, i));
                int number = 0;
                CFNumberGetValue(
                    static_cast<CFNumberRef>(CFDictionaryGetValue(info, kCGWindowNumber)),
                    kCFNumberIntType, &number);
                if (number == window.windowNumber)
                    return i;
            }
            return CFIndex(-1);
        };
        require(windows != nullptr, "WindowServer must provide window ordering");
        // Showing/activating is asynchronous on Cocoa. Wait only for WindowServer
        // registration, never for the expected order: a wrong order must fail below.
        const auto allRegistered = [&] {
            for (QWidget* widget :
                 {static_cast<QWidget*>(&screenshot), static_cast<QWidget*>(&nested),
                  static_cast<QWidget*>(&popup), static_cast<QWidget*>(&toolbar),
                  static_cast<QWidget*>(&recording), static_cast<QWidget*>(&pin)}) {
                if (position(native(*widget)) < 0)
                    return false;
            }
            return true;
        };
        QElapsedTimer registrationDeadline;
        registrationDeadline.start();
        while (!allRegistered() && registrationDeadline.elapsed() < 5000) {
            QEventLoop loop;
            QTimer::singleShot(10, &loop, &QEventLoop::quit);
            loop.exec();
            CFRelease(windows);
            windows = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID);
            require(windows != nullptr, "WindowServer must provide window ordering");
        }
        CFIndex previous = -1;
        for (QWidget* widget : {static_cast<QWidget*>(&screenshot), static_cast<QWidget*>(&nested),
                                static_cast<QWidget*>(&popup), static_cast<QWidget*>(&toolbar),
                                static_cast<QWidget*>(&recording), static_cast<QWidget*>(&pin)}) {
            const CFIndex current = position(native(*widget));
            if (!(current >= 0 && current > previous))
                std::cerr << "capture ordering: level=" << native(*widget).level
                          << " position=" << current << " previous=" << previous
                          << " pinTopmost=" << pinTopmost << '\n';
            require(current >= 0 && current > previous,
                    "WindowServer must preserve the capture hierarchy after raising windows");
            previous = current;
        }
        CFRelease(windows);
    };
    for (int attempt = 0; attempt != 2; ++attempt) {
        for (QWidget* widget : {static_cast<QWidget*>(&screenshot), static_cast<QWidget*>(&nested),
                                static_cast<QWidget*>(&popup), static_cast<QWidget*>(&toolbar),
                                static_cast<QWidget*>(&recording), static_cast<QWidget*>(&pin)})
            widget->show();
        for (QWidget* widget :
             {static_cast<QWidget*>(&screenshot), static_cast<QWidget*>(&recording),
              static_cast<QWidget*>(&pin), static_cast<QWidget*>(&toolbar)}) {
            widget->raise();
            widget->activateWindow();
            verify();
        }
        for (bool topmost : {false, true}) {
            pinTopmost = topmost;
            require(pinnedPlatform->setStaysOnTop(topmost), "pin topmost toggle must succeed");
            verify();
        }
        const NSInteger recordingLevel = native(recording).level;
        native(recording).level = NSNormalWindowLevel;
        require(native(recording).level == recordingLevel,
                "Qt level resets must not break the recording band");
        popup.windowHandle()->setTransientParent(screenshot.windowHandle());
        require(native(popup).level > native(screenshot).level,
                "reparented recording popups must enter the screenshot band immediately");
        popup.windowHandle()->setTransientParent(toolbar.windowHandle());
        verify();
        {
            ToolFixture modal(static_cast<QWidget*>(&recording));
            modal.setWindowModality(Qt::WindowModal);
            modal.show();
            finishNativeModalTransition();
            require(native(modal).level > native(nested).level &&
                        native(modal).level < native(screenshot).level,
                    "recording modals must stay above recording popups and below screenshots");
            modal.hide();
            finishNativeModalTransition();
        }
        verify();
        nested.recreateSurface();
        popup.recreateSurface();
        toolbar.recreateSurface();
        recording.recreateSurface();
        static_cast<void>(recording.winId());
        static_cast<void>(toolbar.winId());
        static_cast<void>(popup.winId());
        static_cast<void>(nested.winId());
        toolbar.windowHandle()->setTransientParent(recording.windowHandle());
        popup.windowHandle()->setTransientParent(toolbar.windowHandle());
        nested.windowHandle()->setTransientParent(popup.windowHandle());
    }
}

void screenshotNativeSettingsFollowOwnership() {
    OverlayFixture overlay;
    ToolFixture ordinaryOwner;
    ToolFixture tool;
    overlay.show();
    ordinaryOwner.show();
    for (int surface = 0; surface != 2; ++surface) {
        tool.show();
        tool.windowHandle()->setTransientParent(ordinaryOwner.windowHandle());
        finishNativeModalTransition();
        NSWindow* native = reinterpret_cast<NSView*>(tool.winId()).window;
        for (int reuse = 0; reuse != 2; ++reuse) {
            const auto ordinaryBehavior = NSWindowCollectionBehaviorMoveToActiveSpace |
                                          NSWindowCollectionBehaviorFullScreenAuxiliary;
            native.level = NSFloatingWindowLevel;
            native.collectionBehavior = ordinaryBehavior;
            native.hidesOnDeactivate = YES;
            tool.windowHandle()->setTransientParent(overlay.windowHandle());
            const auto screenshotBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces |
                                            NSWindowCollectionBehaviorFullScreenAuxiliary;
            require(native.level > reinterpret_cast<NSView*>(overlay.winId()).window.level &&
                        native.collectionBehavior == screenshotBehavior &&
                        !native.hidesOnDeactivate && native.movable,
                    "capture ownership must immediately apply all screenshot native settings");
            // Repeated synchronization must not replace the saved ordinary settings.
            overlay.raise();
            tool.raise();
            tool.windowHandle()->setTransientParent(ordinaryOwner.windowHandle());
            require(native.collectionBehavior == ordinaryBehavior && native.hidesOnDeactivate,
                    "leaving capture must restore Space and deactivation settings");

            tool.windowHandle()->setTransientParent(overlay.windowHandle());
            const NSInteger screenshotLevel = native.level;
            // Qt can request different settings while capture owns the native surface.
            // Preserve those requests without allowing them to break capture stacking.
            native.level = NSNormalWindowLevel;
            native.collectionBehavior = NSWindowCollectionBehaviorDefault;
            native.hidesOnDeactivate = YES;
            require(native.level == screenshotLevel &&
                        native.collectionBehavior == screenshotBehavior &&
                        !native.hidesOnDeactivate,
                    "ordinary native requests must not override active capture settings");
            tool.windowHandle()->setTransientParent(nullptr);
            require(native.level == NSNormalWindowLevel &&
                        native.collectionBehavior == NSWindowCollectionBehaviorDefault &&
                        native.hidesOnDeactivate,
                    "detaching capture must restore the latest ordinary native requests");
            native.level = NSFloatingWindowLevel;
            native.collectionBehavior = ordinaryBehavior;
            native.hidesOnDeactivate = NO;
            require(native.level == NSFloatingWindowLevel &&
                        native.collectionBehavior == ordinaryBehavior && !native.hidesOnDeactivate,
                    "released surfaces must accept native settings without interception");
        }
        tool.recreateSurface();
    }
}

void screenshotPresentationFollowsOwnership() {
    OverlayFixture overlay;
    ToolFixture ordinaryOwner;
    ToolFixture dialog;
    dialog.setWindowFlags(Qt::Dialog | Qt::WindowTitleHint);
    overlay.show();
    ordinaryOwner.show();
    for (int surface = 0; surface != 2; ++surface) {
        dialog.show();
        dialog.windowHandle()->setTransientParent(ordinaryOwner.windowHandle());
        NSWindow* native = reinterpret_cast<NSView*>(dialog.winId()).window;
        native.animationBehavior = NSWindowAnimationBehaviorDefault;
        dialog.windowHandle()->setTransientParent(overlay.windowHandle());
        require(native.animationBehavior == NSWindowAnimationBehaviorDocumentWindow,
                "elevating a titled window must preserve the normal level's default animation");
        for (auto explicitBehavior :
             {NSWindowAnimationBehaviorNone, NSWindowAnimationBehaviorUtilityWindow}) {
            native.animationBehavior = explicitBehavior;
            overlay.raise();
            require(native.animationBehavior == explicitBehavior,
                    "capture stacking must respect explicit animation choices");
        }
        native.animationBehavior = NSWindowAnimationBehaviorDefault;
        require(native.animationBehavior == NSWindowAnimationBehaviorDocumentWindow,
                "resetting animation to default must retain presentation at the capture level");
        dialog.windowHandle()->setTransientParent(ordinaryOwner.windowHandle());
        require(native.animationBehavior == NSWindowAnimationBehaviorDefault,
                "leaving capture must restore the requested default animation policy");
        dialog.recreateSurface();
    }
}

void captureWindowAnimationPolicy() {
    using namespace snow_shot::platform::detail;
    for (auto requested :
         {NSWindowAnimationBehaviorDefault, NSWindowAnimationBehaviorNone,
          NSWindowAnimationBehaviorDocumentWindow, NSWindowAnimationBehaviorUtilityWindow,
          NSWindowAnimationBehaviorAlertPanel}) {
        for (auto fallback :
             {NSWindowAnimationBehaviorDefault, NSWindowAnimationBehaviorDocumentWindow}) {
            require(captureWindowAnimation({CaptureFamily::Screenshot, kOverlayLayer}, requested,
                                           fallback) == NSWindowAnimationBehaviorNone,
                    "screenshot overlays must suppress both default and explicit animations");
            require(captureWindowAnimation({CaptureFamily::Screenshot, kPopupLayer}, requested,
                                           fallback, true) == NSWindowAnimationBehaviorNone,
                    "screenshot magnifiers must suppress both default and explicit animations");
            for (const CaptureLayer role : {CaptureLayer{},
                                            {CaptureFamily::Screenshot, kRecognitionLayer},
                                            {CaptureFamily::Screenshot, kToolbarLayer},
                                            {CaptureFamily::Screenshot, kPopupLayer},
                                            {CaptureFamily::Recording, kOverlayLayer},
                                            {CaptureFamily::GlobalCanvas, kOverlayLayer},
                                            {CaptureFamily::Pinned, kOverlayLayer}}) {
                const auto expected =
                    requested == NSWindowAnimationBehaviorDefault ? fallback : requested;
                require(captureWindowAnimation(role, requested, fallback) == expected,
                        "other capture surfaces must retain their presentation animation policy");
            }
        }
    }
}

void screenshotOverlayDisablesNativeAnimation() {
    OverlayFixture overlay;
    overlay.resize(32, 32);
    for (int surface = 0; surface != 2; ++surface) {
        snow_shot::platform::configureScreenshotOverlayWindow(&overlay);
        NSWindow* native = reinterpret_cast<NSView*>(overlay.winId()).window;
        require(native.animationBehavior == NSWindowAnimationBehaviorNone,
                "the screenshot overlay must disable native animation before its first reveal");
        for (int reuse = 0; reuse != 2; ++reuse) {
            for (auto requested :
                 {NSWindowAnimationBehaviorDefault, NSWindowAnimationBehaviorDocumentWindow,
                  NSWindowAnimationBehaviorUtilityWindow}) {
                native.animationBehavior = requested;
                require(native.animationBehavior == NSWindowAnimationBehaviorNone,
                        "Qt native animation requests must not animate the screenshot overlay");
            }
            overlay.show();
            QCoreApplication::processEvents();
            require(native.animationBehavior == NSWindowAnimationBehaviorNone,
                    "showing a reused overlay must keep native animation disabled");
            overlay.hide();
            QCoreApplication::processEvents();
            require(native.animationBehavior == NSWindowAnimationBehaviorNone,
                    "hiding the screenshot overlay must keep native animation disabled");
            overlay.show();
            QCoreApplication::processEvents();
            require(overlay.close(), "the screenshot overlay must close successfully");
            require(native.animationBehavior == NSWindowAnimationBehaviorNone,
                    "closing the screenshot overlay must keep native animation disabled");
        }
        overlay.recreateSurface();
    }
}

void screenshotWindowsKeepTheirStackingOrder(bool cocoa) {
    OverlayFixture overlay;
    overlay.resize(64, 64);
    ToolFixture toolbar(&overlay);
    // Materialize tools before raising the overlay, as the pooled UI does.
    static_cast<void>(toolbar.winId());
    const Class toolbarClass =
        cocoa ? object_getClass(reinterpret_cast<NSView*>(toolbar.winId()).window) : Nil;
    snow_shot::platform::configureScreenshotToolbarWindow(static_cast<QWidget*>(&toolbar));
    if (cocoa)
        require(object_getClass(reinterpret_cast<NSView*>(toolbar.winId()).window) == toolbarClass,
                "stacking must preserve AppKit's native window class and observer bookkeeping");
    QWidget selectionToolbar(&overlay);
    ToolFixture selectionEditor(&selectionToolbar);
    ToolFixture recognition;
    ToolFixture popup;
    ToolFixture nestedPopup;
    ToolFixture unrelated;
    unrelated.show();
    const auto level = [](QWidget& widget) {
        return reinterpret_cast<NSView*>(widget.winId()).window.level;
    };
    const NSInteger unrelatedLevel = cocoa ? level(unrelated) : 0;
    for (int attempt = 0; attempt != 4; ++attempt) {
        overlay.show();
        selectionToolbar.show();
        toolbar.show();
        if (cocoa) {
            for (QWidget* controlled : {static_cast<QWidget*>(&overlay),
                                        static_cast<QWidget*>(static_cast<QWidget*>(&toolbar))}) {
                NSWindow* native = reinterpret_cast<NSView*>(controlled->winId()).window;
                require(!native.movable && !native.movableByWindowBackground,
                        "Qt-controlled screenshot surfaces must disable AppKit dragging");
            }
        }
        static_cast<void>(recognition.winId());
        recognition.windowHandle()->setTransientParent(overlay.windowHandle());
        recognition.show();
        selectionEditor.show();
        // AdQt popovers can have only a QWindow transient owner, with no QWidget parent.
        static_cast<void>(popup.winId());
        popup.windowHandle()->setTransientParent(toolbar.windowHandle());
        popup.show();
        static_cast<void>(nestedPopup.winId());
        nestedPopup.windowHandle()->setTransientParent(popup.windowHandle());
        nestedPopup.show();
        QCoreApplication::processEvents();
        for (int interaction = 0; interaction != 2; ++interaction) {
            overlay.raise();
            toolbar.raise();
            QCoreApplication::processEvents();
            require(selectionToolbar.isVisible(), "the child selection toolbar must stay visible");
            if (cocoa) {
                require(level(toolbar) > level(overlay),
                        "the drawing toolbar must remain above the screenshot after canvas raises");
                require(level(selectionEditor) > level(toolbar),
                        "selection editors must remain above the drawing toolbar");
                require(level(popup) > level(toolbar),
                        "transient-only tool popovers must remain above the drawing toolbar");
                require(level(nestedPopup) > level(popup),
                        "nested popovers must remain above their parent popup");
                require(level(unrelated) == unrelatedLevel,
                        "unrelated application tools must retain their original level");
            }
        }
        QWidget other;
        QWidget otherDialog(&other, Qt::Dialog);
        if (attempt == 2) {
            other.show();
            otherDialog.setWindowModality(Qt::WindowModal);
            otherDialog.show();
        }
        auto* modal = new adqt::widgets::AdModal(&overlay);
        modal->setMode(adqt::widgets::AdModal::Mode::Window);
        modal->setWindowModality(attempt < 2 ? Qt::ApplicationModal : Qt::WindowModal);
        auto* content = new QWidget;
        modal->setContentWidget(content);
        modal->open();
        finishNativeModalTransition();
        QWidget* surface = content->window();
        recognition.raise();
        toolbar.raise();
        QWidget* blocker = QApplication::activeModalWidget();
        require(
            attempt < 2 ? blocker == surface
                        : blocker && blocker->windowModality() == Qt::WindowModal &&
                              surface->windowHandle()->transientParent() == blocker->windowHandle(),
            "application modals must keep native modality; window modals must block their owner");
        if (cocoa) {
            NSWindow* nativeModal = reinterpret_cast<NSView*>(surface->winId()).window;
            require(attempt < 2 ? NSApp.modalWindow == nativeModal
                                : !nativeModal.isSheet && nativeModal.movable &&
                                      nativeModal.parentWindow == nil &&
                                      nativeModal.animationBehavior ==
                                          NSWindowAnimationBehaviorDocumentWindow,
                    "application modals must use Cocoa presentation; window modals must retain "
                    "independent movement and presentation animation");
            require(level(*surface) > level(recognition) && level(*surface) > level(toolbar) &&
                        level(*surface) > level(nestedPopup),
                    "the selection modal must cover OCR results, toolbars, and their popups");
        }
        // Popups within the modal must still appear above it.
        {
            ToolFixture modalPopup(surface);
            modalPopup.show();
            finishNativeModalTransition();
            if (cocoa)
                require(level(modalPopup) > level(*surface),
                        "modal-owned popups must remain above the modal");
        }
        ScreenshotLevelChanges* trace = nil;
        NSWindow* toolbarNative = nil;
        NSWindow* recognitionNative = nil;
        if (cocoa) {
            trace = [ScreenshotLevelChanges new];
            toolbarNative = reinterpret_cast<NSView*>(toolbar.winId()).window;
            recognitionNative = reinterpret_cast<NSView*>(recognition.winId()).window;
            [toolbarNative addObserver:trace
                            forKeyPath:@"level"
                               options:NSKeyValueObservingOptionOld | NSKeyValueObservingOptionNew
                               context:nullptr];
            [recognitionNative
                addObserver:trace
                 forKeyPath:@"level"
                    options:NSKeyValueObservingOptionOld | NSKeyValueObservingOptionNew
                    context:nullptr];
        }
        if (attempt % 2 == 0)
            modal->reject();
        else
            modal->accept();
        delete modal;
        finishNativeModalTransition();
        if (cocoa) {
            NSWindow* expectedKeyWindow = reinterpret_cast<NSView*>(overlay.winId()).window;
            QElapsedTimer activation;
            activation.start();
            while (NSApp.keyWindow != expectedKeyWindow && activation.elapsed() < 3000)
                finishNativeModalTransition();
            require(NSApp.keyWindow == expectedKeyWindow,
                    "closing a screenshot modal must return native keyboard focus to its owner");
            [toolbarNative removeObserver:trace forKeyPath:@"level"];
            [recognitionNative removeObserver:trace forKeyPath:@"level"];
            const bool changed = trace->changed;
            [trace release];
            require(!changed,
                    "modal closure must not change toolbar or OCR levels, even transiently");
        }
        require(toolbar.isVisible() && recognition.isVisible() &&
                    QApplication::activeModalWidget() == (attempt == 2 ? &otherDialog : nullptr),
                "closing selection editing preserves the screenshot tools and unrelated dialogs");
        if (cocoa) {
            require(level(toolbar) > level(overlay) && level(recognition) > level(overlay),
                    "ending Cocoa's modal session must not bury the toolbar or OCR result");
            require(reinterpret_cast<NSView*>(toolbar.winId()).window.visible &&
                        reinterpret_cast<NSView*>(recognition.winId()).window.visible,
                    "the native toolbar and OCR window must remain visible after modal cleanup");
        }
        // Reuse a transient-only tool outside and inside a screenshot session.
        // Native enforcement must stop as soon as it no longer belongs to capture.
        for (int reuse = 0; reuse != 2; ++reuse) {
            recognition.windowHandle()->setTransientParent(unrelated.windowHandle());
            if (cocoa) {
                recognitionNative.level = NSNormalWindowLevel;
                require(recognitionNative.level == NSNormalWindowLevel,
                        "a reused tool outside capture must accept ordinary native levels");
            }
            recognition.windowHandle()->setTransientParent(overlay.windowHandle());
            if (cocoa)
                require(level(recognition) > level(overlay),
                        "a reused OCR surface must reacquire screenshot stacking immediately");
        }
        recognition.hide();
        finishNativeModalTransition();
        require(!recognition.isVisible(), "stacking must not reopen intentionally hidden results");
        if (cocoa)
            require(!recognitionNative.visible,
                    "native OCR visibility must follow an explicit hide");
        recognition.recreateSurface();
        nestedPopup.recreateSurface();
        popup.recreateSurface();
        selectionEditor.recreateSurface();
        toolbar.recreateSurface();
        overlay.hide();
        overlay.recreateSurface();
    }
}
void nativeFilePanelsCoverScreenshotModals(bool cocoa) {
    OverlayFixture overlay;
    overlay.show();
    adqt::widgets::AdModal modal(&overlay);
    modal.setMode(adqt::widgets::AdModal::Mode::Window);
    modal.setWindowModality(Qt::ApplicationModal);
    auto* content = new QWidget;
    modal.setContentWidget(content);
    QWidget other;
    other.show();
    for (QWidget* owner : {static_cast<QWidget*>(&overlay), content, &other}) {
        if (owner == content) {
            modal.open();
            owner = content->window();
        }
        finishNativeModalTransition();
        for (bool directory : {false, true}) {
            QFileDialog dialog(owner);
            if (owner == &other)
                dialog.setWindowModality(Qt::WindowModal);
            dialog.setAcceptMode(directory ? QFileDialog::AcceptOpen : QFileDialog::AcceptSave);
            dialog.setFileMode(directory ? QFileDialog::Directory : QFileDialog::AnyFile);
            bool inspected = false;
            NSSavePanel* inspectedPanel = nil;
            QTimer inspect;
            QObject::connect(&inspect, &QTimer::timeout, &dialog, [&] {
                if (cocoa) {
                    NSSavePanel* panel = nil;
                    for (NSWindow* window in NSApp.windows) {
                        if (window.visible && [window isKindOfClass:[NSSavePanel class]])
                            panel = static_cast<NSSavePanel*>(window);
                    }
                    // AppKit can report a visible panel before key-window delivery
                    // applies its capture level.
                    if (!panel || !panel.keyWindow)
                        return;
                    require([panel isKindOfClass:[NSOpenPanel class]] == directory,
                            "the native fixture must use the requested save or directory panel");
                    const auto overlayLevel =
                        reinterpret_cast<NSView*>(overlay.winId()).window.level;
                    if (owner == &other)
                        require(panel.level < overlayLevel,
                                "an unrelated window's file panel must stay below capture");
                    else
                        require(panel.level >
                                        reinterpret_cast<NSView*>(owner->winId()).window.level &&
                                    panel.level > overlayLevel,
                                "native file panels must cover their screenshot owner");
                    inspected = true;
                    inspectedPanel = [panel retain];
                    [panel cancel:nil];
                } else {
                    inspected = true;
                    dialog.reject();
                }
            });
            inspect.start(0);
            QTimer::singleShot(5000, &dialog, &QDialog::reject);
            dialog.exec();
            inspect.stop();
            require(inspected, "the file dialog must be inspected before closing");
            if (cocoa) {
                require(inspectedPanel.level <
                            reinterpret_cast<NSView*>(overlay.winId()).window.level,
                        "closing a native file panel must restore its ordinary window level");
                [inspectedPanel release];
            }
        }
        modal.reject();
    }
}

void adqtPopupPreservesScreenshotLayers(bool cocoa) {
    OverlayFixture overlay;
    overlay.resize(400, 300);
    ToolFixture toolbar(&overlay);
    toolbar.resize(200, 60);
    snow_shot::platform::configureScreenshotToolbarWindow(static_cast<QWidget*>(&toolbar));
    QWidget trigger(static_cast<QWidget*>(&toolbar));
    trigger.setGeometry(40, 10, 80, 30);
    adqt::widgets::AdPopover popover(&trigger);
    popover.setSourceWidget(&trigger);
    popover.setPopupLayerMode(adqt::widgets::AdPopover::PopupLayerMode::QtTool);
    auto* content = new QWidget;
    content->setFixedSize(100, 60);
    popover.setContentWidget(content);
    overlay.show();
    toolbar.show();
    popover.show();
    QCoreApplication::processEvents();
    toolbar.raise();
    require(content->isVisible(), "the screenshot toolbar's AdQt popup must stay visible");
    if (cocoa) {
        NSWindow* popup = reinterpret_cast<NSView*>(content->window()->winId()).window;
        NSWindow* owner = reinterpret_cast<NSView*>(toolbar.winId()).window;
        require(popup.parentWindow == owner && popup.level > owner.level,
                "Cocoa popup ownership must preserve the screenshot's explicit layers");
    }
    ToolFixture recognition;
    snow_shot::platform::configureScreenshotRecognitionWindow(&recognition);
    static_cast<void>(recognition.winId());
    recognition.windowHandle()->setTransientParent(overlay.windowHandle());
    for (int attempt = 0; attempt != 2; ++attempt) {
        recognition.show();
        recognition.raise();
        recognition.activateWindow();
        QCoreApplication::processEvents();
        // A real toolbar click activates its scope before opening the popover.
        // Cocoa activation is asynchronous; a pending recognition activation
        // would otherwise dismiss the newly opened popup as ScopeDeactivated.
        toolbar.activateWindow();
        QElapsedTimer activation;
        activation.start();
        while (!toolbar.isActiveWindow() && activation.elapsed() < 3000)
            finishNativeModalTransition();
        require(toolbar.isActiveWindow(), "the toolbar must own focus before opening its popup");
        finishNativeModalTransition();
        popover.show();
        QCoreApplication::processEvents();
        recognition.raise();
        toolbar.raise();
        QCoreApplication::processEvents();
        require(content->isVisible(), "the toolbar popover must open above recognition results");
        if (cocoa) {
            NSWindow* result = reinterpret_cast<NSView*>(recognition.winId()).window;
            NSWindow* canvas = reinterpret_cast<NSView*>(overlay.winId()).window;
            NSWindow* owner = reinterpret_cast<NSView*>(toolbar.winId()).window;
            NSWindow* popup = reinterpret_cast<NSView*>(content->window()->winId()).window;
            require(result.level > canvas.level && result.level < owner.level &&
                        owner.level < popup.level,
                    "recognition results must stay below the toolbar and its open popover");
        }
        recognition.recreateSurface();
        static_cast<void>(recognition.winId());
        recognition.windowHandle()->setTransientParent(overlay.windowHandle());
    }
    popover.hide();
}

void screenshotOverlayYieldsToInputMethodCandidates() {
    using namespace snow_shot::platform;
    OverlayFixture overlay;
    overlay.resize(64, 64);
    ToolFixture toolbar(&overlay);
    configureScreenshotToolbarWindow(static_cast<QWidget*>(&toolbar));
    overlay.show();
    toolbar.show();
    QCoreApplication::processEvents();
    NSWindow* canvasWindow = reinterpret_cast<NSView*>(overlay.winId()).window;
    NSWindow* toolbarWindow = reinterpret_cast<NSView*>(toolbar.winId()).window;
    const NSInteger overlayLevel = canvasWindow.level;
    const NSInteger toolbarLevel = toolbarWindow.level;
    const NSInteger candidateLevel = CGWindowLevelForKey(kCGPopUpMenuWindowLevelKey);
    require(overlayLevel > candidateLevel,
            "the overlay must cover input-method candidates before text editing");
    setScreenshotOverlayImeTextEditing(static_cast<QWidget*>(&overlay), true);
    require(canvasWindow.level < candidateLevel &&
                canvasWindow.level > CGWindowLevelForKey(kCGMainMenuWindowLevelKey) &&
                canvasWindow.level > CGWindowLevelForKey(kCGDockWindowLevelKey),
            "an inline text edit must lower the overlay below input-method candidates");
    require(toolbarWindow.level == toolbarLevel,
            "the text-editing overlay must not lower capture tools");
    require((canvasWindow.collectionBehavior & NSWindowCollectionBehaviorCanJoinAllSpaces) != 0 &&
                (canvasWindow.collectionBehavior & NSWindowCollectionBehaviorFullScreenAuxiliary) !=
                    0,
            "a text-editing overlay must keep its Space membership");
    configureScreenshotToolbarWindow(static_cast<QWidget*>(&toolbar));
    require(canvasWindow.level < candidateLevel,
            "layer synchronization during text editing must preserve the lowered level");
    setScreenshotOverlayImeTextEditing(static_cast<QWidget*>(&overlay), false);
    require(canvasWindow.level == overlayLevel,
            "leaving text editing must restore the screenshot overlay level");
    require(toolbarWindow.level == toolbarLevel,
            "restoring the overlay must keep capture tools in their band");
    overlay.hide();
    QCoreApplication::processEvents();
}

} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    const bool cocoa = QGuiApplication::platformName() == QStringLiteral("cocoa");
    if (app.arguments().contains(QStringLiteral("--native-view-lifecycle-only"))) {
        captureFamiliesFollowOwnership();
        if (cocoa)
            screenshotLayersSurviveNativeViewDetachment();
        captureInteractionSurvivesNativeUpdates(cocoa);
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--overlay-animation-only"))) {
        captureWindowAnimationPolicy();
        if (cocoa) {
            @autoreleasepool {
                screenshotOverlayDisablesNativeAnimation();
            }
        }
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--presentation-policy-only"))) {
        if (cocoa) {
            @autoreleasepool {
                screenshotPresentationFollowsOwnership();
            }
        }
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--modal-stacking-only"))) {
        @autoreleasepool {
            screenshotWindowsKeepTheirStackingOrder(cocoa);
        }
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--native-file-panels-only"))) {
        @autoreleasepool {
            nativeFilePanelsCoverScreenshotModals(cocoa);
        }
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--recognition-stacking-only"))) {
        @autoreleasepool {
            adqtPopupPreservesScreenshotLayers(cocoa);
        }
        return 0;
    }
    for (QScreen* screen : QGuiApplication::screens()) {
        auto display = ScreenshotGeometryMapper::preCaptureDisplayModel(*screen);
        require(display.active && display.image.isNull(), "preparation must not require an image");
        require(display.logicalRect == screen->geometry(),
                "preparation must cover the full screen");
        if (cocoa) {
            require(display.nativeDisplayId != 0 &&
                        display.stableId ==
                            QStringLiteral("display:%1").arg(display.nativeDisplayId),
                    "initial selector results must have a matching native display identity");
            require(display.canvasUsesPoints && display.capturedLogicalRect == screen->geometry(),
                    "the initial canvas must use the captured frame's point coordinate space");
        }
        ScreenshotDisplaySession session;
        session.appendDisplay(display);
        ScreenshotGeometryMapper geometry;
        geometry.rebuild(session);
        const QRectF physical = display.physicalRect;
        const QRectF expected = session.displayAt(0).canvasRect;
        require(geometry.canvasRectForPhysicalRect(session, physical, display.stableId) == expected,
                "a selection received before the image must map onto the initial canvas");
        require(!expected.isEmpty(),
                "the initial selection must be visible without mouse movement");
        if (cocoa)
            require(expected.size() == QSizeF(screen->geometry().size()),
                    "initial Retina selection must not be enlarged by the backing scale");
    }
    OverlayFixture overlay;
    overlay.resize(32, 32);
    for (int attempt = 0; attempt != 2; ++attempt) {
        overlay.show();
        QCoreApplication::processEvents();
        if (cocoa) {
            NSWindow* window = reinterpret_cast<NSView*>(overlay.winId()).window;
            require(window.level > CGWindowLevelForKey(kCGMainMenuWindowLevelKey) &&
                        window.level > CGWindowLevelForKey(kCGDockWindowLevelKey),
                    "the overlay must stay above the menu bar and Dock on each reveal");
            require(!window.hidesOnDeactivate, "the overlay must remain visible when deactivated");
            require((window.collectionBehavior & NSWindowCollectionBehaviorFullScreenAuxiliary) !=
                        0,
                    "the overlay must support full-screen application spaces");
        }
        overlay.hide();
        overlay.recreateSurface();
    }
    // Native windows are autoreleased after Qt destroys their surfaces. Draining
    // the pool is essential: otherwise NSWindow/KVO teardown crashes go untested.
    @autoreleasepool {
        captureFamiliesFollowOwnership();
        captureWindowAnimationPolicy();
        captureInteractionSurvivesNativeUpdates(cocoa);
        if (cocoa) {
            screenshotLayersSurviveNativeViewDetachment();
            screenshotOverlayYieldsToInputMethodCandidates();
            recordingOwnsNativeGeometry();
            captureFamiliesKeepNativeOrder();
            screenshotNativeSettingsFollowOwnership();
            screenshotPresentationFollowsOwnership();
        }
        screenshotWindowsKeepTheirStackingOrder(cocoa);
        adqtPopupPreservesScreenshotLayers(cocoa);
        nativeFilePanelsCoverScreenshotModals(cocoa);
    }
    return 0;
}
