#ifndef SNOW_SHOT_PRESENTATION_PINNEDSURFACE_H
#define SNOW_SHOT_PRESENTATION_PINNEDSURFACE_H

#include "snow_shot/storage/pinnedwindowplacement.h"
#include <QRect>
#include <QScopedValueRollback>
#include <memory>
#include <optional>

class QWidget;
class QScreen;
class ScreenshotPinnedNativeGeometryController;
class ScreenshotPinnedWindowTestAccess;

namespace snow_shot::presentation {
class PinnedWindowPlatform;

// Window mechanics only. A surface owns neither a canvas nor a managed pin identity.
class PinnedSurface final {
  public:
    enum class Role { Image, Companion };
    explicit PinnedSurface(QWidget* window, Role role);
    ~PinnedSurface();

    [[nodiscard]] QRect applyAndObserve(const QRect& target, QScreen* screen);
    [[nodiscard]] bool applyAndVerify(const QRect& target, QScreen* screen);
    [[nodiscard]] bool applyTarget(QScreen* screen);
    [[nodiscard]] bool place(const QRect& target, QScreen* screen);
    [[nodiscard]] static bool usesPhysicalDesktop();
#ifdef Q_OS_WIN
    [[nodiscard]] bool constrainWindowPosition(void* nativePosition) const;
#endif
    [[nodiscard]] static int wheelScalePercent(double percent, int steps, int step);

    [[nodiscard]] QRect committedGeometry() const;
    [[nodiscard]] QRect observedGeometry() const;
    [[nodiscard]] bool isApplying() const {
        return m_applying;
    }

    // Managed pins also make grouped changes and drive native move/resize transactions.
    [[nodiscard]] PinnedWindowPlatform* platform() const {
        return m_platform.get();
    }
    [[nodiscard]] ScreenshotPinnedNativeGeometryController* geometry() const {
        return m_geometry.get();
    }
    [[nodiscard]] QScopedValueRollback<bool> scopedApply() {
        return QScopedValueRollback<bool>(m_applying, true);
    }
    [[nodiscard]] bool applyStablePlacement(const storage::PinnedWindowPlacement& placement,
                                            QScreen* screen);
    [[nodiscard]] std::optional<storage::PinnedWindowPlacement>
    applyPlacement(const storage::PinnedWindowPlacement& placement, QScreen* screen);

  private:
    friend class ::ScreenshotPinnedWindowTestAccess;
    std::unique_ptr<PinnedWindowPlatform> m_platform;
    std::unique_ptr<ScreenshotPinnedNativeGeometryController> m_geometry;
    bool m_applying = false;
};
} // namespace snow_shot::presentation
#endif
