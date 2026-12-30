#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTGEOMETRY_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTGEOMETRY_H

#include "snow_shot/presentation/screenshottypes.h"
#include "snow_shot/presentation/screenshotselectiondisplayunit.h"

#include <QPoint>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QString>
#include <QSize>
#include <QtGlobal>
#include <QVector>
#include <QTransform>

class QScreen;
class ScreenshotDisplaySession;

struct ScreenshotSelectionRenderSpec {
    QRect canvasRect;
    QSize pixelSize;
    qreal scale = 1.0;
    QTransform canvasToImage;
    [[nodiscard]] bool isValid() const {
        return !pixelSize.isEmpty();
    }
};

[[nodiscard]] ScreenshotSelectionRenderSpec
screenshotSelectionRenderSpec(const ScreenshotDisplaySession& displays, const QRect& selection);

// Ceiled pixel size used by screenshotSelectionRenderSpec.
[[nodiscard]] QSize screenshotSelectionRenderedPixelSize(const QSize& selection, qreal scale);

struct ScreenshotHalfOpenRect {
    double left = 0.0;
    double top = 0.0;
    double right = 0.0;
    double bottom = 0.0;

    static ScreenshotHalfOpenRect fromRect(const QRect& rect);
    static ScreenshotHalfOpenRect fromRectF(const QRectF& rect);
    static ScreenshotHalfOpenRect fromEdges(double left, double top, double right, double bottom);

    [[nodiscard]] bool isValid() const;
    [[nodiscard]] bool isEmpty() const;
    [[nodiscard]] double width() const;
    [[nodiscard]] double height() const;
    [[nodiscard]] QPointF topLeft() const;
    [[nodiscard]] QPointF bottomRight() const;
    [[nodiscard]] QPointF center() const;
    [[nodiscard]] QRectF toRectF() const;
    [[nodiscard]] QRect toAlignedQRect() const;
    [[nodiscard]] bool contains(const QPointF& point) const;
    [[nodiscard]] bool intersects(const ScreenshotHalfOpenRect& other) const;
    [[nodiscard]] ScreenshotHalfOpenRect intersected(const ScreenshotHalfOpenRect& other) const;
    [[nodiscard]] ScreenshotHalfOpenRect united(const ScreenshotHalfOpenRect& other) const;
};

struct ScreenshotPinnedImageGeometry {
    // Platform window units: logical pixels on macOS, physical pixels on Windows.
    QRect nativeGeometry;
    QRectF canvasSourceRect;
    QSize initialWindowSize;
};

struct ScreenshotPinnedImagePlacement {
    ScreenshotPinnedImageGeometry geometry;
    QPointer<QScreen> screen;
    bool valid = false;
};

struct ScreenshotPinnedImageFit {
    QRect nativeGeometry;
    QSize initialWindowSize;
    double scalePercent = 0.0;
    bool valid = false;
};

struct ScreenshotToolbarPlacementGeometry {
    QRect mainToolbarContentRect;
    QRect secondaryToolbarContentRect;
    QRect occupiedContentRect;

    [[nodiscard]] bool isValid() const {
        return !mainToolbarContentRect.isEmpty();
    }
};

struct ScreenshotToolbarPlacementSnapshot {
    ScreenshotToolbarPlacementGeometry bottom;
    ScreenshotToolbarPlacementGeometry top;
    QPoint contentOffset;
    QSize visibleContentSize;
    QSize contentSize;
};

struct ScreenshotAnchoredToolbarPlacement {
    QPoint contentPosition;
    bool usesTopRightPlacement = false;
};

struct ScreenshotDisplayViewportGeometry {
    QRectF canvasRect;
    QPointF canvasCenter;
    qreal canvasToLogicalScale = 1.0;
    QRect logicalRect;
    bool valid = false;
};

struct ScreenshotDisplayPlacementGeometry {
    QScreen* screen = nullptr;
    QRect logicalBounds;
    QRect physicalBounds;
    bool valid = false;
};

class ScreenshotGeometryMapper final {
  public:
    void rebuild(ScreenshotDisplaySession& displaySession);
    void clear();

    [[nodiscard]] bool isEmpty() const;
    [[nodiscard]] QPoint canvasOrigin() const;
    [[nodiscard]] QRectF canvasBounds() const;

    [[nodiscard]] const CapturedDisplayModel*
    displayForOverlay(const ScreenshotDisplaySession& displaySession,
                      const ScreenshotOverlayWindow* overlay) const;
    [[nodiscard]] const CapturedDisplayModel*
    displayForPhysicalPoint(const ScreenshotDisplaySession& displaySession,
                            const QPointF& point) const;
    [[nodiscard]] const CapturedDisplayModel*
    displayForLogicalPoint(const ScreenshotDisplaySession& displaySession,
                           const QPointF& point) const;
    [[nodiscard]] QPointF
    canvasPositionForLogicalPoint(const ScreenshotDisplaySession& displaySession,
                                  const QPointF& point) const;
    [[nodiscard]] QPointF canvasPositionForPhysicalPoint(const CapturedDisplayModel& display,
                                                         const QPointF& point) const;
    [[nodiscard]] const CapturedDisplayModel*
    displayForCanvasPoint(const ScreenshotDisplaySession& displaySession,
                          const QPointF& point) const;
    [[nodiscard]] const CapturedDisplayModel*
    displayForCanvasRect(const ScreenshotDisplaySession& displaySession, const QRectF& rect) const;

    [[nodiscard]] QPointF
    canvasPositionForOverlayLocalPoint(const ScreenshotDisplaySession& displaySession,
                                       const ScreenshotOverlayWindow* overlay,
                                       const QPointF& localPosition) const;
    [[nodiscard]] QPointF logicalPositionForCanvasPoint(const CapturedDisplayModel& display,
                                                        const QPointF& point) const;
    [[nodiscard]] QPointF logicalPositionForPhysicalPoint(const CapturedDisplayModel& display,
                                                          const QPointF& point) const;
    [[nodiscard]] QPoint
    physicalPositionForCanvasPoint(const ScreenshotDisplaySession& displaySession,
                                   const QPointF& point) const;
    [[nodiscard]] QPoint physicalPositionForCanvasPoint(const CapturedDisplayModel& display,
                                                        const QPointF& point) const;
    [[nodiscard]] QPointF
    canvasPositionForPhysicalPoint(const ScreenshotDisplaySession& displaySession,
                                   const QPointF& point) const;
    [[nodiscard]] QRectF canvasRectForPhysicalRect(const ScreenshotDisplaySession& displaySession,
                                                   const QRectF& rect,
                                                   const QString& displayId = {}) const;
    [[nodiscard]] QVector<QRectF>
    canvasRectsForPhysicalRects(const ScreenshotDisplaySession& displaySession,
                                const QVector<QRectF>& rects, const QString& displayId = {}) const;
    [[nodiscard]] QPoint
    physicalPositionForLogicalPoint(const ScreenshotDisplaySession& displaySession,
                                    const QPointF& point) const;
    // Signed pixel travel between consecutive logical pointer samples. Round only the total.
    [[nodiscard]] QPointF physicalDeltaForLogicalSegment(const ScreenshotDisplaySession& displays,
                                                         const QPointF& from,
                                                         const QPointF& to) const;

    [[nodiscard]] QPoint clampPhysicalPointToDisplay(const CapturedDisplayModel& display,
                                                     const QPoint& point) const;

    [[nodiscard]] static qreal canvasToLogicalScale(const CapturedDisplayModel& display);
    [[nodiscard]] static QRectF displayCanvasRect(const CapturedDisplayModel& display);
    [[nodiscard]] static QRectF displayImageSourceCanvasRect(const CapturedDisplayModel& display);
    [[nodiscard]] static ScreenshotDisplayViewportGeometry
    displayViewportGeometry(const CapturedDisplayModel& display);
    [[nodiscard]] static ScreenshotDisplayPlacementGeometry
    displayPlacementGeometry(const CapturedDisplayModel* display,
                             const QRect& fallbackLogicalBounds = QRect());
    [[nodiscard]] static CapturedDisplayModel preCaptureDisplayModel(QScreen& screen);
    // Session-local HMONITOR on Windows or CGDirectDisplayID on macOS.
    [[nodiscard]] static quint64 nativeDisplayIdForScreen(const QScreen& screen);
    [[nodiscard]] static QRect physicalRectForScreen(const QScreen& screen);
    [[nodiscard]] static QRectF logicalRectFForPhysicalRect(const QRect& rect,
                                                            const QScreen* screen);
    [[nodiscard]] static QRect logicalRectForPhysicalRect(const QRect& rect, const QScreen* screen);
    [[nodiscard]] static QRect nativeRectForLogicalRect(const QRect& logicalRect,
                                                        const QRect& ownerLogicalBounds,
                                                        const QRect& ownerPhysicalBounds);
    [[nodiscard]] static ScreenshotPinnedImageFit
    fitImageToAvailableGeometry(const QSize& initialWindowSize,
                                const QRect& availableLogicalGeometry,
                                const QRect& screenLogicalGeometry,
                                const QRect& screenNativeGeometry, int logicalMargin = 16);
    [[nodiscard]] static ScreenshotPinnedImageFit centerImageAtFullResolution(
        const QSize& initialWindowSize, const QRect& availableLogicalGeometry,
        const QRect& screenLogicalGeometry, const QRect& screenNativeGeometry);
    [[nodiscard]] static QPoint clampContentPositionToRect(const QPoint& desiredPosition,
                                                           const QRect& contentRect,
                                                           const QRect& bounds);
    [[nodiscard]] static QPoint cursorPanelPosition(const QPoint& cursorPosition,
                                                    const QSize& panelSize, const QRect& bounds,
                                                    int gap);
    [[nodiscard]] static QPoint selectionToolbarContentPosition(const QRectF& selectionLogical,
                                                                const QSize& toolbarSize,
                                                                const QRect& bounds, int gap);
    [[nodiscard]] static ScreenshotAnchoredToolbarPlacement
    anchoredToolbarPlacement(const QPoint& bottomRightAnchor, const QPoint& topRightAnchor,
                             const ScreenshotToolbarPlacementGeometry& bottomPlacement,
                             const ScreenshotToolbarPlacementGeometry& topPlacement,
                             const QRect& bounds, int gap, int fallbackRightAndBottomMargin = 0);
    [[nodiscard]] static QPointF logicalDragPositionForPhysicalPoint(
        const QPointF& globalLogicalPosition, const QPointF& physicalPosition,
        const QRect& ownerLogicalBounds, const QRect& ownerPhysicalBounds);
    [[nodiscard]] static ScreenshotPinnedImageGeometry
    pinnedImageGeometry(const QRect& nativeWindowGeometry, const QSize& imagePixelSize);
    [[nodiscard]] ScreenshotPinnedImagePlacement
    pinnedImagePlacement(const ScreenshotDisplaySession& displaySession,
                         const QRect& canvasSelection, const QSize& imagePixelSize,
                         QPoint contentOffset) const;
    [[nodiscard]] static QScreen* screenForCaptureDisplay(const QString& name,
                                                          const QRect& physicalRect);
    [[nodiscard]] static QScreen* screenForPhysicalRect(const QRect& rect);

  private:
    [[nodiscard]] const CapturedDisplayModel*
    displayForLogicalPointOrNearest(const ScreenshotDisplaySession& displays,
                                    const QPointF& point) const;

    QPoint m_canvasOrigin;
    QRectF m_canvasBounds;
};

// Display-only conversion. Selection and sampling geometry remain in their native units.
struct ScreenshotSelectionDisplayConversion {
    qreal scale = 1.0;
    bool canvasUsesPoints = false;
    ScreenshotSelectionDisplayValues selection;
};

[[nodiscard]] ScreenshotSelectionDisplayConversion
screenshotSelectionDisplayConversion(const ScreenshotGeometryMapper& geometry,
                                     const ScreenshotDisplaySession& displays,
                                     const QRect& selection, ScreenshotSelectionDisplayUnit unit,
                                     const CapturedDisplayModel* fallbackDisplay = nullptr);

[[nodiscard]] QPointF screenshotMagnifierDisplayPosition(
    const ScreenshotGeometryMapper& geometry, const CapturedDisplayModel& sampleDisplay,
    const QPoint& physicalPoint, const ScreenshotSelectionDisplayConversion& conversion);

[[nodiscard]] std::optional<QPointF>
screenshotMagnifierRelativeDisplayPosition(const ScreenshotGeometryMapper& geometry,
                                           const CapturedDisplayModel& sampleDisplay,
                                           const QPoint& physicalPoint, const QRect& selection,
                                           const ScreenshotSelectionDisplayConversion& conversion);

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTGEOMETRY_H
