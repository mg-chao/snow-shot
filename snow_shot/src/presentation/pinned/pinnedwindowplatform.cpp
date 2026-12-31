#include "pinnedwindowplatform.h"
#include "pinneddisplayselection.h"
#include "screenshotpinnedgeometrymapping.h"
#if defined(Q_OS_WIN)
#include "../../platform/windows/pinnedwindownative.h"
#include <qt_windows.h>
#endif
#include <QCursor>
#include <QGuiApplication>
#include <QPlatformSurfaceEvent>
#include <QTimer>
#include <QWindow>
#include <QScopedValueRollback>
#include <QVarLengthArray>
#include <algorithm>

namespace snow_shot::presentation {
#if defined(Q_OS_MACOS)
QRect cocoaPinnedUsableGeometry(const QScreen& screen);
#endif
PinnedPlacement pinnedPlacement(const QRect& pixels, const QScreen& screen) {
    const qreal dpr = storage::pinnedGeometryScale(std::max(qreal(1), screen.devicePixelRatio()));
    return {screen.name(), screen.serialNumber(),
            QPointF(pixels.topLeft() - screen.geometry().topLeft()) / dpr, pixels.size()};
}
QRect pinnedWindowRect(const PinnedPlacement& placement, const QScreen& screen) {
    return pinnedWindowRect(placement, screen.geometry().topLeft(), screen.devicePixelRatio());
}
PinnedDisplayGeometry pinnedDisplayGeometry(const QScreen& screen) {
    QRect usable = screen.availableGeometry();
#if defined(Q_OS_MACOS)
    if (QGuiApplication::platformName() == QStringLiteral("cocoa"))
        usable = cocoaPinnedUsableGeometry(screen);
#endif
    return {screen.name(), screen.serialNumber(), QRectF(screen.geometry()), QRectF(usable),
            std::max(qreal(1), screen.devicePixelRatio())};
}
QRectF pinnedDesktopRect(const PinnedPlacement& placement, const QScreen& screen) {
    return pinnedDesktopRect(placement, pinnedDisplayGeometry(screen));
}
QScreen* pinnedDisplay(const PinnedPlacement& placement, QScreen* fallback) {
    const auto screens = QGuiApplication::screens();
    QVarLengthArray<PinnedDisplayIdentity, 4> identities;
    identities.reserve(screens.size());
    for (const QScreen* screen : screens)
        identities.append({screen->name(), screen->serialNumber()});
    const auto index = pinnedDisplayIndex(
        placement, {identities.data(), static_cast<std::size_t>(identities.size())});
    if (index)
        return screens.at(static_cast<qsizetype>(*index));
    return fallback != nullptr ? fallback : QGuiApplication::primaryScreen();
}
QScreen* pinnedDisplayAt(const QPointF& desktopPosition) {
    for (QScreen* screen : QGuiApplication::screens()) {
        if (pinnedDisplayContains(screen->geometry(), desktopPosition))
            return screen;
    }
    return nullptr;
}
PinnedPlacement recoverPinnedPlacement(PinnedPlacement placement, const QScreen& screen) {
    return recoverPinnedPlacement(std::move(placement), pinnedDisplayGeometry(screen));
}

PinnedWindowPlatform::PinnedWindowPlatform(QWidget* window, Role role)
    : m_window(window), m_role(role) {
    // Companion placement already accounts for the work area, including deliberate
    // overflow when no direction offers at least half of the comparison area.
    m_preservePlacementOrigin = role == Role::Companion;
    window->installEventFilter(this);
#ifndef Q_OS_MACOS
    // Cocoa descendants inherit capture's shared stacking policy. Attaching a
    // second pin platform to popups would retain pin settings after reparenting.
    if (role == Role::Image)
        qApp->installEventFilter(this);
#endif
    const auto changed = [this](bool layoutChanged) {
        if (environmentChanged)
            environmentChanged(layoutChanged);
    };
    const auto watch = [this, changed](QScreen* screen) {
        connect(screen, &QScreen::geometryChanged, this, [changed] { changed(true); });
        connect(screen, &QScreen::availableGeometryChanged, this, [changed] { changed(true); });
        connect(screen, &QScreen::physicalDotsPerInchChanged, this, [changed] { changed(false); });
    };
    for (QScreen* screen : QGuiApplication::screens())
        watch(screen);
    connect(qGuiApp, &QGuiApplication::screenAdded, this, [watch, changed](QScreen* screen) {
        watch(screen);
        changed(false);
    });
    connect(qGuiApp, &QGuiApplication::screenRemoved, this, [changed] { changed(true); });
}
PinnedWindowPlatform::~PinnedWindowPlatform() = default;
void PinnedWindowPlatform::observeNativeSurface() {
    QWindow* surface = m_window ? m_window->windowHandle() : nullptr;
    if (surface == m_surface)
        return;
    if (m_surface)
        m_surface->removeEventFilter(this);
    m_surface = surface;
    if (m_surface)
        m_surface->installEventFilter(this);
}
bool PinnedWindowPlatform::eventFilter(QObject* watched, QEvent* event) {
    if (watched == m_surface && event->type() == QEvent::PlatformSurface) {
        if (static_cast<QPlatformSurfaceEvent*>(event)->surfaceEventType() ==
            QPlatformSurfaceEvent::SurfaceAboutToBeDestroyed)
            detach();
        return false;
    }
    if (watched != m_window) {
        if (m_window && event->type() == QEvent::Show) {
            // Prewarmed pins have no native surface. Two null handles do not
            // establish ownership of an unrelated top-level window.
            if (auto* child = qobject_cast<QWidget*>(watched);
                child && child->isWindow() &&
                (m_window->isAncestorOf(child) ||
                 (m_window->windowHandle() && child->windowHandle() &&
                  child->windowHandle()->transientParent() == m_window->windowHandle()))) {
                configurePinnedAuxiliary(child);
            }
        }
        return false;
    }
    if (event->type() == QEvent::PlatformSurface &&
        static_cast<QPlatformSurfaceEvent*>(event)->surfaceEventType() ==
            QPlatformSurfaceEvent::SurfaceAboutToBeDestroyed) {
        detach();
    } else if (event->type() == QEvent::WinIdChange || event->type() == QEvent::Show) {
        if (m_window->internalWinId() != 0)
            static_cast<void>(attach());
    } else if (event->type() == QEvent::DevicePixelRatioChange ||
               event->type() == QEvent::ScreenChangeInternal) {
        if (environmentChanged)
            environmentChanged(false);
    }
    return false;
}
std::optional<QPointF> PinnedWindowPlatform::pointerPosition() const {
    return QPointF(QCursor::pos());
}
QRect PinnedWindowPlatform::applyGeometry(const QRect& pixels, QScreen* screen,
                                          GeometryUpdate update) {
    if (!screen || !pixels.isValid() ||
        !applyStablePlacement(pinnedPlacement(pixels, *screen), screen, update))
        return {};
    return windowGeometry();
}
bool PinnedWindowPlatform::applyStablePlacement(PinnedPlacement requested, QScreen* screen,
                                                GeometryUpdate update) {
    if (!screen || !requested.isValid())
        return false;
    const QSize windowSize = requested.windowSize;
    const QPointF desktopAnchor = pinnedDesktopRect(requested, *screen).topLeft();
    const int attempts = requested.units == storage::PinnedGeometryUnits::LogicalPixels ? 1 : 3;
    for (int attempt = 0; attempt < attempts; ++attempt) {
        const auto actual = applyPlacement(requested, screen, update);
        if (!actual)
            return false;
        if (actual->windowSize == windowSize)
            return true;
        screen = pinnedDisplay(*actual, screen);
        requested.displayName = screen->name();
        requested.displaySerial = screen->serialNumber();
        requested.position = desktopAnchor - screen->geometry().topLeft();
    }
    return false;
}
bool PinnedWindowPlatform::applyExactPlacement(
    PinnedPlacement requested, QScreen* screen, GeometryUpdate update,
    const std::function<bool(const PinnedPlacement&, QScreen*)>& beforeApply, int frameMargin) {
    const QScopedValueRollback<bool> preserveOrigin(m_preservePlacementOrigin, true);
    return applyExactPinnedPlacement(
        std::move(requested), QPointer<QScreen>(screen), frameMargin,
        [](const auto& display) { return pinnedDisplayGeometry(*display); },
        [this, update, &beforeApply](const auto& proposal,
                                     const auto& display) -> std::optional<PinnedPlacement> {
            if ((beforeApply && !beforeApply(proposal, display)) || !display)
                return std::nullopt;
            return applyPlacement(proposal, display, update);
        },
        [](const auto& actual, const auto& display) {
            return QPointer<QScreen>(pinnedDisplay(actual, display));
        });
}
QRect PinnedWindowPlatform::windowGeometry() const {
    const auto current = placement();
    return current && m_window && m_window->screen()
               ? pinnedWindowRect(*current, *pinnedDisplay(*current, m_window->screen()))
               : QRect();
}

class QtPinnedWindowPlatform final : public PinnedWindowPlatform {
  public:
    using PinnedWindowPlatform::PinnedWindowPlatform;
    bool attach() override {
        observeNativeSurface();
        return m_window && m_window->internalWinId() != 0;
    }
    void detach() override {}
    QRect applyGeometry(const QRect& target, QScreen* screen, GeometryUpdate update) override {
        if (m_role != Role::Companion)
            return PinnedWindowPlatform::applyGeometry(target, screen, update);
        // Offscreen companion anchors are desktop logical coordinates.
        if (!m_window || !screen || !target.isValid())
            return {};
        if (m_window->screen() != screen) {
            m_window->setScreen(screen);
            // A move-only QWidget update can retain the old backing pixel size
            // after a DPR change. Commit both logical extents together.
            if (auto* handle = m_window->windowHandle())
                handle->setGeometry(target);
        }
        m_window->setGeometry(target);
        return windowGeometry();
    }
    QRect windowGeometry() const override {
        return m_role == Role::Companion && m_window ? m_window->geometry()
                                                     : PinnedWindowPlatform::windowGeometry();
    }
    std::optional<PinnedPlacement> applyPlacement(const PinnedPlacement& placement, QScreen* screen,
                                                  GeometryUpdate) override {
        if (!m_window || !screen || !placement.isValid() ||
            placement.units != storage::kPinnedGeometryUnits)
            return std::nullopt;
        m_placement = placement;
        m_window->setScreen(screen);
        const QRectF target = pinnedDesktopRect(placement, *screen);
        QSize logicalSize = target.size().toSize();
        if (placement.units == storage::PinnedGeometryUnits::PhysicalPixels) {
            const qreal scale = std::max(qreal(1), screen->devicePixelRatio());
            // The offscreen backing store must cover the requested physical client,
            // just as the native backend does at fractional DPI.
            logicalSize = QSize(ScreenshotPinnedGeometryMapping::minimumCoveringLogicalExtent(
                                    placement.windowSize.width(), scale),
                                ScreenshotPinnedGeometryMapping::minimumCoveringLogicalExtent(
                                    placement.windowSize.height(), scale));
        }
        m_window->setGeometry(QRect(target.topLeft().toPoint(), logicalSize));
        return m_placement;
    }
    std::optional<PinnedPlacement> placement() const override {
        return m_placement;
    }
    bool setInputTransparent(bool transparent) override {
        m_transparent = transparent;
        return true; // Offscreen state emulation, never selected for a native desktop.
    }
    bool setStaysOnTop(bool) override {
        return false; // Let the caller update Qt window flags.
    }
    bool activate() override {
        if (!m_window)
            return false;
        m_window->activateWindow();
        return true;
    }
    std::optional<QPointF> pointerPosition() const override {
        return std::nullopt;
    }
    bool usesControlledInteraction() const override {
        return true;
    }

  private:
    std::optional<PinnedPlacement> m_placement;
};
#if defined(Q_OS_MACOS)
std::unique_ptr<PinnedWindowPlatform> createCocoaPinnedWindowPlatform(QWidget*,
                                                                      PinnedWindowPlatform::Role);
#endif
#if defined(Q_OS_WIN)
class WindowsPinnedWindowPlatform final : public PinnedWindowPlatform {
  public:
    WindowsPinnedWindowPlatform(QWidget* window, Role role)
        : PinnedWindowPlatform(window, role), m_keyboard(window) {}
    ~WindowsPinnedWindowPlatform() override {
        detach();
    }
    bool attach() override {
        if (!m_window || !m_window->internalWinId())
            return false;
        observeNativeSurface();
        const WId id = m_window->internalWinId();
        if (m_attached && m_attached != id)
            detach();
        if (m_role == Role::Image && !screenshot_pinned_window_native::applySystemResizeStyle(id))
            return false;
        if (m_resizeState &&
            !screenshot_pinned_window_native::installSynchronizedResize(id, m_resizeState))
            return false;
        if (m_transparent && m_attached != id &&
            !screenshot_pinned_window_native::setInputTransparent(id, true))
            return false;
        m_attached = id;
        return true;
    }
    void detach() override {
        m_keyboard.stop();
        if (m_attached)
            screenshot_pinned_window_native::removeSynchronizedResize(m_attached);
        m_attached = 0;
    }
    void setResizeInteractionState(const bool* state) override {
        m_resizeState = state;
    }
    void setMoveShortcuts(const snow_shot::shortcuts::ShortcutBindingList& keys) override {
        m_keyboard.setShortcuts(keys);
    }
    void setSystemMoveActive(bool active) override {
        if (active)
            static_cast<void>(m_keyboard.start());
        else
            m_keyboard.stop();
    }
    bool startSystemMove() override {
        return m_window && m_window->windowHandle() && m_window->windowHandle()->startSystemMove();
    }
    bool systemInteractionReleased() const override {
        return (GetAsyncKeyState(VK_LBUTTON) & 0x8000) == 0;
    }
    bool isMinimized() const override {
        // USER32's iconic geometry notifications can precede Qt's state event.
        return PinnedWindowPlatform::isMinimized() ||
               (m_window &&
                screenshot_pinned_window_native::isMinimized(m_window->internalWinId()));
    }
    QRect frameGeometry() const override {
        return m_window ? screenshot_pinned_window_native::currentWindowGeometry(
                              m_window->internalWinId())
                        : QRect();
    }
    bool synchronizePaint(bool invalidate) override {
        using namespace screenshot_pinned_window_native;
        return m_window &&
               synchronizeClientPaint(m_window->internalWinId(),
                                      invalidate ? PaintSynchronization::InvalidateAndUpdate
                                                 : PaintSynchronization::FlushAlreadyPainted);
    }
    QRect applyGeometry(const QRect& pixels, QScreen*, GeometryUpdate update) override {
        const WId id = m_window ? m_window->internalWinId() : 0;
        const auto mode =
            update == GeometryUpdate::DiscardContents
                ? screenshot_pinned_window_native::GeometryUpdate::DiscardClientPixels
                : screenshot_pinned_window_native::GeometryUpdate::PreserveClientPixels;
        // applyClientGeometry already verified the exact rectangle after SetWindowPos.
        if (!id || !screenshot_pinned_window_native::applyClientGeometry(id, pixels, mode) ||
            !m_window || m_window->internalWinId() != id)
            return {};
        return pixels;
    }
    QRect windowGeometry() const override {
        return m_window && m_window->internalWinId()
                   ? screenshot_pinned_window_native::currentClientGeometry(
                         m_window->internalWinId())
                   : QRect();
    }
    std::optional<PinnedPlacement> applyPlacement(const PinnedPlacement& placement, QScreen* screen,
                                                  GeometryUpdate update) override {
        if (!screen || !placement.isValid())
            return std::nullopt;
        const QRect actual = applyGeometry(pinnedWindowRect(placement, *screen), screen, update);
        if (!actual.isValid() || !m_window || !m_window->screen())
            return std::nullopt;
        return pinnedPlacement(actual, *m_window->screen());
    }
    std::optional<PinnedPlacement> placement() const override {
        if (!m_window || !m_window->screen())
            return std::nullopt;
        const QRect rect = windowGeometry();
        return rect.isValid() ? std::optional(pinnedPlacement(rect, *m_window->screen()))
                              : std::nullopt;
    }
    bool setInputTransparent(bool transparent) override {
        if (!m_window || !screenshot_pinned_window_native::setInputTransparent(
                             m_window->internalWinId(), transparent))
            return false;
        m_transparent = transparent;
        return true;
    }
    bool setStaysOnTop(bool staysOnTop) override {
        return m_window && m_window->internalWinId() != 0 &&
               screenshot_pinned_window_native::setStaysOnTop(m_window->internalWinId(),
                                                              staysOnTop);
    }
    bool activate() override {
        return m_window &&
               screenshot_pinned_window_native::activateWindow(m_window->internalWinId());
    }

  private:
    screenshot_pinned_window_native::SystemMoveKeyboard m_keyboard;
    WId m_attached = 0;
    const bool* m_resizeState = nullptr;
};
#endif
std::unique_ptr<PinnedWindowPlatform> createPinnedWindowPlatform(QWidget* window,
                                                                 PinnedWindowPlatform::Role role) {
#if defined(Q_OS_MACOS)
    if (QGuiApplication::platformName() == QStringLiteral("cocoa"))
        return createCocoaPinnedWindowPlatform(window, role);
#elif defined(Q_OS_WIN)
    if (QGuiApplication::platformName() == QStringLiteral("windows"))
        return std::make_unique<WindowsPinnedWindowPlatform>(window, role);
#endif
    return std::make_unique<QtPinnedWindowPlatform>(window, role);
}
PinnedWindowPlatform* configurePinnedAuxiliary(QWidget* window) {
    if (!window)
        return nullptr;
    if (auto* existing = dynamic_cast<PinnedWindowPlatform*>(window->findChild<QObject*>(
            QStringLiteral("snowPinnedWindowPlatform"), Qt::FindDirectChildrenOnly)))
        return existing;
    auto platform = createPinnedWindowPlatform(window, PinnedWindowPlatform::Role::Auxiliary);
    platform->setObjectName(QStringLiteral("snowPinnedWindowPlatform"));
    platform->setParent(window);
    if (window->internalWinId() != 0)
        static_cast<void>(platform->attach());
    return platform.release();
}
} // namespace snow_shot::presentation
