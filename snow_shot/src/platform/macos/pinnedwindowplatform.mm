#include "../../presentation/pinned/pinnedwindowplatform.h"
#include "capturewindowlayers_p.h"
#include "windowcursorcoordinator.h"
#include "widgets/detail/native_window_policy_mac_p.h"
#include "widgets/detail/window_surface_observer.h"

#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>
#import <CoreVideo/CVPixelBuffer.h>
#import <IOSurface/IOSurface.h>
#import <QuartzCore/QuartzCore.h>
#include <QBackingStore>
#include <QBitmap>
#include <QGuiApplication>
#include <QHash>
#include <QPaintEvent>
#include <QScopeGuard>
#include <QScopedValueRollback>
#include <QThread>
#include <QVarLengthArray>
#include <QWindow>
#include <QtMath>
#include <qpa/qplatformbackingstore.h>
#include <qpa/qplatformwindow_p.h>
#include <algorithm>
#include <cmath>

namespace snow_shot::presentation {
namespace {
qreal desktopTop() {
    return NSMaxY(NSScreen.screens.firstObject.frame);
}
NSRect cocoaRect(const QRectF& rect) {
    return NSMakeRect(rect.x(), desktopTop() - rect.y() - rect.height(), rect.width(),
                      rect.height());
}
QRectF desktopRect(NSRect rect) {
    return {rect.origin.x, desktopTop() - NSMaxY(rect), rect.size.width, rect.size.height};
}

bool hasPinnedLayer(QWidget* widget) {
    using namespace snow_shot::platform::detail;
    return widget && widget->property(kScreenshotLayer).isValid() &&
           widget->property(kCaptureFamily).toInt() == static_cast<int>(CaptureFamily::Pinned);
}

QRegion nontransparentRegion(const QImage& image, const QRegion& dirty, qreal scale) {
    if (!image.hasAlphaChannel())
        return dirty;

    const QImage pixels = image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    if (pixels.isNull())
        return dirty;
    const auto* data = reinterpret_cast<const QRgb*>(pixels.constBits());
    const qsizetype stride = pixels.bytesPerLine() / qsizetype(sizeof(QRgb));
    QRegion region;
    for (const QRect& rect : dirty) {
        QImage mask(rect.size(), QImage::Format_MonoLSB);
        if (mask.isNull()) {
            region += rect;
            continue;
        }
        mask.setColor(0, QColor(Qt::color0).rgb());
        mask.setColor(1, QColor(Qt::color1).rgb());
        mask.fill(0);
        // Each logical pixel is interactive if any of its backing pixels is painted.
        // Calculate the intervals once and stop reading a cell at its first nonzero alpha.
        QVarLengthArray<int> columns(rect.width() + 1);
        for (int x = 0; x <= rect.width(); ++x)
            columns[x] = std::min(pixels.width(), qCeil((rect.x() + x) * scale));
        for (int y = 0; y < rect.height(); ++y) {
            const int top = std::min(pixels.height(), qCeil((rect.y() + y) * scale));
            const int bottom = std::min(pixels.height(), qCeil((rect.y() + y + 1) * scale));
            auto* maskRow = mask.scanLine(y);
            for (int x = 0; x < rect.width(); ++x) {
                bool painted = false;
                for (int py = top; py < bottom && !painted; ++py) {
                    const auto* row = data + py * stride;
                    for (int px = columns[x]; px < columns[x + 1] && !painted; ++px)
                        painted = qAlpha(row[px]) != 0;
                }
                if (painted)
                    maskRow[x / 8] |= 1 << (x % 8);
            }
        }
        region += QRegion(QBitmap::fromImage(std::move(mask))).translated(rect.topLeft());
    }
    return region;
}

bool readDisplayedPixels(QWindow& window, auto&& read) {
    auto* cocoa = window.nativeInterface<QNativeInterface::Private::QCocoaWindow>();
    CALayer* layer = cocoa ? cocoa->contentLayer() : nil;
    id contents = layer.contents;
    if (!contents || CFGetTypeID(reinterpret_cast<CFTypeRef>(contents)) != IOSurfaceGetTypeID())
        return false;

    auto surface = reinterpret_cast<IOSurfaceRef>(contents);
    if (IOSurfaceGetPixelFormat(surface) != kCVPixelFormatType_32BGRA ||
        IOSurfaceLock(surface, kIOSurfaceLockReadOnly, nullptr) != kIOReturnSuccess)
        return false;
    const auto unlock =
        qScopeGuard([surface] { IOSurfaceUnlock(surface, kIOSurfaceLockReadOnly, nullptr); });
    // Use the front buffer that Qt just presented. The backing-store snapshot copies the
    // entire raster, even when only a small paint region is needed.
    const QImage image(static_cast<const uchar*>(IOSurfaceGetBaseAddress(surface)),
                       static_cast<int>(IOSurfaceGetWidth(surface)),
                       static_cast<int>(IOSurfaceGetHeight(surface)),
                       static_cast<qsizetype>(IOSurfaceGetBytesPerRow(surface)),
                       QImage::Format_ARGB32_Premultiplied);
    if (image.isNull())
        return false;
    read(image);
    return true;
}

class CocoaPinnedPaintObserver final : public QObject {
  public:
    explicit CocoaPinnedPaintObserver(QObject* parent) : QObject(parent) {}

    void add(QWidget* window, std::function<void(const QRegion&, bool)> changed) {
        if (m_windows.isEmpty())
            qApp->installEventFilter(this);
        m_windows.insert(window, std::move(changed));
    }

    void remove(QWidget* window) {
        m_windows.remove(window);
        if (m_windows.isEmpty() && qApp)
            qApp->removeEventFilter(this);
    }

  protected:
    bool eventFilter(QObject* target, QEvent* event) override {
        const bool paint = event->type() == QEvent::Paint;
        if (!paint && event->type() != QEvent::Move)
            return false;
        auto* widget = qobject_cast<QWidget*>(target);
        if (!widget)
            return false;
        auto* window = widget->window();
        auto changed = m_windows.constFind(window);
        if (changed == m_windows.cend() || (!paint && widget == window))
            return false;

        const QPoint origin = widget->mapTo(window, QPoint());
        if (paint) {
            (*changed)(static_cast<QPaintEvent*>(event)->region().translated(origin), true);
        } else {
            // Qt can blit a moved opaque child without a paint at its destination.
            const auto* move = static_cast<QMoveEvent*>(event);
            const QPoint previous = origin + move->oldPos() - move->pos();
            (*changed)(QRegion(QRect(origin, widget->size())) + QRect(previous, widget->size()),
                       false);
        }
        return false;
    }

  private:
    QHash<QWidget*, std::function<void(const QRegion&, bool)>> m_windows;
};

CocoaPinnedPaintObserver* pinnedPaintObserver() {
    static QPointer<CocoaPinnedPaintObserver> observer;
    if (!observer)
        observer = new CocoaPinnedPaintObserver(qApp);
    return observer;
}

class CocoaPinnedWakeNotifications final : public QObject {
  public:
    explicit CocoaPinnedWakeNotifications(QObject* parent) : QObject(parent) {
        // NSWorkspace retains internal power notifiers after removing subscriptions on some
        // macOS releases. Share one subscription across native surfaces for the app's lifetime.
        m_observer = [[NSWorkspace.sharedWorkspace.notificationCenter
            addObserverForName:NSWorkspaceDidWakeNotification
                        object:nil
                         queue:nil
                    usingBlock:^(NSNotification*) {
                      const auto platforms = m_platforms;
                      for (const auto& platform : platforms) {
                          if (platform && m_platforms.contains(platform)) {
                              const auto changed = platform->environmentChanged;
                              if (changed)
                                  changed(false);
                          }
                      }
                    }] retain];
    }

    ~CocoaPinnedWakeNotifications() override {
        [NSWorkspace.sharedWorkspace.notificationCenter removeObserver:m_observer];
        [m_observer release];
    }

    void add(PinnedWindowPlatform* platform) {
        if (!m_platforms.contains(platform))
            m_platforms.append(platform);
    }

    void remove(PinnedWindowPlatform* platform) {
        m_platforms.removeAll(platform);
    }

  private:
    id m_observer = nil;
    QList<QPointer<PinnedWindowPlatform>> m_platforms;
};

CocoaPinnedWakeNotifications* pinnedWakeNotifications() {
    static QPointer<CocoaPinnedWakeNotifications> notifications;
    if (!notifications)
        notifications = new CocoaPinnedWakeNotifications(qApp);
    return notifications;
}

class CocoaPinnedWindowPlatform final : public PinnedWindowPlatform {
  public:
    CocoaPinnedWindowPlatform(QWidget* window, Role role) : PinnedWindowPlatform(window, role) {
        if (role == Role::Image)
            snow_shot::platform::macos::configureWindowCursorUpdates(window);
        m_nativeObserver = std::make_unique<adqt::widgets::detail::WindowSurfaceObserver>(
            window, [this] { static_cast<void>(attach()); }, this);
    }
    ~CocoaPinnedWindowPlatform() override {
        if (m_paintObserver)
            m_paintObserver->remove(m_window);
        m_nativeObserver.reset();
        detach();
    }
    bool attach() override {
        if (m_detaching || !m_window || !m_window->internalWinId() ||
            QThread::currentThread() != qApp->thread())
            return false;
        if (m_attaching)
            return m_native != nil;
        const QScopedValueRollback attaching(m_attaching, true);
        observeNativeSurface();
        NSView* view = reinterpret_cast<NSView*>(m_window->internalWinId());
        NSWindow* window = view.window;
        if (!window)
            return false;
        if (window != m_native) {
            detach();
            m_native = [window retain];
            m_inputOverridden = false;
            m_inputMaskSize = {};
            m_observers = [[NSMutableArray alloc] init];
            for (NSNotificationName name in @[
                     NSWindowDidChangeScreenNotification,
                     NSWindowDidChangeBackingPropertiesNotification
                 ]) {
                id token = [NSNotificationCenter.defaultCenter
                    addObserverForName:name
                                object:window
                                 queue:nil
                            usingBlock:^(NSNotification*) {
                              if (!m_applying && environmentChanged)
                                  environmentChanged(false);
                            }];
                [m_observers addObject:token];
            }
            m_wakeNotifications = pinnedWakeNotifications();
            for (NSNotificationName name in @[
                     NSWindowDidBecomeKeyNotification, NSWindowDidChangeOcclusionStateNotification
                 ]) {
                id token = [NSNotificationCenter.defaultCenter
                    addObserverForName:name
                                object:window
                                 queue:nil
                            usingBlock:^(NSNotification* note) {
                              if ([note.name isEqualToString:NSWindowDidBecomeKeyNotification] &&
                                  stackingActivated)
                                  stackingActivated();
                              if (stackingChanged)
                                  stackingChanged();
                            }];
                [m_observers addObject:token];
            }
            id activated = [NSNotificationCenter.defaultCenter
                addObserverForName:NSApplicationDidBecomeActiveNotification
                            object:NSApp
                             queue:nil
                        usingBlock:^(NSNotification*) {
                          if (stackingChanged)
                              stackingChanged();
                        }];
            [m_observers addObject:activated];
            m_wakeNotifications->add(this);
        }
        adqt::widgets::detail::NativeWindowConstraints constraints;
        const bool pinnedLayer = hasPinnedLayer(m_window);
        const bool otherLayer =
            m_window->property(snow_shot::platform::detail::kScreenshotLayer).isValid() &&
            !pinnedLayer;
        if (m_role == Role::Image) {
            // The shared pin controller owns proportional edge resizing and background
            // dragging. Qt leaves these native policies enabled on its frameless NSPanel,
            // so AppKit consumes the pointer gesture before the controller can begin and
            // the controller subsequently restores AppKit's untracked geometry change.
            constexpr NSWindowStyleMask nativeChrome =
                NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable;
            constraints.excludedStyleMask = nativeChrome;
            constraints.movable = false;
            constraints.movableByWindowBackground = false;
            constraints.hasShadow = false;
        }
        if (!m_staysOnTop && !otherLayer)
            constraints.level = NSNormalWindowLevel;
        constraints.requiredCollectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces |
                                                 NSWindowCollectionBehaviorFullScreenAuxiliary;
        constraints.excludedCollectionBehavior = NSWindowCollectionBehaviorMoveToActiveSpace |
                                                 NSWindowCollectionBehaviorFullScreenPrimary |
                                                 NSWindowCollectionBehaviorFullScreenNone;
        constraints.hidesOnDeactivate = false;
        // Normal pins leave temporary Qt input ownership (for example recapture)
        // intact. Click-through pins require pass-through until explicitly exited.
        if (m_transparent) {
            constraints.ignoresMouseEvents = true;
            m_inputOverridden = true;
        }
        // Release the old level owner before applying its replacement. Otherwise
        // capture's unchanged-level fast path can bypass the normal-level setter.
        if (pinnedLayer && !m_staysOnTop)
            snow_shot::platform::detail::setPinnedWindowLayer(m_window, false);
        m_interactionPolicy.apply(window, constraints);
        if (!pinnedLayer && !otherLayer && m_staysOnTop)
            snow_shot::platform::detail::setPinnedWindowLayer(m_window, true);
        return true;
    }
    void detach() override {
        if (m_detaching)
            return;
        m_detaching = true;
        for (id observer in m_observers)
            [NSNotificationCenter.defaultCenter removeObserver:observer];
        [m_observers release];
        m_observers = nil;
        if (m_wakeNotifications) {
            m_wakeNotifications->remove(this);
            m_wakeNotifications.clear();
        }
        if (NSWindow* native = m_native) {
            // Changing the style mask may synchronously tear down Qt's platform
            // surface. Clear our attachment first so that notification cannot
            // recursively restore a partially updated NSWindow.
            m_native = nil;
            if (hasPinnedLayer(m_window))
                snow_shot::platform::detail::setPinnedWindowLayer(m_window, false);
            NSView* view = m_window && m_window->internalWinId()
                               ? reinterpret_cast<NSView*>(m_window->internalWinId())
                               : nil;
            if (view.window != native)
                snow_shot::platform::detail::releaseNativeWindowLayer(native);
            m_interactionPolicy.reset();
            [native release];
        }
        m_detaching = false;
    }
    std::optional<PinnedPlacement> applyPlacement(const PinnedPlacement& placement, QScreen* screen,
                                                  GeometryUpdate) override {
        if (!m_window || !screen || !placement.isValid() ||
            placement.units != storage::PinnedGeometryUnits::LogicalPixels)
            return std::nullopt;
        NSScreen* nativeScreen = nil;
        for (NSScreen* candidate in NSScreen.screens) {
            if (desktopRect(candidate.frame) == QRectF(screen->geometry())) {
                nativeScreen = candidate;
                break;
            }
        }
        if (!nativeScreen)
            return std::nullopt;
        const QScopedValueRollback<bool> applying(m_applying, true);
        if (m_window->screen() != screen)
            m_window->setScreen(screen);
        NSView* view = reinterpret_cast<NSView*>(m_window->internalWinId());
        if ((!m_native || view.window != m_native) && !attach())
            return std::nullopt;
        // QWidget owns an integer logical frame. Quantize the pointer-derived
        // origin once, then apply Cocoa's level-aware frame constraints (topmost
        // pins may overlap system chrome) before committing through Qt. A second, fractional
        // NSWindow write makes Qt and AppKit disagree about the frame and can cancel an otherwise
        // valid drag.
        const QRect logicalFrame = pinnedWindowRect(placement, *screen);
        const NSRect frame = m_preservePlacementOrigin
                                 ? cocoaRect(logicalFrame)
                                 : [m_native constrainFrameRect:cocoaRect(logicalFrame)
                                                       toScreen:nativeScreen];
        const QRect target(desktopRect(frame).topLeft().toPoint(), placement.windowSize);
        m_window->setGeometry(target);
        // QWidget defers native geometry changes while hidden. Pin creation and
        // pooled shells must commit their frame before show() and before native
        // verification; QWindow applies it immediately through the same Qt path.
        if (!m_window->isVisible())
            m_window->windowHandle()->setGeometry(target);
        const auto actual = this->placement();
        // Backing-display changes must not alter the logical frame.
        if (!actual || actual->windowSize != placement.windowSize)
            return std::nullopt;
        const auto origin = desktopRect(m_native.frame).topLeft();
        if (std::abs(origin.x() - target.x()) >= 0.01 || std::abs(origin.y() - target.y()) >= 0.01)
            return std::nullopt;
        return actual;
    }
    std::optional<PinnedPlacement> placement() const override {
        if (!m_native || !m_window || !m_window->screen())
            return std::nullopt;
        QScreen* screen = m_window->screen();
        const QRectF nativeScreen = desktopRect(m_native.screen.frame);
        for (QScreen* candidate : QGuiApplication::screens()) {
            if (QRectF(candidate->geometry()) == nativeScreen) {
                screen = candidate;
                break;
            }
        }
        const QRectF rect = desktopRect(m_native.frame);

        return PinnedPlacement{screen->name(), screen->serialNumber(),
                               rect.topLeft() - QPointF(screen->geometry().topLeft()),
                               QSize(qRound(rect.width()), qRound(rect.height()))};
    }
    bool setInputTransparent(bool transparent) override {
        const bool previous = m_transparent;
        m_transparent = transparent;
        if (attach()) {
            if (!transparent && m_native.ignoresMouseEvents) {
                m_native.ignoresMouseEvents = NO;
                m_inputOverridden = true;
            }
            if (!transparent && m_transparentPixelInput)
                m_window->update();
            if (m_native.ignoresMouseEvents == transparent) {
                if (previous != transparent)
                    snow_shot::platform::macos::notifyWindowInputChanged();
                return true;
            }
        }
        m_transparent = previous;
        return false;
    }
    void setTransparentPixelInput(bool enabled) override {
        if (m_transparentPixelInput == enabled)
            return;
        m_transparentPixelInput = enabled;
        if (enabled) {
            m_paintObserver = pinnedPaintObserver();
            m_paintObserver->add(m_window, [this](const QRegion& region, bool paint) {
                m_inputDirty += region;
                if (paint && !m_inputRefreshPending) {
                    m_inputRefreshPending = true;
                    // Expose and resize can flush without a QWidget UpdateRequest.
                    QMetaObject::invokeMethod(
                        this,
                        [this] {
                            m_inputRefreshPending = false;
                            updateTransparentPixelInput();
                        },
                        Qt::QueuedConnection);
                }
            });
            m_window->update();
        } else {
            if (m_paintObserver)
                m_paintObserver->remove(m_window);
            m_paintObserver.clear();
            m_inputMask = {};
            m_inputDirty = {};
            m_inputMaskSize = {};
            if (m_surface)
                m_surface->setMask({});
        }
    }
    void updateTransparentPixelInput() override {
        if (!m_transparentPixelInput || m_transparent || !m_surface || !m_window ||
            !m_window->isVisible() || isMinimized())
            return;
        if (m_inputOverridden) {
            if (!m_resetInputPending) {
                m_resetInputPending = true;
                QMetaObject::invokeMethod(
                    this, [this] { resetShapedInput(); }, Qt::QueuedConnection);
            }
            return;
        }

        const QSize size = m_window->size();
        const qreal scale = m_window->devicePixelRatioF();
        const QRect bounds(QPoint(), size);
        const bool rebuild = m_inputMaskSize != size || m_inputMaskScale != scale;
        const QRegion dirty = rebuild ? QRegion(bounds) : m_inputDirty.intersected(bounds);
        if (dirty.isEmpty())
            return;
        QRegion updated;
        const auto read = [&](const QImage& image) {
            updated =
                updateCocoaPinnedInputMask(rebuild ? QRegion() : m_inputMask, image, dirty, scale);
        };
        if (!readDisplayedPixels(*m_surface, read)) {
            auto* backingStore = m_window->backingStore();
            if (!backingStore || !backingStore->handle())
                return;
            const auto image = backingStore->handle()->toImage();
            if (image.isNull())
                return;
            read(image);
        }
        m_inputMask = std::move(updated);
        m_inputDirty = {};
        m_inputMaskSize = size;
        m_inputMaskScale = scale;

        // An empty QWindow mask removes the shape. An off-window region keeps a fully
        // transparent pin click-through even when its border is hidden.
        const QRegion region = m_inputMask.isEmpty() ? QRegion(QRect(-1, -1, 1, 1)) : m_inputMask;
        if (rebuild || m_surface->mask() != region)
            m_surface->setMask(region);
    }
    bool setStaysOnTop(bool staysOnTop) override {
        m_staysOnTop = staysOnTop;
        if (!attach())
            return false;
        if (stackingChanged)
            stackingChanged();
        return m_native.level == (staysOnTop ? snow_shot::platform::detail::pinnedWindowLevel()
                                             : NSNormalWindowLevel);
    }
    bool activate() override {
        if (m_transparent || !attach())
            return false;
        [NSApp activate];
        m_window->activateWindow();
        if (QWindow* handle = m_window->windowHandle())
            handle->requestActivate();
        [m_native makeKeyAndOrderFront:nil];
        // Activation is asynchronous on macOS 14+. Report whether the request
        // can receive focus; key-window notifications remain the focus authority.
        return m_native.canBecomeKeyWindow;
    }
    std::optional<QPointF> pointerPosition() const override {
        CGEventRef event = CGEventCreate(nullptr);
        if (!event)
            return std::nullopt;
        const CGPoint position = CGEventGetLocation(event);
        CFRelease(event);
        return QPointF(position.x, position.y);
    }
    bool usesControlledInteraction() const override {
        return true;
    }

  private:
    void resetShapedInput() {
        m_resetInputPending = false;
        if (!m_inputOverridden || !m_transparentPixelInput || m_transparent || !m_surface ||
            !m_window || !m_window->isVisible() || isMinimized())
            return;
        // AppKit has no public setter for automatic hit testing once the whole-window
        // ignoresMouseEvents override has been used. Recreate only the native surface.
        QWindow* surface = m_surface;
        surface->destroy();
        surface->show();
        if (attach())
            m_window->update();
    }

    NSWindow* m_native = nil;
    NSMutableArray* m_observers = nil;
    QPointer<CocoaPinnedWakeNotifications> m_wakeNotifications;
    QPointer<CocoaPinnedPaintObserver> m_paintObserver;
    adqt::widgets::detail::MacNativeWindowPolicy m_interactionPolicy;
    std::unique_ptr<adqt::widgets::detail::WindowSurfaceObserver> m_nativeObserver;
    QRegion m_inputMask;
    QRegion m_inputDirty;
    QSize m_inputMaskSize;
    qreal m_inputMaskScale = 0;
    bool m_applying = false;
    bool m_detaching = false;
    bool m_attaching = false;
    bool m_staysOnTop = true;
    bool m_transparentPixelInput = false;
    bool m_inputOverridden = false;
    bool m_resetInputPending = false;
    bool m_inputRefreshPending = false;
};
} // namespace
QRegion updateCocoaPinnedInputMask(const QRegion& previous, const QImage& image,
                                   const QRegion& dirty, qreal scale) {
    const auto painted = nontransparentRegion(image, dirty, scale);
    // Equivalent coverage can have a different rectangle decomposition after a partial paint.
    if (previous.intersected(dirty).xored(painted).isEmpty())
        return previous;
    return (previous - dirty) + painted;
}

QRect cocoaPinnedUsableGeometry(const QScreen& screen) {
    for (NSScreen* native in NSScreen.screens) {
        const QRectF frame = desktopRect(native.frame);
        if (frame.toAlignedRect() != screen.geometry())
            continue;
        const NSEdgeInsets safe = native.safeAreaInsets;
        return desktopRect(native.visibleFrame)
            .intersected(frame.adjusted(safe.left, safe.top, -safe.right, -safe.bottom))
            .toRect();
    }
    return screen.availableGeometry();
}
std::unique_ptr<PinnedWindowPlatform>
createCocoaPinnedWindowPlatform(QWidget* window, PinnedWindowPlatform::Role role) {
    return std::make_unique<CocoaPinnedWindowPlatform>(window, role);
}
} // namespace snow_shot::presentation
