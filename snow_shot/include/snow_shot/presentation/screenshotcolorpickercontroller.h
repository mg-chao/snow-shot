#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTCOLORPICKERCONTROLLER_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTCOLORPICKERCONTROLLER_H

#include "snow_shot/presentation/screenshotpointerpolicy.h"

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
    // Cursor input may carry finer logical precision than the rounded capture pixel.
    std::optional<QPointF> logicalCursor = std::nullopt;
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
    ScreenshotColorPickerPolicy policy = ScreenshotColorPickerPolicy::Disabled;
    QRect selectionPixels;
    QRectF selectionCanvas;
    ScreenshotSelectionDragMode dragMode = ScreenshotSelectionDragMode::None;

    [[nodiscard]] bool enabled() const {
        return policy != ScreenshotColorPickerPolicy::Disabled;
    }
    [[nodiscard]] bool showsPreview(const QPointF& canvasPoint) const;
};

class ScreenshotColorPickerController final {
  public:
    ScreenshotColorPickerController(ScreenshotOverlayCoordinator& overlayCoordinator,
                                    const ScreenshotGeometryMapper& geometry,
                                    const ScreenshotDisplaySession& displaySession,
                                    const snow_shot::platform::PhysicalCursor& physicalCursor);

    void reset();
    void hide();
    [[nodiscard]] ScreenshotColorPickerSamplePoint
    currentCursorSample(std::optional<QPoint> physicalPosition = std::nullopt) const;
    void updateForOverlay(ScreenshotOverlayWindow* overlay, const QPointF& localPosition,
                          const ScreenshotColorPickerContext& context);
    void updateAtPhysicalPoint(const QPoint& physicalPoint,
                               const ScreenshotColorPickerContext& context,
                               const CapturedDisplayModel* display = nullptr,
                               std::optional<QPoint> cursorLogicalPosition = std::nullopt);
    void updateAtCurrentCursor(const ScreenshotColorPickerContext& context);
    void updateForSelectionDrag(const QPointF& virtualPosition,
                                const ScreenshotColorPickerContext& context);
    void refreshSelection(const ScreenshotColorPickerContext& context);

    [[nodiscard]] bool copyColorToClipboard(const ScreenshotColorPickerContext& context);
    [[nodiscard]] bool cycleFormat(const ScreenshotColorPickerContext& context);
    [[nodiscard]] bool toggleCoordinateMode(const ScreenshotColorPickerContext& context);

  private:
    [[nodiscard]] ScreenshotCoordinateDisplayValues
    displayValues(const CapturedDisplayModel& display, const QPoint& physicalPoint,
                  const ScreenshotColorPickerContext& context) const;
    void updateAtCanvasPoint(const QPointF& point, const ScreenshotColorPickerContext& context,
                             std::optional<QPoint> cursorLogicalPosition = std::nullopt);
    [[nodiscard]] const CapturedDisplayModel* displayForPhysicalPoint(const QPointF& point) const;
    [[nodiscard]] QPoint logicalPositionForPhysicalPoint(const QPointF& point,
                                                         const CapturedDisplayModel& display) const;

    ScreenshotOverlayCoordinator& m_overlayCoordinator;
    const ScreenshotGeometryMapper& m_geometry;
    const ScreenshotDisplaySession& m_displaySession;
    const snow_shot::platform::PhysicalCursor& m_physicalCursor;
    // The capture image may be scaled or cropped. Keep the original desktop pixel and
    // resolve its display through the live overlay when the selection changes.
    struct Sample {
        QPointer<ScreenshotOverlayWindow> owner;
        QPoint physical;
    } m_sample;
};

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTCOLORPICKERCONTROLLER_H
