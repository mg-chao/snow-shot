#ifndef SNOW_SHOT_PRESENTATION_PINNEDWINDOWPLATFORM_H
#define SNOW_SHOT_PRESENTATION_PINNEDWINDOWPLATFORM_H

#include "pinnedplacementgeometry.h"
#include <QObject>
#include "snow_shot/shortcuts/shortcutbinding.h"
#include <QPointer>
#include <QRectF>
#include <QScreen>
#include <QWidget>
#include <functional>
#include <memory>
#include <optional>

class ScreenshotPinnedWindow;
class PinnedWindowWindowsEvents {
  public:
    static bool handle(ScreenshotPinnedWindow& window, const QByteArray& type, void* message,
                       qintptr* result);
    // Route against one captured modifier snapshot, independently of key delivery.
    static bool handle(ScreenshotPinnedWindow& window, const QByteArray& type, void* message,
                       qintptr* result, Qt::KeyboardModifiers modifiers);
};

namespace snow_shot::presentation {
using PinnedPlacement = storage::PinnedWindowPlacement;

[[nodiscard]] PinnedDisplayGeometry pinnedDisplayGeometry(const QScreen& screen);

// Controller rectangles use kPinnedGeometryUnits on an explicitly supplied display.
// These boundary conversions must never be used to select a display.
[[nodiscard]] PinnedPlacement pinnedPlacement(const QRect& pixels, const QScreen& screen);
[[nodiscard]] QRect pinnedWindowRect(const PinnedPlacement& placement, const QScreen& screen);
[[nodiscard]] QRectF pinnedDesktopRect(const PinnedPlacement& placement, const QScreen& screen);
[[nodiscard]] QScreen* pinnedDisplay(const PinnedPlacement& placement, QScreen* fallback = nullptr);
[[nodiscard]] QScreen* pinnedDisplayAt(const QPointF& desktopPosition);
[[nodiscard]] PinnedPlacement recoverPinnedPlacement(PinnedPlacement placement,
                                                     const QScreen& screen);

#ifdef Q_OS_MACOS
[[nodiscard]] QRegion updateCocoaPinnedInputMask(const QRegion& previous, const QImage& image,
                                                 const QRegion& dirty, qreal scale);
#endif

class PinnedWindowPlatform : public QObject {
  public:
    enum class Role { Image, Auxiliary, Companion };
    enum class GeometryUpdate { PreserveContents, DiscardContents };
    explicit PinnedWindowPlatform(QWidget* window, Role role);
    ~PinnedWindowPlatform() override;
    [[nodiscard]] virtual bool attach() = 0;
    virtual void detach() = 0;
    // Return the placement observed after synchronous window-system adjustments.
    [[nodiscard]] virtual std::optional<PinnedPlacement>
    applyPlacement(const PinnedPlacement& placement, QScreen* screen,
                   GeometryUpdate update = GeometryUpdate::PreserveContents) = 0;
    [[nodiscard]] virtual std::optional<PinnedPlacement> placement() const = 0;
    [[nodiscard]] virtual bool setInputTransparent(bool transparent) = 0;
    virtual void setTransparentPixelInput(bool) {}
    virtual void updateTransparentPixelInput() {}
    [[nodiscard]] virtual bool setStaysOnTop(bool) {
        return false;
    }
    [[nodiscard]] virtual bool activate() = 0;
    virtual void setResizeInteractionState(const bool*) {}
    virtual void setMoveShortcuts(const snow_shot::shortcuts::ShortcutBindingList&) {}
    virtual void setSystemMoveActive(bool) {}
    [[nodiscard]] virtual bool startSystemMove() {
        return false;
    }
    [[nodiscard]] virtual bool systemInteractionReleased() const {
        return false;
    }
    [[nodiscard]] virtual bool isMinimized() const {
        return m_window && m_window->isMinimized();
    }
    [[nodiscard]] virtual QRect frameGeometry() const {
        return windowGeometry();
    }
    [[nodiscard]] virtual bool synchronizePaint(bool) {
        return true;
    }
    [[nodiscard]] virtual std::optional<QPointF> pointerPosition() const;
    [[nodiscard]] virtual bool usesControlledInteraction() const {
        return false;
    }
    // Retain the requested window extent and desktop top-left. Only physical
    // geometry needs reconciliation when a backing display changes.
    [[nodiscard]] bool
    applyStablePlacement(PinnedPlacement placement, QScreen* screen,
                         GeometryUpdate update = GeometryUpdate::PreserveContents);
    // Preserve the requested desktop origin through window-manager adjustments.
    // A nonzero frameMargin anchors content in placement units across display
    // reassignment; the default anchors the complete window for rollback/auxiliaries.
    [[nodiscard]] bool applyExactPlacement(
        PinnedPlacement placement, QScreen* screen,
        GeometryUpdate update = GeometryUpdate::PreserveContents,
        const std::function<bool(const PinnedPlacement&, QScreen*)>& beforeApply = {},
        int frameMargin = 0);
    // Return the applied client rectangle, or an invalid rectangle on failure.
    [[nodiscard]] virtual QRect
    applyGeometry(const QRect& pixels, QScreen* screen,
                  GeometryUpdate update = GeometryUpdate::PreserveContents);
    [[nodiscard]] virtual QRect windowGeometry() const;
    // Layout changes may recover offscreen controls; backing changes only refresh rendering.
    std::function<void(bool layoutChanged)> environmentChanged;
    std::function<void()> stackingChanged;
    std::function<void()> stackingActivated;

  protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void observeNativeSurface();
    QPointer<QWidget> m_window;
    QPointer<QWindow> m_surface;
    Role m_role;
    bool m_transparent = false;
    bool m_preservePlacementOrigin = false;
};
[[nodiscard]] std::unique_ptr<PinnedWindowPlatform>
createPinnedWindowPlatform(QWidget* window,
                           PinnedWindowPlatform::Role role = PinnedWindowPlatform::Role::Image);
// Owned by the auxiliary QWidget. Reattaches on every native-surface recreation.
PinnedWindowPlatform* configurePinnedAuxiliary(QWidget* window);
} // namespace snow_shot::presentation
#endif
