#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTOVERLAYUIHOST_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTOVERLAYUIHOST_H

#include "snow_shot/presentation/screenshotselectiondisplayunit.h"
#include "snow_shot/presentation/screenshotcursorpatch.h"
#include "snow_shot/presentation/screenshotshortcuthints.h"

#include <QColor>
#include <QImage>
#include <QMetaObject>
#include <QObject>
#include <QObjectCleanupHandler>
#include <QPoint>
#include <QPointF>
#include <QPointer>
#include <QRect>
#include <QRectF>
#include <memory>

namespace snow_shot::presentation::toolbar_layout {
class ToolbarStackState;
}

class ScreenshotColorPickerWindow;
class ScreenshotOverlayWindow;
class ScreenshotSelectionToolbarCommandSink;
class ScreenshotSelectionToolbarWidget;
class ScreenshotToolbarCommandSink;
class ScreenshotToolbarWindow;
class SnowCanvasWidget;

class ScreenshotOverlayUiHost final : public QObject {
  public:
    ScreenshotOverlayUiHost();
    ~ScreenshotOverlayUiHost() override;

    void setToolbarCommandSinks(ScreenshotToolbarCommandSink& toolbarCommands,
                                ScreenshotSelectionToolbarCommandSink& selectionToolbarCommands);

    ScreenshotToolbarWindow* ensureToolbar();
    ScreenshotToolbarWindow* toolbar() const;
    void rememberToolbarAction(const QString& itemId);
    void attachToolbarToOverlay(ScreenshotOverlayWindow* overlay);
    void undoCanvasEdit();
    void redoCanvasEdit();
    ScreenshotSelectionToolbarWidget* selectionToolbar() const;
    void attachSelectionToolbarToOverlay(ScreenshotOverlayWindow* overlay);
    void createColorPicker();
    void prepareColorPickerSurface(ScreenshotOverlayWindow* overlay);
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
    void hideColorPickerForOverlay(ScreenshotOverlayWindow* overlay) const;
    [[nodiscard]] bool colorPickerBelongsToOverlay(const ScreenshotOverlayWindow* overlay) const;
    [[nodiscard]] bool screenshotUiContainsGlobalPoint(const QPoint& position) const;
    void updateShortcutHints(ScreenshotOverlayWindow* overlay,
                             const ScreenshotShortcutHintContext& context, qreal opacity,
                             const QRectF& selectionGlobal, const QPoint& cursorPosition);
    void updateShortcutHintPointer(ScreenshotOverlayWindow* overlay, const QPoint& cursorPosition);
    void hideShortcutHints();
    [[nodiscard]] bool stepToolbarStrokeWidth(int direction);
    [[nodiscard]] bool stepToolbarSelectionOpacity(int direction);
    [[nodiscard]] bool stepToolbarSpotlightOpacity(int direction);
    [[nodiscard]] bool stepToolbarFilterIntensity(int direction);
    [[nodiscard]] bool stepToolbarBrushFilterStrokeWidth(int direction);
    [[nodiscard]] bool stepToolbarWatermarkFontSize(int direction);
    void resetToolbarForNewCapture();
    void hideForCaptureEnd();
    void hideToolbar();
    void releaseToolbarPresentationBuffers();
    void showToolbar();
    void hideSelectionToolbar();
    void setSelectionToolbarHidden(bool hidden);
    [[nodiscard]] bool selectionToolbarHidden() const {
        return m_selectionToolbarHidden;
    }
    void showSelectionToolbar();
    void raiseSelectionToolbar();
    void detachOverlayTransientUi(ScreenshotOverlayWindow* overlay);
    void destroyUiResources();

  protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

  private:
    void raiseColorPickerAboveToolbar();

    ScreenshotToolbarCommandSink* m_toolbarCommands = nullptr;
    ScreenshotSelectionToolbarCommandSink* m_selectionToolbarCommands = nullptr;
    QObjectCleanupHandler m_ownedWidgets;
    QPointer<ScreenshotToolbarWindow> m_toolbar;
    std::shared_ptr<snow_shot::presentation::toolbar_layout::ToolbarStackState> m_actionStacks;
    QPointer<SnowCanvasWidget> m_toolbarStyleCanvas;
    QMetaObject::Connection m_toolbarStyleConnection;
    QPointer<QObject> m_toolbarStyleBinding;
    QMetaObject::Connection m_toolbarHistoryConnection;
    QMetaObject::Connection m_toolbarStylePopupBeginConnection;
    QMetaObject::Connection m_toolbarStylePopupEndConnection;
    QPointer<ScreenshotSelectionToolbarWidget> m_selectionToolbar;
    QPointer<ScreenshotColorPickerWindow> m_colorPicker;
    QPointer<QWidget> m_shortcutHints;
    QColor m_colorPickerCenterGuideLineColor = QColor(0, 0, 0, 0);
    bool m_adaptiveGuideColors = true;
    bool m_selectionToolbarHidden = false;
};

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTOVERLAYUIHOST_H
