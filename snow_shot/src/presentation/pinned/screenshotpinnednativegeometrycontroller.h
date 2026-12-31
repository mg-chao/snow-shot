#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTPINNEDNATIVEGEOMETRYCONTROLLER_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTPINNEDNATIVEGEOMETRYCONTROLLER_H

#include "screenshotpinnedresizegeometry.h"

#include <QPoint>
#include <QRect>
#include <QSize>

#include <optional>

class ScreenshotPinnedNativeGeometryController final {
  public:
    enum class Phase {
        Uninitialized,
        Stable,
        MovePending,
        Moving,
        ResizePending,
        Resizing,
        DpiChanging,
        Programmatic,
        Closing,
    };

    enum class Origin {
        InitialPlacement,
        UserMove,
        UserResize,
        DpiTransition,
        Scale,
        ImageTransform,
        Thumbnail,
        Animation,
        HideToTop,
        Restoration,
    };

    struct GeometryChange {
        QRect previousGeometry;
        QRect geometry;
        bool positionChanged = false;
        bool sizeChanged = false;
        bool dpiChanged = false;

        [[nodiscard]] bool isValid() const {
            return geometry.isValid() && !geometry.isEmpty();
        }
    };

    [[nodiscard]] bool initialize(const QRect& geometry);
    void beginClosing();

    [[nodiscard]] Phase phase() const;
    [[nodiscard]] QRect committedGeometry() const;
    [[nodiscard]] QRect targetGeometry() const;
    // The target is authoritative only once a transaction has accepted it.
    // Native observations and rounded QWidget geometry do not enter this accessor.
    [[nodiscard]] QRect authoritativeGeometry() const;
    [[nodiscard]] bool hasInteractiveTransaction() const;
    [[nodiscard]] bool hasAcceptedInteractiveGeometry() const;

    [[nodiscard]] bool beginMove(const QPoint& nativeCursorPosition);
    [[nodiscard]] bool beginResize(screenshot_pinned_resize_geometry::DragHandle handle);
    void cancelPendingInteraction();
    [[nodiscard]] bool acceptInteractiveGeometry(const QRect& geometry);

    [[nodiscard]] QRect constrainWindowPos(const QRect& proposed, bool moveRequested,
                                           bool sizeRequested) const;
    [[nodiscard]] QRect updateMove(const QRect& proposed, const QPoint& nativeCursorPosition);
    [[nodiscard]] std::optional<QRect>
    updateResize(const QRect& proposed, screenshot_pinned_resize_geometry::DragHandle handle,
                 const QSize& baseline, double minimumScale, double maximumScale,
                 int frameMargin = 0);
    // Accepts a system-proposed DPI transition geometry verbatim. During a
    // move, the accepted target and current cursor become the live movement
    // reference without replacing the transaction origin used for rollback;
    // move-phase adoption is rejected when that cursor is unavailable.
    [[nodiscard]] bool adoptDpiTarget(const QRect& suggested,
                                      const std::optional<QPoint>& nativeCursorPosition);

    [[nodiscard]] bool beginProgrammatic(const QRect& target, Origin origin);
    // AppKit may adjust display-relative placement while retaining pixel extent.
    // Windows applications must match the requested physical rectangle exactly.
    [[nodiscard]] bool acceptAppliedGeometry(const QRect& actual,
                                             bool allowPlatformAdjustment = false);
    [[nodiscard]] QRect finishInteractiveTarget() const;
    [[nodiscard]] GeometryChange commitTarget(bool transactionFinished = true);
    void prepareRollback();
    [[nodiscard]] GeometryChange finishRollback();

  private:
    [[nodiscard]] bool beginInteractive(Phase phase, Origin origin);
    void resetTransaction();

    QRect m_committedGeometry;
    QRect m_transactionStartGeometry;
    QRect m_targetGeometry;
    QRect m_moveReferenceGeometry;
    QPoint m_moveStartCursor;
    std::optional<QPoint> m_lastTrackingProposal;
    screenshot_pinned_resize_geometry::DragHandle m_resizeHandle =
        screenshot_pinned_resize_geometry::DragHandle::BottomRight;
    Phase m_phase = Phase::Uninitialized;
    Origin m_origin = Origin::InitialPlacement;
    bool m_acceptedInteractiveGeometry = false;
    bool m_dpiChanged = false;
};

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTPINNEDNATIVEGEOMETRYCONTROLLER_H
