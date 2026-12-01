#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTOVERLAYCANVASPRESENTER_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTOVERLAYCANVASPRESENTER_H

#include "snow_draw_engine_qt/snow_canvas_types.h"
#include "snow_shot/presentation/screenshotselectioneffectgeometry.h"
#include "snow_shot/presentation/screenshotselectiongeometry.h"
#include "snow_shot/presentation/screenshottypes.h"

#include <QColor>
#include <QPointer>
#include <QPoint>
#include <QRectF>

#include <functional>
#include <optional>

class ScreenshotDisplaySession;
class ScreenshotOverlayWindow;
struct ScreenshotSelectionVisualState;

class ScreenshotOverlayCanvasPresenter final {
  public:
    using OverlayFactory = std::function<ScreenshotOverlayWindow*(ScreenshotOverlayWindow*)>;

    explicit ScreenshotOverlayCanvasPresenter(OverlayFactory ensureOverlay);

    void clearOverlayCanvas(ScreenshotOverlayWindow* overlay) const;
    void prepareDisplayModels(ScreenshotDisplaySession& displaySession) const;
    void applyDisplayModels(ScreenshotDisplaySession& displaySession) const;
    void showOverlayWindows(const ScreenshotDisplaySession& displaySession,
                            ScreenshotOverlayShowMode mode) const;
    void updateOverlayState(const ScreenshotDisplaySession& displaySession,
                            const ScreenshotSelectionVisualState& selectionState,
                            bool intelligentSelecting, bool manualSelecting, bool dragging,
                            bool updateCursors = true) const;
    void updateOverlayCursors(const ScreenshotDisplaySession& displaySession, bool selecting,
                              bool dragging) const;
    void updateGuideLines(const ScreenshotDisplaySession& displaySession,
                          ScreenshotOverlayWindow* owner, const QPointF& localPosition,
                          bool selecting, const QColor& cursorColor,
                          const QColor& monitorCenterColor,
                          const QColor& selectionCenterColor = Qt::transparent) const;
    void
    updateGuideLinesAtGlobalPosition(const ScreenshotDisplaySession& displaySession,
                                     const QPoint& globalPosition, bool selecting,
                                     const QColor& cursorColor, const QColor& monitorCenterColor,
                                     const QColor& selectionCenterColor = Qt::transparent) const;
    void clearGuideLines(const ScreenshotDisplaySession& displaySession) const;
    void updateSelectionGridGuide(ScreenshotOverlayWindow* owner, const QRectF& bounds,
                                  const QColor& color) const;
    void setOverlayCursor(ScreenshotOverlayWindow* overlay,
                          ScreenshotSelectionDragMode dragMode) const;
    static void setOverlayEffectCursor(ScreenshotOverlayWindow* overlay,
                                       ScreenshotSelectionEffectHandle handle);
    void setCanvasInteractionEnabled(const ScreenshotDisplaySession& displaySession,
                                     bool enabled) const;
    void setCanvasTool(const ScreenshotDisplaySession& displaySession, SnowCanvasTool tool) const;
    void refreshCanvasCreationStyles(const ScreenshotDisplaySession& displaySession,
                                     const SnowCanvasStyleDefaults& defaults) const;
    [[nodiscard]] bool resetEditingState(const ScreenshotDisplaySession& displaySession,
                                         bool preserveTool) const;
    [[nodiscard]] bool tryCurrentRectangleStyle(const ScreenshotDisplaySession& displaySession,
                                                SnowCanvasShapeStyle* outStyle) const;
    [[nodiscard]] SnowCanvasShapeStyle
    currentRectangleStyle(const ScreenshotDisplaySession& displaySession) const;
    void setShapeStylePatch(const ScreenshotDisplaySession& displaySession,
                            const SnowCanvasShapeStyle& style, quint32 properties,
                            SnowCanvasShapeKind kind) const;
    void setFilterStyle(const ScreenshotDisplaySession& displaySession,
                        const SnowCanvasFilterStyle& style, quint32 properties) const;
    void setWatermarkConfig(const ScreenshotDisplaySession& displaySession,
                            const SnowCanvasWatermarkConfig& config) const;
    void previewWatermarkConfig(const ScreenshotDisplaySession& displaySession,
                                const SnowCanvasWatermarkConfig& config) const;
    void setSpotlightConfig(ScreenshotDisplaySession& displaySession,
                            const SnowCanvasSpotlightConfig& config) const;
    void previewSpotlightConfig(ScreenshotDisplaySession& displaySession,
                                const SnowCanvasSpotlightConfig& config) const;
    void setTextStyle(const ScreenshotDisplaySession& displaySession,
                      const SnowCanvasTextStyle& style, quint32 properties) const;
    void setSequenceNumberStyle(const ScreenshotDisplaySession& displaySession,
                                const SnowCanvasSerialNumberStyle& style,
                                std::optional<quint32> properties = std::nullopt) const;
    void adjustSelectedSequenceNumbers(const ScreenshotDisplaySession& displaySession,
                                       qint64 delta) const;
    void createTextForSelectedSequenceNumber(const ScreenshotDisplaySession& displaySession) const;
    void reorderSelectedElements(const ScreenshotDisplaySession& displaySession,
                                 SnowCanvasSelectionOrder order) const;
    void alignSelectedElements(const ScreenshotDisplaySession& displaySession,
                               SnowCanvasSelectionAlignment alignment) const;
    void setSelectedElementsOpacity(const ScreenshotDisplaySession& displaySession,
                                    qreal opacity) const;
    void duplicateSelectedElements(const ScreenshotDisplaySession& displaySession) const;
    void deleteSelectedElements(const ScreenshotDisplaySession& displaySession) const;
    void deleteAllElements(const ScreenshotDisplaySession& displaySession) const;

  private:
    OverlayFactory m_ensureOverlay;
    mutable QPointer<ScreenshotOverlayWindow> m_guideLineOwner;
    mutable QPointer<ScreenshotOverlayWindow> m_selectionGridGuideOwner;
};

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTOVERLAYCANVASPRESENTER_H
