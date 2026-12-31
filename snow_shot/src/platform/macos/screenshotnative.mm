#include "snow_shot/platform/screenshotnative.h"
#include "screenshotwindowtarget_p.h"
#include "capturewindowlayers_p.h"
#include "capturewindowanimation_p.h"
#include "windowcursorcoordinator.h"
#include "widgets/detail/native_window_policy_mac_p.h"
#include "widgets/detail/window_surface_observer.h"
#include <QCursor>
#include <QTimer>
#include "snow_shot/platform/macos/recapturefocus.h"
#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <QuartzCore/QuartzCore.h>
#include <dlfcn.h>
#import <objc/runtime.h>
#include <algorithm>
#include <QApplication>
#include <QtGui/private/qguiapplication_p.h>
#include <QAbstractEventDispatcher>
#include <QSet>
#include <QScopedValueRollback>
#include <QThread>
#include <QEvent>
#include <QPointer>
#include <QVariant>
#include <QWindow>
#include <QWidget>
#include <qpa/qplatformwindow.h>

namespace {
struct ScreenshotNativeSettings {
    NSInteger level;
    NSWindowCollectionBehavior collectionBehavior;
    BOOL hidesOnDeactivate;
    NSWindowAnimationBehavior animationBehavior;
};
} // namespace

// Qt can rewrite native settings during show and modal cleanup. Keep its requested
// settings separate from capture's requirements, for the lifetime of this NSWindow.
// A pooled QWidget may outlive multiple native surfaces with different defaults.
@interface SnowScreenshotWindowPolicy : NSObject {
  @public
    ScreenshotNativeSettings required;
    ScreenshotNativeSettings requested;
    bool applying;
    bool unconstrainedFrame;
    bool immediatePresentation;
    bool nativePanel;
    NSWindowAnimationBehavior defaultAnimation;
    snow_shot::platform::detail::CaptureLayer captureRole;
}
@end
@implementation SnowScreenshotWindowPolicy
@end

namespace snow_shot::platform {
namespace {
using namespace detail;

char nativePolicyKey;
constexpr auto kImmediateCapturePresentation = "snowCaptureWindowImmediatePresentation";

SnowScreenshotWindowPolicy* nativePolicyState(NSWindow* window) {
    return static_cast<SnowScreenshotWindowPolicy*>(
        objc_getAssociatedObject(window, &nativePolicyKey));
}

NSWindowAnimationBehavior managedAnimation(SnowScreenshotWindowPolicy* state) {
    if (state->nativePanel)
        return state->requested.animationBehavior;
    return captureWindowAnimation(state->captureRole, state->requested.animationBehavior,
                                  state->defaultAnimation, state->immediatePresentation);
}

template <typename Value>
void installNativeSettingPolicy(Class windowClass, SEL selector,
                                Value ScreenshotNativeSettings::* setting,
                                Value (^readSetting)(NSWindow*),
                                Value (^resolveRequired)(SnowScreenshotWindowPolicy*) = nil) {
    const Method method = class_getInstanceMethod(windowClass, selector);
    const IMP originalSetter = method_getImplementation(method);
    const IMP setter = imp_implementationWithBlock(^(NSWindow* receiver, Value requested) {
      if (auto* state = nativePolicyState(receiver)) {
          if (!state->applying) {
              state->requested.*setting = requested;
              if (resolveRequired)
                  state->required.*setting = resolveRequired(state);
          }
          requested = state->required.*setting;
          if (readSetting(receiver) == requested)
              return;
      }
      reinterpret_cast<void (*)(id, SEL, Value)>(originalSetter)(receiver, selector, requested);
    });
    // Unmanaged windows forward to the original setter with the original value.
    class_replaceMethod(windowClass, selector, setter, method_getTypeEncoding(method));
}

void attachNativeWindowPolicy(NSWindow* window) {
    // Preserve the concrete Qt window class and AppKit's KVO bookkeeping. Changing
    // an existing NSWindow's isa invalidates its forwarded _windowLayerContext
    // observation and raises NSRangeException when the autorelease pool drains.
    // -class also resolves through any KVO-generated notifying subclass.
    Class windowClass = [window class];
    static QSet<Class> installedClasses;
    if (installedClasses.contains(windowClass))
        return;
    // Replace/add only on this concrete Qt class, never on its AppKit superclass.
    installNativeSettingPolicy(windowClass, @selector(setLevel:), &ScreenshotNativeSettings::level,
                               ^NSInteger(NSWindow* receiver) {
                                 return receiver.level;
                               });
    installNativeSettingPolicy(windowClass, @selector(setCollectionBehavior:),
                               &ScreenshotNativeSettings::collectionBehavior,
                               ^NSWindowCollectionBehavior(NSWindow* receiver) {
                                 return receiver.collectionBehavior;
                               });
    installNativeSettingPolicy(windowClass, @selector(setHidesOnDeactivate:),
                               &ScreenshotNativeSettings::hidesOnDeactivate,
                               ^BOOL(NSWindow* receiver) {
                                 return receiver.hidesOnDeactivate;
                               });
    installNativeSettingPolicy(
        windowClass, @selector(setAnimationBehavior:), &ScreenshotNativeSettings::animationBehavior,
        ^NSWindowAnimationBehavior(NSWindow* receiver) {
          return receiver.animationBehavior;
        },
        ^NSWindowAnimationBehavior(SnowScreenshotWindowPolicy* state) {
          return managedAnimation(state);
        });
    const SEL constrain = @selector(constrainFrameRect:toScreen:);
    const Method method = class_getInstanceMethod(windowClass, constrain);
    const IMP original = method_getImplementation(method);
    const IMP replacement =
        imp_implementationWithBlock(^NSRect(NSWindow* receiver, NSRect frame, NSScreen* screen) {
          const auto* policy = nativePolicyState(receiver);
          if (policy && policy->unconstrainedFrame)
              return frame;
          return reinterpret_cast<NSRect (*)(id, SEL, NSRect, NSScreen*)>(original)(
              receiver, constrain, frame, screen);
        });
    class_replaceMethod(windowClass, constrain, replacement, method_getTypeEncoding(method));
    installedClasses.insert(windowClass);
}

void applyNativeSettings(NSWindow* window, const ScreenshotNativeSettings& settings) {
    if (window.level != settings.level)
        window.level = settings.level;
    if (window.collectionBehavior != settings.collectionBehavior)
        window.collectionBehavior = settings.collectionBehavior;
    if (window.hidesOnDeactivate != settings.hidesOnDeactivate)
        window.hidesOnDeactivate = settings.hidesOnDeactivate;
    if (window.animationBehavior != settings.animationBehavior)
        window.animationBehavior = settings.animationBehavior;
}

void rememberNativePanelSettings(NSWindow* window, SnowScreenshotWindowPolicy* state) {
    // AppKit owns these panels and can change settings as it detaches a sheet.
    // Unlike Qt capture windows, their setters are not intercepted. Preserve
    // changes AppKit made after our override rather than restoring a stale value.
    if (window.level != state->required.level)
        state->requested.level = window.level;
    if (window.collectionBehavior != state->required.collectionBehavior)
        state->requested.collectionBehavior = window.collectionBehavior;
    if (window.hidesOnDeactivate != state->required.hidesOnDeactivate)
        state->requested.hidesOnDeactivate = window.hidesOnDeactivate;
    if (window.animationBehavior != state->required.animationBehavior)
        state->requested.animationBehavior = window.animationBehavior;
}

void applyNativeWindowPolicy(
    NSWindow* window, NSInteger level, bool enforceQtSettings = true,
    NSWindowAnimationBehavior defaultAnimation = NSWindowAnimationBehaviorDefault,
    CaptureLayer captureRole = {}, bool immediatePresentation = false) {
    if (!window)
        return;
    auto* state = nativePolicyState(window);
    if (!state) {
        state = [SnowScreenshotWindowPolicy new];
        state->nativePanel = !enforceQtSettings;
        state->requested = {window.level, window.collectionBehavior, window.hidesOnDeactivate,
                            window.animationBehavior};
        objc_setAssociatedObject(window, &nativePolicyKey, state,
                                 OBJC_ASSOCIATION_RETAIN_NONATOMIC);
        [state release];
        if (enforceQtSettings)
            attachNativeWindowPolicy(window);
    } else if (state->nativePanel) {
        rememberNativePanelSettings(window, state);
    }
    state->defaultAnimation = defaultAnimation;
    state->captureRole = captureRole;
    state->immediatePresentation = immediatePresentation;
    // Only the canvas surface owns the entire display, including the menu bar
    // and camera housing. Initialize this with the rest of the per-window policy;
    // a Qt view ID can exist while its NSWindow is temporarily detached.
    state->unconstrainedFrame = enforceQtSettings &&
                                captureRole.family == CaptureFamily::GlobalCanvas &&
                                captureRole.layer == kOverlayLayer;
    state->required = {level,
                       NSWindowCollectionBehaviorCanJoinAllSpaces |
                           NSWindowCollectionBehaviorFullScreenAuxiliary,
                       NO, managedAnimation(state)};
    const QScopedValueRollback guard(state->applying, true);
    applyNativeSettings(window, state->required);
}

void releaseNativeWindowPolicy(NSWindow* window) {
    if (auto* state = nativePolicyState(window)) {
        if (state->nativePanel)
            rememberNativePanelSettings(window, state);
        const ScreenshotNativeSettings requested = state->requested;
        // Remove enforcement before restoring all settings, including Space membership
        // and deactivation behavior. Subsequent ownership starts with a fresh snapshot.
        objc_setAssociatedObject(window, &nativePolicyKey, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
        applyNativeSettings(window, requested);
    }
}

void synchronizeScreenshotLayers();

CaptureLayer widgetCaptureLayer(QWidget* widget, const ModalFloors& floors = {}) {
    CaptureLayer result = captureLayer(widget->windowHandle(), floors);
    if (!result.valid() && widget->parentWidget()) {
        result = captureLayer(widget->parentWidget()->window()->windowHandle(), floors);
        if (result.valid())
            result.layer = std::max(kPopupLayer, result.layer + 1);
    }
    if (result.valid() && widget->windowModality() != Qt::NonModal)
        result.layer = std::max(result.layer, floors[result.index()]);
    return result;
}

CaptureLayer nativePanelOwner(NSWindow* panel, const QList<QWidget*>& widgets, int& sheetDepth) {
    sheetDepth = 1;
    CaptureLayer fallbackOwner;
    for (NSWindow* owner = panel.sheetParent ? panel.sheetParent : panel.parentWindow; owner;
         owner = owner.sheetParent ? owner.sheetParent : owner.parentWindow) {
        for (QWidget* widget : widgets) {
            if (widget->internalWinId() &&
                reinterpret_cast<NSView*>(widget->internalWinId()).window == owner)
                return widgetCaptureLayer(widget);
        }
        // A native file panel can have a Qt modal owner without a native parent.
        // Keep walking to resolve nested sheets from the current capture floor,
        // independently of NSApp.windows iteration order and previous levels.
        if (auto* state = nativePolicyState(owner); state && state->nativePanel)
            fallbackOwner = state->captureRole;
        ++sheetDepth;
    }
    return fallbackOwner;
}

void applyScreenshotLayer(QWidget* widget, const ModalFloors& floors) {
    if (!widget || !widget->isWindow() || !widget->internalWinId())
        return;
    QWindow* handle = widget->windowHandle();
    if (!handle)
        return;
    // Observe ordinary surfaces too: a visible pooled tool can enter capture by
    // changing only its transient owner, without another show or expose event.
    if (!handle->property("snowScreenshotStackingObserved").toBool()) {
        handle->setProperty("snowScreenshotStackingObserved", true);
        QObject::connect(handle, &QWindow::transientParentChanged, handle,
                         &synchronizeScreenshotLayers);
        new adqt::widgets::detail::WindowSurfaceObserver(widget, synchronizeScreenshotLayers,
                                                         handle);
    }
    const CaptureLayer role = widgetCaptureLayer(widget, floors);
    NSWindow* window = reinterpret_cast<NSView*>(widget->internalWinId()).window;
    // AppKit can detach the view while Qt creates or replaces its native window.
    // WinIdChange and the next show/expose apply the role once it is attached.
    if (!window)
        return;
    if (!role.valid()) {
        releaseNativeWindowPolicy(window);
        return;
    }
    const NSInteger level = captureWindowLevel(role);
    // AppKit's default nonmodal animation is inferred from the native level:
    // elevating an otherwise ordinary titled window changes it from DocumentWindow
    // to None. Preserve presentation while changing stacking, without overriding
    // explicit animation choices or native sheet/application-modal presentation.
    const auto defaultAnimation =
        handle->modality() == Qt::NonModal && (window.styleMask & NSWindowStyleMaskTitled)
            ? NSWindowAnimationBehaviorDocumentWindow
            : NSWindowAnimationBehaviorDefault;
    applyNativeWindowPolicy(window, level, true, defaultAnimation, role,
                            widget->property(kImmediateCapturePresentation).toBool());
}

void synchronizeScreenshotLayers() {
    static bool synchronizing = false;
    if (synchronizing)
        return;
    const QScopedValueRollback guard(synchronizing, true);
    const auto windows = QApplication::topLevelWidgets();
    // Restore explicit roles before resolving transient descendants. QWidget
    // retains its role when a pooled QWindow/native surface is recreated.
    for (QWidget* widget : windows) {
        const QVariant role = widget->property(kScreenshotLayer);
        if (role.isValid() && widget->windowHandle()) {
            widget->windowHandle()->setProperty(kScreenshotLayer, role);
            widget->windowHandle()->setProperty(kCaptureFamily, widget->property(kCaptureFamily));
        }
    }
    // A selection modal and an OCR result can be siblings of the same overlay.
    // Transient depth alone cannot order them. Put modals above every visible
    // non-modal screenshot surface, regardless of its popup nesting depth.
    ModalFloors modalFloors;
    modalFloors.fill(kPopupLayer);
    for (QWidget* widget : windows) {
        if (!widget->isVisible())
            continue;
        QWindow* handle = widget->windowHandle();
        bool belongsToModal = false;
        for (QWindow* owner = handle; owner; owner = owner->transientParent())
            belongsToModal |= owner->modality() != Qt::NonModal;
        const CaptureLayer role = widgetCaptureLayer(widget);
        if (!belongsToModal && role.valid())
            modalFloors[role.index()] = std::max(modalFloors[role.index()], role.layer + 1);
    }
    std::array<NSInteger, static_cast<std::size_t>(CaptureFamily::Count)> panelLevels{};
    ModalFloors panelFloors{};
    for (QWidget* widget : windows) {
        applyScreenshotLayer(widget, modalFloors);
        if (widget->isVisible() && widget->internalWinId()) {
            NSWindow* native = reinterpret_cast<NSView*>(widget->internalWinId()).window;
            const CaptureLayer role = widgetCaptureLayer(widget, modalFloors);
            if (role.valid() && nativePolicyState(native)) {
                panelFloors[role.index()] = std::max(panelFloors[role.index()], role.layer + 1);
                auto& level = panelLevels[role.index()];
                level = std::max(level, native.level + 1);
                if (role.family != CaptureFamily::Screenshot)
                    level = std::min(
                        level, NSInteger(captureWindowLevel({role.family, kCaptureBandSize - 1})));
            }
        }
    }
    // File panels, print sheets, and sharing child windows have no Qt transient parent.
    // Keep native descendants in the same capture family above its tools and Qt modals.
    // Leave AppKit classes intact; lifecycle notifications reapply the policy.
    for (NSWindow* window in NSApp.windows) {
        if ([window conformsToProtocol:@protocol(SnowCaptureContentWindow)])
            continue;
        auto* state = nativePolicyState(window);
        if (state && !state->nativePanel)
            continue;
        const bool filePanel = [window isKindOfClass:[NSSavePanel class]];
        if (!filePanel && !window.sheetParent && !window.parentWindow && !state)
            continue;
        int sheetDepth = 1;
        CaptureLayer owner = nativePanelOwner(window, windows, sheetDepth);
        // A sheet inherits its native owner's level. A detached file panel can
        // still have a QFileDialog owner even if Qt omitted a Tool transient parent.
        const bool detachedFilePanel = filePanel && !window.sheetParent && !window.parentWindow;
        QWindow* qtModal = QGuiApplication::modalWindow();
        if (detachedFilePanel) {
            QWidget* modal = QApplication::activeModalWidget();
            const auto modalOwner =
                modal ? widgetCaptureLayer(modal, modalFloors) : captureLayer(qtModal, modalFloors);
            if (modalOwner.valid()) {
                owner = modalOwner;
                sheetDepth = 1;
            }
        }
        const auto panelRole = nativePanelLayer(owner, panelFloors, sheetDepth);
        const bool globalPanel =
            detachedFilePanel && (!qtModal || qtModal->modality() == Qt::ApplicationModal);
        const NSInteger panelLevel = panelRole.valid() ? captureWindowLevel(panelRole)
                                     : globalPanel
                                         ? *std::max_element(panelLevels.begin(), panelLevels.end())
                                         : 0;
        if (panelLevel && window.visible)
            applyNativeWindowPolicy(window, panelLevel, false, NSWindowAnimationBehaviorDefault,
                                    owner);
        else
            releaseNativeWindowPolicy(window);
    }
}

void restoreScreenshotOverlayFirstResponder(NSWindow* window) {
    const auto* policy = nativePolicyState(window);
    if (!policy || policy->nativePanel || policy->captureRole.family != CaptureFamily::Screenshot ||
        policy->captureRole.layer != kOverlayLayer || !window.keyWindow || !window.visible ||
        window.firstResponder != window)
        return;

    // With separate Spaces, AppKit can make a deferred overlay key after Qt activated the
    // pointer display. WA_ShowWithoutActivating can leave that panel as its own first responder,
    // so Qt misses the key-window change. Restore only the view, without reordering windows.
    NSView* view = window.contentView;
    QWidget* overlay = QWidget::find(reinterpret_cast<WId>(view));
    if (!overlay || !overlay->isVisible() || !overlay->windowHandle() ||
        !view.acceptsFirstResponder ||
        QGuiApplicationPrivate::instance()->isWindowBlocked(overlay->windowHandle()))
        return;
    [window makeFirstResponder:view];
}

class ScreenshotStackingPolicy final : public QObject {
  public:
    explicit ScreenshotStackingPolicy(QObject* parent) : QObject(parent) {
        // Cocoa ends Qt's native modal sessions after the dialog's finished/hide
        // callbacks. Restore the owner only once that cleanup has reached idle.
        connect(QAbstractEventDispatcher::instance(), &QAbstractEventDispatcher::aboutToBlock, this,
                [this] {
                    if (!m_focusOwner)
                        return;
                    QWindow* owner = m_focusOwner;
                    m_focusOwner.clear();
                    if (!owner->isVisible() || !captureLayer(owner).valid())
                        return;
                    if (QGuiApplicationPrivate::instance()->isWindowBlocked(owner))
                        return;
                    owner->requestActivate();
                });
        NSNotificationCenter* center = NSNotificationCenter.defaultCenter;
        m_windowBecameKey = [center addObserverForName:NSWindowDidBecomeKeyNotification
                                                object:nil
                                                 queue:nil
                                            usingBlock:^(NSNotification* notification) {
                                              NSWindow* window =
                                                  static_cast<NSWindow*>(notification.object);
                                              // Native panels bypass Qt show/expose events,
                                              // including in exec().
                                              if ([window isKindOfClass:[NSSavePanel class]] ||
                                                  window.sheetParent || window.parentWindow)
                                                  synchronizeScreenshotLayers();
                                              restoreScreenshotOverlayFirstResponder(window);
                                            }];
        m_panelClosed = [center
            addObserverForName:NSWindowWillCloseNotification
                        object:nil
                         queue:nil
                    usingBlock:^(NSNotification* notification) {
                      NSWindow* window = static_cast<NSWindow*>(notification.object);
                      if (auto* state = nativePolicyState(window); state && state->nativePanel)
                          releaseNativeWindowPolicy(window);
                    }];
        for (NSNotificationName name :
             {NSWindowWillBeginSheetNotification, NSWindowDidEndSheetNotification}) {
            id observer =
                [center addObserverForName:name
                                    object:nil
                                     queue:nil
                                usingBlock:^(NSNotification*) {
                                  // Both notifications originate from the owner. Resolve
                                  // the sheet after AppKit finishes attaching/detaching it.
                                  QMetaObject::invokeMethod(this, &synchronizeScreenshotLayers,
                                                            Qt::QueuedConnection);
                                }];
            m_sheetObservers.append(observer);
        }
    }

    ~ScreenshotStackingPolicy() override {
        [NSNotificationCenter.defaultCenter removeObserver:m_windowBecameKey];
        [NSNotificationCenter.defaultCenter removeObserver:m_panelClosed];
        for (id observer : m_sheetObservers)
            [NSNotificationCenter.defaultCenter removeObserver:observer];
        for (NSWindow* window in NSApp.windows)
            if (auto* state = nativePolicyState(window); state && state->nativePanel)
                releaseNativeWindowPolicy(window);
    }

  protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        // ShowToParent runs after QWidget's native show, which can reset the level.
        // WinIdChange covers hidden replacement surfaces; Expose also covers
        // QWindow-driven reveals and views reattached to an existing NSWindow.
        if (event->type() == QEvent::HideToParent) {
            auto* widget = qobject_cast<QWidget*>(watched);
            if (widget && widget->isWindow() && widget->windowModality() != Qt::NonModal) {
                QWindow* handle = widget->windowHandle();
                QWindow* owner = handle ? handle->transientParent() : nullptr;
                if (owner && captureLayer(owner).valid())
                    m_focusOwner = owner;
            }
        }
        if (event->type() == QEvent::ShowToParent || event->type() == QEvent::ZOrderChange ||
            event->type() == QEvent::HideToParent || event->type() == QEvent::ParentChange ||
            event->type() == QEvent::Expose || event->type() == QEvent::WinIdChange ||
            event->type() == QEvent::ApplicationActivate) {
            synchronizeScreenshotLayers();
        }
        return false;
    }

  private:
    QPointer<QWindow> m_focusOwner;
    id m_windowBecameKey = nil;
    id m_panelClosed = nil;
    QList<id> m_sheetObservers;
};

void registerScreenshotLayer(QWidget* widget, int layer,
                             CaptureFamily family = CaptureFamily::Screenshot,
                             bool immediatePresentation = false) {
    if (!widget || QGuiApplication::platformName() != QStringLiteral("cocoa"))
        return;
    static QPointer<ScreenshotStackingPolicy> policy;
    if (!policy) {
        policy = new ScreenshotStackingPolicy(qApp);
        qApp->installEventFilter(policy);
    }
    widget->setProperty(kScreenshotLayer, layer);
    widget->setProperty(kCaptureFamily, static_cast<int>(family));
    widget->setProperty(kImmediateCapturePresentation, immediatePresentation);
    // An already-created tool must not force its owner's canvas siblings native.
    if (!widget->internalWinId())
        static_cast<void>(widget->winId());
    // A toolbar or popup may have been materialized before the overlay was shown.
    synchronizeScreenshotLayers();
}

// AppKit's native drag loop can move a Qt-controlled window twice at a display
// boundary. Its resize zones also intercept edge and corner input on frameless tools.
class ControlledWindowGeometry final : public QObject {
  public:
    explicit ControlledWindowGeometry(QWidget* widget)
        : QObject(widget), m_widget(widget),
          m_observer(widget, [this] { apply(); }, this, [this] { m_policy.reset(); }) {}

    void apply() {
        if (!m_widget->internalWinId())
            return;
        NSWindow* window = reinterpret_cast<NSView*>(m_widget->internalWinId()).window;
        adqt::widgets::detail::NativeWindowConstraints constraints;
        constraints.excludedStyleMask = NSWindowStyleMaskResizable;
        constraints.movable = false;
        constraints.movableByWindowBackground = false;
        m_policy.apply(window, constraints);
    }

  private:
    QWidget* m_widget;
    adqt::widgets::detail::MacNativeWindowPolicy m_policy;
    adqt::widgets::detail::WindowSurfaceObserver m_observer;
};

// Scrolling passes mouse input through while retaining keyboard shortcuts. Qt's
// WindowTransparentForInput also disables Cocoa key delivery and first-responder
// eligibility, so constrain only the native mouse setting. The shared policy
// keeps it enforced when Qt reapplies window flags during tracking/presentation.
class ScreenshotInputTransparency final : public QObject {
  public:
    explicit ScreenshotInputTransparency(QWidget* widget)
        : QObject(widget), m_widget(widget),
          m_observer(widget, [this] { synchronize(); }, this, [this] { m_policy.reset(); }) {
        widget->installEventFilter(this);
    }
    void setTransparent(bool transparent) {
        m_transparent = transparent;
        synchronize();
    }

  protected:
    bool eventFilter(QObject*, QEvent* event) override {
        switch (event->type()) {
        case QEvent::Hide:
            m_policy.reset();
            break;
        default:
            break;
        }
        return false;
    }

  private:
    NSWindow* nativeWindow() const {
        if (!m_widget || !m_widget->internalWinId() ||
            QGuiApplication::platformName() != QStringLiteral("cocoa"))
            return nil;
        return reinterpret_cast<NSView*>(m_widget->internalWinId()).window;
    }

    void synchronize() {
        if (m_synchronizing)
            return;
        QScopedValueRollback synchronizing(m_synchronizing, true);
        if (!m_transparent || !m_widget->isVisible()) {
            m_policy.reset();
            return;
        }
        adqt::widgets::detail::NativeWindowConstraints constraints;
        constraints.ignoresMouseEvents = true;
        m_policy.apply(nativeWindow(), constraints);
    }

    QPointer<QWidget> m_widget;
    bool m_transparent = false;
    bool m_synchronizing = false;
    adqt::widgets::detail::MacNativeWindowPolicy m_policy;
    adqt::widgets::detail::WindowSurfaceObserver m_observer;
};

detail::WindowTarget windowTarget(pid_t owner, const QPoint* point) {
    CFArrayRef windows = CGWindowListCopyWindowInfo(
        kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID);
    const auto result = point ? detail::scrollWindowTarget(
                                    windows, NSProcessInfo.processInfo.processIdentifier, *point)
                              : detail::focusedWindowTarget(windows, owner);
    if (windows)
        CFRelease(windows);
    return result;
}

void clearLayerPresentation(CALayer* layer) {
    if (layer == nil)
        return;
    layer.contents = nil;
    for (CALayer* child in layer.sublayers)
        clearLayerPresentation(child);
}
} // namespace
void detail::setPinnedWindowLayer(QWidget* widget, bool enabled) {
    if (!widget || QGuiApplication::platformName() != QStringLiteral("cocoa"))
        return;
    if (enabled) {
        registerScreenshotLayer(widget, kOverlayLayer, CaptureFamily::Pinned);
    } else {
        widget->setProperty(kScreenshotLayer, {});
        widget->setProperty(kCaptureFamily, {});
        if (QWindow* handle = widget->windowHandle()) {
            handle->setProperty(kScreenshotLayer, {});
            handle->setProperty(kCaptureFamily, {});
        }
        synchronizeScreenshotLayers();
        // Cocoa bakes the transient owner's native level into a child's Qt
        // flags when it is shown. Changing only the owner's native level does
        // not make Qt recompute that inherited value. After releasing capture
        // levels, reapply descendant flags in owner-first order.
        QList<QWindow*> owners{widget->windowHandle()};
        const auto windows = QGuiApplication::topLevelWindows();
        for (qsizetype i = 0; i < owners.size(); ++i) {
            for (QWindow* child : windows) {
                if (!owners[i] || child->transientParent() != owners[i] ||
                    child->property(kScreenshotLayer).isValid())
                    continue;
                if (child->handle())
                    child->handle()->setWindowFlags(child->flags());
                owners.append(child);
            }
        }
    }
}

void detail::releaseNativeWindowLayer(NSWindow* window) {
    releaseNativeWindowPolicy(window);
}

void configureControlledWindowGeometry(QWidget* widget) {
    if (!widget || QGuiApplication::platformName() != QStringLiteral("cocoa"))
        return;
    for (QObject* child : widget->children()) {
        if (auto* policy = dynamic_cast<ControlledWindowGeometry*>(child)) {
            policy->apply();
            return;
        }
    }
    auto* policy = new ControlledWindowGeometry(widget);
    policy->apply();
}

void configureGlobalCanvasWindow(QWidget* widget) {
    macos::configureWindowCursorUpdates(widget);
    registerScreenshotLayer(widget, kOverlayLayer, CaptureFamily::GlobalCanvas);
    configureControlledWindowGeometry(widget);
}

void configureScreenshotOverlayWindow(QWidget* widget) {
    macos::configureWindowCursorUpdates(widget);
    registerScreenshotLayer(widget, kOverlayLayer);
    configureControlledWindowGeometry(widget);
}

void flushScreenshotPresentationTransactions(const QWidget& widget) {
    if (qApp == nullptr || QThread::currentThread() != qApp->thread() ||
        QGuiApplication::platformName() != QStringLiteral("cocoa") || !widget.isWindow() ||
        widget.internalWinId() == 0) {
        return;
    }

    @autoreleasepool {
        [CATransaction flush];
    }
}

void retireScreenshotWindowPresentation(QWidget* widget) {
    if (widget == nullptr || qApp == nullptr || QThread::currentThread() != qApp->thread() ||
        QGuiApplication::platformName() != QStringLiteral("cocoa") || !widget->isWindow() ||
        widget->internalWinId() == 0) {
        return;
    }

    @autoreleasepool {
        NSView* view = reinterpret_cast<NSView*>(widget->internalWinId());
        NSWindow* window = view.window;
        if (window == nil)
            return;

        // AppKit can retain a closed window as its previous keyboard owner. If
        // it is ordered out while still presenting the screenshot, WindowServer
        // retains a desktop-sized frame even after Qt destroys its backing store.
        // Commit empty layer contents while the native window is still visible;
        // clearing after orderOut, or deferring the commit, preserves that frame.
        CALayer* frameLayer = window.contentView.superview.layer;
        [CATransaction begin];
        [CATransaction setDisableActions:YES];
        clearLayerPresentation(view.layer);
        if (frameLayer != view.layer)
            clearLayerPresentation(frameLayer);
        [CATransaction commit];
        // Empty model-layer contents do not prove the render tree is empty:
        // a previous clear can still be waiting in the implicit transaction.
        // Flush even when this call did not change any layer properties.
        [CATransaction flush];
    }
}

void configureScreenshotColorPickerWindow(QWidget* widget) {
    registerScreenshotLayer(widget, kPopupLayer, CaptureFamily::Screenshot, true);
}

void configureRadialMenuWindow(QWidget* widget) {
    macos::configureWindowCursorUpdates(widget);
    configureControlledWindowGeometry(widget);
    registerScreenshotLayer(widget, kPopupLayer, CaptureFamily::Screenshot, true);
}

void configureScreenRecordingAreaWindow(QWidget* widget) {
    macos::configureWindowCursorUpdates(widget);
    // The recording controller owns minimum extents and edge crossing. AppKit's
    // resize loop would consume border presses before that controller sees them.
    configureControlledWindowGeometry(widget);
    registerScreenshotLayer(widget, kOverlayLayer, CaptureFamily::Recording);
}

void configureScreenRecordingToolbarWindow(QWidget* widget) {
    macos::configureWindowCursorUpdates(widget);
    configureControlledWindowGeometry(widget);
    registerScreenshotLayer(widget, kToolbarLayer, CaptureFamily::Recording);
}

void configureScreenRecordingRenderWindow(QWidget* widget) {
    // A background export has no transient owner to inherit the recording window level from.
    registerScreenshotLayer(widget, kPopupLayer, CaptureFamily::Recording);
}

void configureScreenshotRecognitionWindow(QWidget* widget) {
    macos::configureWindowCursorUpdates(widget);
    registerScreenshotLayer(widget, kRecognitionLayer);
}

bool stackScreenshotWindowBelow(QWidget* widget, QWidget* sibling) {
    if (QGuiApplication::platformName() != QStringLiteral("cocoa") || !widget || !sibling ||
        widget == sibling || !widget->isWindow() || !sibling->isWindow() || !widget->isVisible() ||
        !sibling->isVisible() || !widget->internalWinId() || !sibling->internalWinId())
        return false;
    NSWindow* native = reinterpret_cast<NSView*>(widget->internalWinId()).window;
    NSWindow* above = reinterpret_cast<NSView*>(sibling->internalWinId()).window;
    if (!native || !above || !native.visible || !above.visible)
        return false;
    if (native.level != above.level)
        return native.level < above.level;
    // QWidget::raise() activates the process in Qt Cocoa. Native relative ordering preserves
    // the existing owner, window level, key window, and application activation state.
    [native orderWindow:NSWindowBelow relativeTo:above.windowNumber];
    return true;
}

void setScreenshotInputTransparent(QWidget* widget, bool transparent) {
    if (!widget)
        return;
    ScreenshotInputTransparency* policy = nullptr;
    for (QObject* child : widget->children()) {
        if ((policy = dynamic_cast<ScreenshotInputTransparency*>(child)))
            break;
    }
    if (!policy && transparent)
        policy = new ScreenshotInputTransparency(widget);
    if (policy)
        policy->setTransparent(transparent);
}

void configureScreenshotToolbarWindow(QWidget* widget) {
    macos::configureWindowCursorUpdates(widget);
    configureControlledWindowGeometry(widget);
    registerScreenshotLayer(widget, kToolbarLayer);
}

void configureFloatingToolbarWindow(QWidget* widget, bool captureActive) {
    macos::configureWindowCursorUpdates(widget);
    configureControlledWindowGeometry(widget);
    registerScreenshotLayer(widget, kToolbarLayer,
                            captureActive ? CaptureFamily::Screenshot
                                          : CaptureFamily::DesktopToolbar);
}

quint32 screenshotDisplayAtCursor(QPointF* cursor) {
    CGEventRef event = CGEventCreate(nullptr);
    if (!event)
        return 0;
    const CGPoint point = CGEventGetLocation(event);
    CFRelease(event);
    if (cursor)
        *cursor = QPointF(point.x, point.y);
    return screenshotDisplayAtPoint(QPointF(point.x, point.y));
}

quint32 screenshotDisplayAtPoint(QPointF point) {
    CGDirectDisplayID display = 0;
    uint32_t count = 0;
    return CGGetDisplaysWithPoint(CGPointMake(point.x(), point.y()), 1, &display, &count) ==
                       kCGErrorSuccess &&
                   count
               ? display
               : 0;
}
quint32 screenshotFocusedWindow() {
    const pid_t pid = NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier;
    return pid > 0 ? windowTarget(pid, nullptr).id : 0;
}
QRectF screenshotFocusedWindowBounds() {
    const pid_t pid = NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier;
    const auto target = pid > 0 ? windowTarget(pid, nullptr) : detail::WindowTarget{};
    return target.id ? QRectF(target.bounds.origin.x, target.bounds.origin.y,
                              target.bounds.size.width, target.bounds.size.height)
                     : QRectF{};
}
bool screenshotScrollPermission() {
    return AXIsProcessTrusted();
}
ScrollInputResult sendScreenshotScroll(const QRect& selection, const QPoint& delta) {
    if (selection.isEmpty() || delta.isNull())
        return {ScrollInputResult::Status::InvalidRequest, 0};
    if (!screenshotScrollPermission())
        return {ScrollInputResult::Status::PostFailed, 1};
    const QPoint center = selection.center();
    const detail::WindowTarget target = windowTarget(0, &center);
    if (!target.id)
        return {ScrollInputResult::Status::TargetNotFound, 0};

    CGEventRef event =
        CGEventCreateScrollWheelEvent(nullptr, kCGScrollEventUnitPixel, 2, delta.y(), -delta.x());
    if (!event)
        return {ScrollInputResult::Status::PostFailed, 0};
    NSEvent* associated = [NSEvent mouseEventWithType:NSEventTypeMouseMoved
                                             location:NSZeroPoint
                                        modifierFlags:0
                                            timestamp:NSProcessInfo.processInfo.systemUptime
                                         windowNumber:target.id
                                              context:nil
                                          eventNumber:0
                                           clickCount:0
                                             pressure:0];
    CGEventRef routed = associated.CGEvent ? CGEventCreateCopy(associated.CGEvent) : nullptr;
    if (!routed) {
        CFRelease(event);
        return {ScrollInputResult::Status::PostFailed, 0};
    }
    CGEventSetType(routed, kCGEventScrollWheel);
    for (const auto field : {kCGScrollWheelEventDeltaAxis1, kCGScrollWheelEventDeltaAxis2,
                             kCGScrollWheelEventPointDeltaAxis1, kCGScrollWheelEventPointDeltaAxis2,
                             kCGScrollWheelEventIsContinuous})
        CGEventSetIntegerValueField(routed, field, CGEventGetIntegerValueField(event, field));
    for (const auto field :
         {kCGScrollWheelEventFixedPtDeltaAxis1, kCGScrollWheelEventFixedPtDeltaAxis2})
        CGEventSetDoubleValueField(routed, field, CGEventGetDoubleValueField(event, field));
    // Posting directly to a PID bypasses WindowServer's coordinate conversion.
    // CoreGraphics exports this bridge but omits it from the public SDK. Resolve
    // it at runtime: if unavailable, fail without warping the user's pointer.
    using SetWindowLocation = void (*)(CGEventRef, CGPoint);
    static const auto setWindowLocation =
        reinterpret_cast<SetWindowLocation>(dlsym(RTLD_DEFAULT, "CGEventSetWindowLocation"));
    if (!setWindowLocation) {
        CFRelease(routed);
        CFRelease(event);
        return {ScrollInputResult::Status::PostFailed, 0};
    }
    CGEventSetLocation(routed, CGPointMake(center.x(), center.y()));
    setWindowLocation(routed, CGPointMake(center.x() - target.bounds.origin.x,
                                          center.y() - target.bounds.origin.y));
    CGEventPostToPid(target.pid, routed);
    CFRelease(routed);
    CFRelease(event);
    return {ScrollInputResult::Status::Posted, 0};
}
} // namespace snow_shot::platform

namespace snow_shot::platform::macos {
namespace {
struct RecaptureNativeState {
    struct Surface {
        NSWindow* native;
        BOOL ignoredMouse;
        QPointer<QWindow> qtWindow;
        bool transparentForInput;
    };
    QVector<Surface> surfaces;
    QVector<CGWindowID> excludedWindowIds;
    NSWindow* localTarget = nil;
    AXUIElementRef application = nullptr;
    AXUIElementRef targetWindow = nullptr;
    NSRunningApplication* targetApp = nil;
    CGWindowID targetId = 0;
    bool desktop = false;
    CFMachPortRef mouseTap = nullptr;
    CFRunLoopSourceRef mouseSource = nullptr;
    bool mouseDelivered = false;

    ~RecaptureNativeState() {
        for (const auto& surface : surfaces)
            [surface.native release];
        if (targetWindow)
            CFRelease(targetWindow);
        if (application)
            CFRelease(application);
        [targetApp release];
        [localTarget release];
    }

    detail::WindowTarget targetAt(CGPoint location) const {
        const NSPoint point =
            NSMakePoint(location.x, NSMaxY(NSScreen.screens.firstObject.frame) - location.y);
        const CGWindowID hit = detail::recaptureWindowAtPoint(
            {excludedWindowIds.constData(), static_cast<size_t>(excludedWindowIds.size())},
            [point](CGWindowID below) {
                return static_cast<CGWindowID>([NSWindow windowNumberAtPoint:point
                                                 belowWindowWithWindowNumber:below]);
            });
        if (!hit)
            return {};
        CFArrayRef windows = CGWindowListCopyWindowInfo(
            kCGWindowListOptionIncludingWindow | kCGWindowListExcludeDesktopElements, hit);
        const auto target = detail::recaptureWindowTarget(windows, hit);
        if (windows)
            CFRelease(windows);
        return target;
    }

    bool begin(const QVector<QWidget*>& windows) {
        // Use the same exact surfaces for input transparency and hit-test exclusions.
        // Retain them before any activation can recreate a Qt native surface.
        for (QWidget* widget : windows) {
            NSWindow* native = reinterpret_cast<NSView*>(widget->winId()).window;
            if (!native)
                return false;
            QWindow* handle = widget->windowHandle();
            surfaces.push_back({[native retain],
                                native.ignoresMouseEvents,
                                handle,
                                handle->flags().testFlag(Qt::WindowTransparentForInput)});
            excludedWindowIds.push_back(static_cast<CGWindowID>(native.windowNumber));
        }
        CGEventRef position = CGEventCreate(nullptr);
        if (!position)
            return false;
        const CGPoint location = CGEventGetLocation(position);
        CFRelease(position);
        const auto target = targetAt(location);
        targetId = target.id;
        desktop = !target.id;
        if (!desktop) {
            targetApp =
                [[NSRunningApplication runningApplicationWithProcessIdentifier:target.pid] retain];
            if (!targetApp)
                return false;
            if (target.pid == NSProcessInfo.processInfo.processIdentifier) {
                localTarget = [[NSApp windowWithWindowNumber:target.id] retain];
                if (!localTarget || !localTarget.visible || localTarget.ignoresMouseEvents)
                    return false;
            } else if (!resolveExternalTarget(location, target.pid)) {
                return false;
            }
        }
        for (const auto& surface : surfaces) {
            // Native transparency alone leaves Qt's enter/leave and cursor
            // tracking active, allowing a delayed overlay event to reset the
            // cursor of another window in the same process.
            surface.qtWindow->setFlag(Qt::WindowTransparentForInput, true);
            surface.native.ignoresMouseEvents = YES;
        }
        if (desktop)
            return true;
        if (localTarget) {
            // AX hit testing in our own process can see the overlay instead of
            // the selected window. Native identity avoids that ambiguity entirely.
            [NSApp activate];
            [localTarget makeKeyAndOrderFront:nil];
            return true;
        }
        // Activate only the window under the pointer. Activation alone can choose
        // another window belonging to the same application.
        const auto raiseError = AXUIElementPerformAction(targetWindow, kAXRaiseAction);
        const auto focusError =
            AXUIElementSetAttributeValue(application, kAXFocusedWindowAttribute, targetWindow);
        if (raiseError != kAXErrorSuccess || focusError != kAXErrorSuccess)
            return false;
        [NSApp yieldActivationToApplication:targetApp];
        return [targetApp activateWithOptions:0];
    }

    bool resolveExternalTarget(CGPoint location, pid_t pid) {
        if (!AXIsProcessTrusted())
            return false;
        application = AXUIElementCreateApplication(pid);
        AXUIElementSetMessagingTimeout(application, 0.25F);
        AXUIElementRef element = nullptr;
        if (AXUIElementCopyElementAtPosition(application, static_cast<float>(location.x),
                                             static_cast<float>(location.y),
                                             &element) != kAXErrorSuccess)
            return false;
        CFTypeRef window = nullptr;
        const auto error = AXUIElementCopyAttributeValue(element, kAXWindowAttribute, &window);
        if (error == kAXErrorSuccess && window) {
            targetWindow = static_cast<AXUIElementRef>(window);
        } else {
            CFTypeRef role = nullptr;
            if (AXUIElementCopyAttributeValue(element, kAXRoleAttribute, &role) ==
                    kAXErrorSuccess &&
                role && CFEqual(role, kAXWindowRole))
                targetWindow = static_cast<AXUIElementRef>(CFRetain(element));
            if (role)
                CFRelease(role);
        }
        CFRelease(element);
        return targetWindow != nullptr;
    }

    bool ready() const {
        if (desktop)
            return true;
        if (!targetApp.active)
            return false;
        if (localTarget)
            return localTarget.visible &&
                   (!localTarget.canBecomeKeyWindow || localTarget.keyWindow);
        CFTypeRef focused = nullptr;
        const bool ready = AXUIElementCopyAttributeValue(application, kAXFocusedWindowAttribute,
                                                         &focused) == kAXErrorSuccess &&
                           focused && CFEqual(focused, targetWindow);
        if (focused)
            CFRelease(focused);
        return ready;
    }

    bool refreshCursor() {
        if (!desktop && !localTarget) {
            mouseTap = CGEventTapCreateForPid(
                targetApp.processIdentifier, kCGTailAppendEventTap, kCGEventTapOptionListenOnly,
                CGEventMaskBit(kCGEventMouseMoved),
                [](CGEventTapProxy, CGEventType type, CGEventRef event,
                   void* context) -> CGEventRef {
                    auto* state = static_cast<RecaptureNativeState*>(context);
                    if (type == kCGEventMouseMoved &&
                        CGEventGetIntegerValueField(event, kCGEventSourceUserData) ==
                            reinterpret_cast<intptr_t>(state))
                        state->mouseDelivered = true;
                    return event;
                },
                this);
            if (!mouseTap)
                return false;
            mouseSource = CFMachPortCreateRunLoopSource(kCFAllocatorDefault, mouseTap, 0);
            if (!mouseSource)
                return false;
            CFRunLoopAddSource(CFRunLoopGetMain(), mouseSource, kCFRunLoopCommonModes);
        }
        // A stationary pointer will otherwise keep the overlay's last cursor.
        // No click, drag, or pointer warp is needed to update native cursor rects.
        CGEventRef position = CGEventCreate(nullptr);
        if (!position)
            return false;
        const CGPoint location = CGEventGetLocation(position);
        CFRelease(position);
        // Revalidate with the same exclusions and stacking policy used at begin.
        // Do not replay a stale pointer position if the user moved during activation.
        if (targetAt(location).id != targetId)
            return false;
        if (localTarget) {
            // The hit was revalidated above, so dispatch to that exact native
            // window. A posted stationary move can be coalesced into enter/exit
            // tracking events and has no reliable local delivery acknowledgement.
            [localTarget
                sendEvent:[NSEvent mouseEventWithType:NSEventTypeMouseMoved
                                             location:localTarget.mouseLocationOutsideOfEventStream
                                        modifierFlags:NSEvent.modifierFlags
                                            timestamp:NSProcessInfo.processInfo.systemUptime
                                         windowNumber:localTarget.windowNumber
                                              context:nil
                                          eventNumber:0
                                           clickCount:0
                                             pressure:0]];
            mouseDelivered = true;
            return true;
        }
        CGEventRef move =
            CGEventCreateMouseEvent(nullptr, kCGEventMouseMoved, location, kCGMouseButtonLeft);
        if (!move)
            return false;
        CGEventSetIntegerValueField(move, kCGEventSourceUserData, reinterpret_cast<intptr_t>(this));
        CGEventPost(kCGSessionEventTap, move);
        CFRelease(move);
        return true;
    }

    bool cursorReady() const {
        if (desktop)
            return true;
        // Local dispatch completed synchronously before this poll. For a foreign app,
        // the synchronous focus query also crosses its main thread after the tap
        // observes routing, before the asynchronous ScreenCaptureKit request.
        if (!mouseDelivered || !ready())
            return false;
        if (localTarget) {
            // With a stationary pointer, AppKit can keep the target's tracking
            // area entered across the temporary overlay focus. Qt then retains
            // the right per-view cursor, but no cursorUpdate restores it globally.
            // Ask the actual responder to apply its cursor after mouse dispatch.
            const NSPoint location = localTarget.mouseLocationOutsideOfEventStream;
            NSView* content = localTarget.contentView;
            NSView* hit = [content hitTest:[content.superview convertPoint:location fromView:nil]];
            [hit cursorUpdate:[NSEvent enterExitEventWithType:NSEventTypeCursorUpdate
                                                     location:location
                                                modifierFlags:NSEvent.modifierFlags
                                                    timestamp:NSProcessInfo.processInfo.systemUptime
                                                 windowNumber:localTarget.windowNumber
                                                      context:nil
                                                  eventNumber:0
                                               trackingNumber:0
                                                     userData:nullptr]];
        }
        return true;
    }

    void restore() {
        if (mouseSource) {
            CFRunLoopRemoveSource(CFRunLoopGetMain(), mouseSource, kCFRunLoopCommonModes);
            CFRelease(mouseSource);
            mouseSource = nullptr;
        }
        if (mouseTap) {
            CFMachPortInvalidate(mouseTap);
            CFRelease(mouseTap);
            mouseTap = nullptr;
        }
        for (const auto& surface : surfaces) {
            // Do not apply saved Qt flags to a replacement native surface.
            if (surface.qtWindow && surface.qtWindow->handle() &&
                reinterpret_cast<NSView*>(surface.qtWindow->winId()).window == surface.native)
                surface.qtWindow->setFlag(Qt::WindowTransparentForInput,
                                          surface.transparentForInput);
            surface.native.ignoresMouseEvents = surface.ignoredMouse;
        }
    }
};
} // namespace

std::unique_ptr<RecaptureFocus> createRecaptureFocus(const QVector<QWidget*>& windows) {
    auto state = std::make_shared<RecaptureNativeState>();
    QVector<QPointer<QWidget>> guarded;
    for (QWidget* window : windows)
        guarded.push_back(window);
    return std::make_unique<RecaptureFocus>(RecaptureFocus::Backend{
        [state, guarded] {
            QVector<QWidget*> live;
            for (const auto& window : guarded) {
                if (!window || !window->isVisible())
                    return false;
                live.push_back(window);
            }
            return state->begin(live);
        },
        [state] { return state->ready(); }, [state] { return state->refreshCursor(); },
        [state] { state->restore(); }, [state] { return state->cursorReady(); }});
}
} // namespace snow_shot::platform::macos
