#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTCOLORPICKERCONTROLLER_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTCOLORPICKERCONTROLLER_H

#include "snow_shot/presentation/screenshotselectiongeometry.h"
#include "snow_shot/presentation/screenshotuipreferences.h"

#include <QPoint>
#include <optional>
#include <QPointer>
#include <QRect>
#include <QRectF>
#include <QtGlobal>

class ScreenshotDisplaySession;
class ScreenshotGeometryMapper;
class ScreenshotOverlayCoordinator;
class ScreenshotOverlayWindow;
struct CapturedDisplayModel;

struct ScreenshotColorPickerSamplePoint {
    const CapturedDisplayModel* display = nullptr;
    QPoint physical;
};

[[nodiscard]] ScreenshotColorPickerSamplePoint
screenshotColorPickerSamplePoint(const ScreenshotGeometryMapper& geometry,
                                 const ScreenshotDisplaySession& session,
                                 const QPointF& canvasPoint);

namespace snow_shot::platform {
class PhysicalCursor;
}

struct ScreenshotColorPickerContext {
    ScreenshotSelectionDisplayUnit selectionDisplayUnit = kDefaultScreenshotSelectionDisplayUnit;
    bool active = false;
    bool moveToolActive = false;
    bool intelligentSelecting = false;
    bool manualSelecting = false;
    bool movingSelection = false;
    bool dragging = false;
    QRect selectionPixels;
    QRectF selectionCanvas;
    ScreenshotSelectionDragMode dragMode = ScreenshotSelectionDragMode::None;
};

class ScreenshotColorPickerController final {
  public:
    ScreenshotColorPickerController(ScreenshotOverlayCoordinator& overlayCoordinator,
                                    const ScreenshotGeometryMapper& geometry,
                                    const ScreenshotDisplaySession& displaySession,
                                    const snow_shot::platform::PhysicalCursor& physicalCursor);

    void reset();
    void hide() const;
    void setSuppressed(bool suppressed);
    void setDisplayMode(ScreenshotColorPickerDisplayMode mode);
    void updateForOverlay(ScreenshotOverlayWindow* overlay, const QPointF& localPosition,
                          const ScreenshotColorPickerContext& context);
    void updateAtPhysicalPoint(const QPoint& physicalPoint,
                               const ScreenshotColorPickerContext& context,
                               const CapturedDisplayModel* display = nullptr,
                               std::optional<QPoint> cursorLogicalPosition = std::nullopt);
    void updateAtCurrentCursor(const ScreenshotColorPickerContext& context);
    void updateForSelectionDrag(const QPointF& virtualPosition,
                                const ScreenshotColorPickerContext& context);
    void updateAfterCursorMove(const QPoint& physicalPosition,
                               const ScreenshotColorPickerContext& context);

    [[nodiscard]] bool copyColorToClipboard(const ScreenshotColorPickerContext& context);
    [[nodiscard]] bool cycleFormat(const ScreenshotColorPickerContext& context);
    [[nodiscard]] bool toggleCoordinateMode(const ScreenshotColorPickerContext& context);
    [[nodiscard]] bool toggleVisibility(const ScreenshotColorPickerContext& context);
    [[nodiscard]] bool enabled(const ScreenshotColorPickerContext& context) const;

  private:
    void clearKeyboardNudge();
    [[nodiscard]] bool isKeyboardNudgeWarpEcho(const QPointF& canvasPoint) const;
    void updateForSelectionDragInternal(const QPointF& virtualPosition,
                                        const ScreenshotColorPickerContext& context);
    void updateAtCanvasPoint(const QPointF& point, const ScreenshotColorPickerContext& context,
                             std::optional<QPoint> cursorLogicalPosition = std::nullopt);
    [[nodiscard]] const CapturedDisplayModel* displayForPhysicalPoint(const QPointF& point) const;
    [[nodiscard]] QPoint logicalPositionForPhysicalPoint(const QPointF& point,
                                                         const CapturedDisplayModel& display) const;
    [[nodiscard]] QPointF canvasPositionForPhysicalPoint(const QPointF& point) const;
    [[nodiscard]] bool visibleForPoint(const QPointF& canvasPoint,
                                       const ScreenshotColorPickerContext& context) const;

    ScreenshotOverlayCoordinator& m_overlayCoordinator;
    const ScreenshotGeometryMapper& m_geometry;
    const ScreenshotDisplaySession& m_displaySession;
    const snow_shot::platform::PhysicalCursor& m_physicalCursor;
    QPointer<ScreenshotOverlayWindow> m_overlay;
    bool m_suppressed = false;
    ScreenshotColorPickerDisplayMode m_displayMode =
        ScreenshotColorPickerDisplayMode::HideOutsideSelection;
    std::optional<bool> m_sessionOverride;
    bool m_keyboardNudgeActive = false;
    std::optional<QPoint> m_keyboardNudgePhysicalPosition;
    std::optional<QPointF> m_keyboardNudgeCanvasPosition;
    bool m_lastVisible = false;
};

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTCOLORPICKERCONTROLLER_H
