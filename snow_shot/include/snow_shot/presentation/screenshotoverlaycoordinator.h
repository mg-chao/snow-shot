#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTOVERLAYCOORDINATOR_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTOVERLAYCOORDINATOR_H

#include "snow_shot/presentation/screenshotselectiondisplayunit.h"
#include "snow_shot/presentation/screenshotcursorpatch.h"
#include "snow_shot/presentation/screenshotscrollingtypes.h"
#include "snow_shot/presentation/screenshottypes.h"
#include "snow_shot/presentation/screenshotselectiongeometry.h"
#include "snow_shot/presentation/screenshotselectorworkflowports.h"
#include "snow_shot/presentation/screenshotoverlaycanvaspresenter.h"
#include "snow_shot/presentation/screenshotoverlaypool.h"
#include "snow_shot/presentation/screenshotoverlayuihost.h"
#include "snow_draw_qt/snow_canvas_types.h"

#include <QColor>
#include <QImage>
#include <QPoint>
#include <QPointF>
#include <QPointer>
#include <QRect>
#include <QRectF>
#include <QVector>

#include <cstdint>
#include <optional>

class CanvasStatusReadout;
class ScreenshotColorPickerWindow;
class ScreenshotDisplaySession;
class ScreenshotOverlayEventSink;
class ScreenshotSelectionToolbarCommandSink;
struct ScreenshotSelectionVisualState;
class ScreenshotSelectionToolbarWidget;
class ScreenshotToolbarCommandSink;
class ScreenshotToolbarWindow;
class SnowCanvasRuntime;
namespace snow_shot::presentation {
class WindowShortcutManager;
}

class ScreenshotOverlayCoordinator final : public ScreenshotOverlayExclusionPort {
  public:
    explicit ScreenshotOverlayCoordinator(
        ScreenshotOverlayEventSink& eventSink, SnowCanvasRuntime& canvasRuntime,
        snow_shot::presentation::WindowShortcutManager& shortcutManager);
    ~ScreenshotOverlayCoordinator();

    void setToolbarCommandSinks(ScreenshotToolbarCommandSink& toolbarCommands,
                                ScreenshotSelectionToolbarCommandSink& selectionToolbarCommands);

    void prewarmDisplayPool(ScreenshotDisplaySession& displaySession, int displayCount);
    void clearOverlayCanvases(const ScreenshotDisplaySession& displaySession) const;
    void clearDisplays(ScreenshotDisplaySession& displaySession);
    void destroyDisplayPool(ScreenshotDisplaySession& displaySession);
    void resetForNewCapture(ScreenshotDisplaySession& displaySession);
    void prepareDisplayModels(ScreenshotDisplaySession& displaySession);
    void prepareOverlayBackingStores(const ScreenshotDisplaySession& displaySession);
    void applyDisplayModels(ScreenshotDisplaySession& displaySession);
    // Applying capture sources can replace retained renderer state without changing selection.
    [[nodiscard]] quint64 presentationRevision() const {
        return m_presentationRevision;
    }
    [[nodiscard]] bool preparePreCaptureOverlayWindows(ScreenshotDisplaySession& displaySession);
    void showOverlayWindows(const ScreenshotDisplaySession& displaySession,
                            ScreenshotOverlayShowMode mode);
    void hideOverlayWindowsImmediately(const ScreenshotDisplaySession& displaySession);
    void hideOverlayWindows(const ScreenshotDisplaySession& displaySession);
    void updateOverlayState(const ScreenshotDisplaySession& displaySession,
                            const ScreenshotSelectionVisualState& selectionState,
                            bool intelligentSelecting, bool manualSelecting, bool dragging,
                            bool updateCursors = true);
    void setScrollingCaptureMode(const ScreenshotDisplaySession& displaySession,
                                 std::optional<QRect> viewport);
    void setScrollingSelectionMoveHint(const ScreenshotDisplaySession& displaySession,
                                       const QRectF& canvasSelection);
    void setScrollingResultPreview(const ScreenshotDisplaySession& displaySession,
                                   const QImage& image, const QRectF& canvasRect,
                                   const ScreenshotScrollingCropGuides& cropGuides = {});
    void clearScrollingResultPreview(const ScreenshotDisplaySession& displaySession);
    void updateOverlayCursors(const ScreenshotDisplaySession& displaySession, bool selecting,
                              bool dragging) const;
    void setSelectionBorderColor(const ScreenshotDisplaySession& displaySession,
                                 const QColor& color) const;
    void setSelectionMaskColor(const ScreenshotDisplaySession& displaySession,
                               const QColor& color) const;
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
    void setCanvasInteractionEnabled(const ScreenshotDisplaySession& displaySession,
                                     bool enabled) const;
    void setCanvasTool(const ScreenshotDisplaySession& displaySession, SnowCanvasTool tool);
    void refreshCanvasCreationStyles(const ScreenshotDisplaySession& displaySession,
                                     const SnowCanvasStyleDefaults& defaults) const;
    [[nodiscard]] bool resetEditingState(const ScreenshotDisplaySession& displaySession,
                                         bool preserveTool = false) const;
    [[nodiscard]] bool tryCurrentRectangleStyle(const ScreenshotDisplaySession& displaySession,
                                                SnowCanvasShapeStyle* outStyle) const;
    SnowCanvasShapeStyle
    currentRectangleStyle(const ScreenshotDisplaySession& displaySession) const;
    void setShapeStylePatch(const ScreenshotDisplaySession& displaySession,
                            const SnowCanvasShapeStyle& style, quint32 properties,
                            SnowCanvasShapeKind kind);
    void setFilterStyle(const ScreenshotDisplaySession& displaySession,
                        const SnowCanvasFilterStyle& style, quint32 properties);
    void setWatermarkConfig(const ScreenshotDisplaySession& displaySession,
                            const SnowCanvasWatermarkConfig& config);
    void previewWatermarkConfig(const ScreenshotDisplaySession& displaySession,
                                const SnowCanvasWatermarkConfig& config);
    void setSpotlightConfig(ScreenshotDisplaySession& displaySession,
                            const SnowCanvasSpotlightConfig& config);
    void previewSpotlightConfig(ScreenshotDisplaySession& displaySession,
                                const SnowCanvasSpotlightConfig& config);
    void setTextStyle(const ScreenshotDisplaySession& displaySession,
                      const SnowCanvasTextStyle& style, quint32 properties);
    void setSequenceNumberStyle(const ScreenshotDisplaySession& displaySession,
                                const SnowCanvasSerialNumberStyle& style,
                                std::optional<quint32> properties = std::nullopt);
    void adjustSelectedSequenceNumbers(const ScreenshotDisplaySession& displaySession,
                                       qint64 delta);
    void createTextForSelectedSequenceNumber(const ScreenshotDisplaySession& displaySession);
    void reorderSelectedElements(const ScreenshotDisplaySession& displaySession,
                                 SnowCanvasSelectionOrder order);
    void alignSelectedElements(const ScreenshotDisplaySession& displaySession,
                               SnowCanvasSelectionAlignment alignment);
    void setSelectedElementsOpacity(const ScreenshotDisplaySession& displaySession, qreal opacity);
    void duplicateSelectedElements(const ScreenshotDisplaySession& displaySession);
    void deleteSelectedElements(const ScreenshotDisplaySession& displaySession);
    void deleteAllElements(const ScreenshotDisplaySession& displaySession);

    ScreenshotToolbarWindow* ensureToolbar();
    ScreenshotToolbarWindow* toolbar() const;
    void attachToolbarToOverlay(ScreenshotOverlayWindow* overlay);
    void prewarmToolbarSurface(const ScreenshotDisplaySession& displaySession);
    void undoCanvasEdit();
    void redoCanvasEdit();
    ScreenshotSelectionToolbarWidget* selectionToolbar() const;
    void attachSelectionToolbarToOverlay(ScreenshotOverlayWindow* overlay);
    void createColorPicker(const QPoint& initialCursorGlobalPosition);
    void prepareColorPickerSurface(const ScreenshotDisplaySession& displaySession);
    void releaseColorPicker();
    ScreenshotColorPickerWindow* colorPicker() const;
    void sampleColorPicker(const QImage& image, const QRect& physicalRect,
                           const QPoint& physicalPoint, const ScreenshotCursorPatch& cursor = {});
    void updateColorPicker(ScreenshotOverlayWindow* overlay, const QImage& image,
                           const QRect& physicalRect, const QPoint& physicalPoint,
                           const QPointF& localPosition,
                           const ScreenshotCoordinateDisplayValues& displayValues,
                           const ScreenshotCursorPatch& cursor = {});
    void hideColorPicker();
    void setColorPickerCenterGuideLineColor(const QColor& color, bool adaptive = true);
    void updateShortcutHints(ScreenshotOverlayWindow* overlay,
                             const ScreenshotShortcutHintContext& context, qreal opacity,
                             const QRectF& selectionGlobal, const QPoint& cursorPosition);
    void updateShortcutHintPointer(ScreenshotOverlayWindow* overlay, const QPoint& cursorPosition);
    [[nodiscard]] bool screenshotUiContainsGlobalPoint(const QPoint& position) const;
    [[nodiscard]] bool stepToolbarStrokeWidth(int direction);
    [[nodiscard]] bool stepToolbarSelectionOpacity(int direction);
    [[nodiscard]] bool stepToolbarSpotlightOpacity(int direction);
    [[nodiscard]] bool stepToolbarFilterIntensity(int direction);
    [[nodiscard]] bool stepToolbarBrushFilterStrokeWidth(int direction);
    [[nodiscard]] bool stepToolbarWatermarkFontSize(int direction);
    void resetToolbarForNewCapture();
    void hideToolbar();
    void showToolbar();
    void hideSelectionToolbar();
    void setSelectionToolbarHidden(bool hidden);
    [[nodiscard]] bool selectionToolbarHidden() const {
        return m_uiHost.selectionToolbarHidden();
    }
    void showSelectionToolbar();
    void raiseSelectionToolbar();
    void destroyUiResources();

    [[nodiscard]] QVector<QWidget*>
    visibleRecaptureWindows(const ScreenshotDisplaySession& displaySession) const;

    [[nodiscard]] QVector<std::uintptr_t>
    excludedHwnds(const ScreenshotDisplaySession& displaySession) const override;

  private:
    void clearOverlayCanvas(ScreenshotOverlayWindow* overlay) const;
    void detachOverlayTransientUi(ScreenshotOverlayWindow* overlay);
    void flushDeferredOverlayMaintenance(const ScreenshotDisplaySession& displaySession);

    ScreenshotOverlayUiHost m_uiHost;
    QPointer<CanvasStatusReadout> m_scrollingMoveHint;
    QPoint m_colorPickerInitialCursorGlobalPosition;
    ScreenshotOverlayPool m_overlayPool;
    ScreenshotOverlayCanvasPresenter m_canvasPresenter;
    bool m_overlayMaintenancePending = false;
    quint64 m_presentationRevision = 0;
};

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTOVERLAYCOORDINATOR_H
