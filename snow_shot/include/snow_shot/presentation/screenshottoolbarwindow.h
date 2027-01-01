#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTTOOLBARWINDOW_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTTOOLBARWINDOW_H

#include "snow_shot/presentation/screenshotselectiondisplayunit.h"
#include "snow_shot/presentation/screenshotfloatingtoolpalettewindow.h"
#include "snow_shot/presentation/screenshottoolpalette.h"
#include "snow_shot/storage/settingsadapters.h"

#include <QRect>
#include <memory>

class QEnterEvent;
class QScreen;
class ScreenshotToolbarCommandSink;

class ScreenshotToolbarWindow final : public ScreenshotFloatingToolPaletteWindow {
    Q_OBJECT

  public:
    explicit ScreenshotToolbarWindow(
        ScreenshotToolbarCommandSink& commands,
        std::shared_ptr<snow_shot::presentation::toolbar_layout::ToolbarStackState> actionStacks =
            {},
        QWidget* parent = nullptr);
    void resetForNewCapture();
    void setToolbarSize(const QString& size);
    void setToolbarLayout(const snow_shot::storage::ScreenshotToolbarLayout& layout);
    void setActionToolsLayout(const snow_shot::storage::ScreenshotToolbarLayout& layout);
    void setScrollingScreenshotMode(bool enabled);
    void setActiveTool(ScreenshotToolPalette::Tool tool);
    void setScreenshotRegionType(ScreenshotRegionType type);
    void setSelectionBackgroundOpacityState(int percent, bool available);
    void setSelectionBackgroundBlurPercent(int percent);
    void setLayoutCompactionState(ScreenshotLayoutCompaction options, bool available,
                                  bool canvasUsesPoints);
    void setSelectionDisplayUnit(ScreenshotSelectionDisplayUnit unit);
    void setRecaptureBusy(bool busy);
    void synchronizeCursorState();
    [[nodiscard]] bool activateDrawingShortcut(const QString& toolId);
    void restoreRememberedDrawingTool();
    void suppressRememberedDrawingTool();
    void setHistoryState(const SnowCanvasHistoryState& state);
    void setStyleToolbarState(const SnowCanvasStyleToolbarState& state);
    void setWatermarkConfig(const SnowCanvasWatermarkConfig& config);
    void setSpotlightConfig(const SnowCanvasSpotlightConfig& config);
    void setRecognitionEnabled(bool enabled);
    void setPlacementContext(QScreen* screen, const QRect& logicalBounds,
                             const QRect& physicalBounds = QRect(), bool preserveSurface = false);
    void setMovementBounds(const QRect& logicalBounds, const QRect& physicalBounds = QRect());
    void resetPositionForSelection(const QPoint& position);

  protected:
    void enterEvent(QEnterEvent* event) override;

  private:
    void initializePalette();
    void connectToolCommands(ScreenshotToolPalette& toolPalette);
    void connectActionCommands(ScreenshotToolPalette& toolPalette);
    void connectStyleCommands(ScreenshotToolPalette& toolPalette);
    void connectSequenceNumberCommands(ScreenshotToolPalette& toolPalette);
    void connectScrollingScreenshotCommands(ScreenshotToolPalette& toolPalette);

    void synchronizeJumpToTranslationPageSetting();

    ScreenshotToolbarCommandSink& m_commands;
    QRect m_movementLogicalBounds;
    QRect m_movementPhysicalBounds;
    QScreen* m_placementScreen = nullptr;
    bool m_manuallyDragged = false;
    bool m_rememberedDrawingToolRestorePending = true;
};

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTTOOLBARWINDOW_H
