#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTFLOATINGTOOLPALETTEWINDOW_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTFLOATINGTOOLPALETTEWINDOW_H

#include "snow_shot/presentation/screenshottoolpalette.h"
#include "snow_shot/platform/windowpresentation.h"

#include <QByteArray>
#include <QHash>
#include <QPoint>
#include <QPointF>
#include <QPointer>
#include <QRect>
#include <QSize>
#include <QWidget>

class QEvent;
class QHideEvent;
class QPaintEvent;
class QScreen;
class QShowEvent;
class QWheelEvent;
class ScreenshotToolPaletteHost;
class ScreenshotFloatingToolPaletteWindowTestAccess;

namespace adqt::widgets {
struct AdDpiStableWindowDiagnostics;
class AdControlScaleScope;
class AdDpiStableWindowController;
} // namespace adqt::widgets

class ScreenshotFloatingToolPaletteWindow : public QWidget {
    Q_OBJECT

  public:
    explicit ScreenshotFloatingToolPaletteWindow(const ScreenshotToolPalette::Options& options,
                                                 QWidget* parent = nullptr,
                                                 bool attachToMacOwner = true);
    ~ScreenshotFloatingToolPaletteWindow() override;

    ScreenshotToolPalette* palette() const;
    ScreenshotToolPaletteHost* paletteHost() const;
    void setOwnerWindow(QWidget* owner);
    void setTransientOwnerWindow(QWidget* owner);
    void setAlwaysOnTop(bool enabled);
    // Preserve the physical baseline when adopting a display reached by native
    // dragging; new capture-region placement normally establishes a new baseline.
    void setPlacementContext(QScreen* screen, const QRect& logicalBounds,
                             const QRect& physicalBounds = QRect(),
                             bool preservePhysicalSize = false);
    void setStyleToolbarAboveMain(bool above);
    [[nodiscard]] bool styleToolbarAboveMain() const {
        return m_styleToolbarAboveMain;
    }
    void prepareForDisplay();
    // Detach the visible frame even when buffer release must wait for export.
    void hideForSurfaceRelease();
    // End a capture without rebuilding a reusable hidden raster window.
    void releasePresentationBuffers();
    // Retire the platform window and backing store while keeping the reusable
    // widget and palette graph alive.
    void releaseNativeSurface();
    // Recreate a surface retired by releaseNativeSurface(). The toolbar remains
    // hidden until its owner explicitly shows it.
    void restoreNativeSurface();
    void resetPhysicalSizeInvariant();
    void moveContentTo(const QPoint& position);
    QPoint contentPosition() const;
    QRect occupiedContentRect() const;
    QRect visualContentRect() const;
    QRect fullContentRect() const;
    QRect bottomPlacementContentRect() const;
    QRect topPlacementContentRect() const;
    QRect topRightMainToolbarContentRect() const;
    ScreenshotToolbarPlacementSnapshot placementSnapshot() const;
    QSize contentSizeHint() const;
    QSize windowSizeHint() const;
    bool containsInteractiveGlobalPoint(const QPoint& globalPosition) const;
    bool stepStrokeWidth(int direction);
    bool stepSelectionOpacity(int direction);
    bool stepSpotlightOpacity(int direction);
    bool stepFilterIntensity(int direction);
    bool stepBrushFilterStrokeWidth(int direction);
    bool stepWatermarkFontSize(int direction);
    void cancelDrag();
    bool physicalDragActive() const;
    adqt::widgets::AdDpiStableWindowDiagnostics dpiTransitionDiagnostics() const;

  signals:
    void visibleContentChanged();
    void dragFinished();
    void dpiScaleCommitCompleted();

  public:
    QPoint constrainedContentPosition(const QPoint& position) const;
    QPointF constrainedContentPosition(const QPointF& position) const;

  protected:
    bool event(QEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;
    bool nativeEvent(const QByteArray& eventType, void* message, qintptr* result) override;
    void hideEvent(QHideEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;

    void beginKeyboardFocusInteraction(QWidget* editor);
    void endKeyboardFocusInteraction(QWidget* editor = nullptr);
    void setPaletteScaleMultiplier(qreal multiplier);
    [[nodiscard]] qreal paletteScaleMultiplier() const;
    // Apply ownership to existing surfaces without materializing either window.
    static void applyTransientOwnerWindow(QWidget* window, QWidget* owner);

  private:
    void prepareForSurfaceRelease();
    void updatePaletteGeometryForVisibleContent();
    void refreshPaletteWindow(bool forceRepaint = false);
    bool handleNativeHitTest(void* message, qintptr* result) const;
    bool isPointInInteractiveContent(const QPoint& localPosition) const;
    void handlePaletteContentChange();
    bool applyPlacementScreen();
    void ensureReferenceDevicePixelRatio();
    void syncPalettePhysicalScale();
    void refreshStablePhysicalWindowSize();
    void refreshGeometryForVisibleContent(bool preserveContentPosition, bool forceRepaint = false);
    bool commitGeometryUpdate(bool preserveContentPosition);
    QRect mainToolbarContentRect() const;
    void updateMainToolbarPositionSnapshot();
    qreal currentWindowDevicePixelRatio() const;
    qreal targetDevicePixelRatio() const;
    void beginPaletteDrag(const QPoint& globalPosition);
    void beginPaletteDragAtPhysicalPosition(const QPoint& globalPosition,
                                            const QPointF& physicalPosition);
    void updatePaletteDrag(const QPoint& globalPosition);
    bool updatePaletteDragAtPhysicalPosition(const QPoint& globalPosition,
                                             const QPointF& physicalPosition);
    void moveContentDuringDrag(const QPoint& position);
    void applyContentGeometry(const QPoint& position, const QSize& windowSize);
    void finishPaletteDrag(bool emitFinished);
    bool handleToolbarWheel(QWheelEvent* event, const QWidget* receiver);
    void applyWindowAttributes();
    void updateWindowMask();
    void registerMaterializedScope(QWidget* scope);
    void prewarmScopeIcons(QWidget* scope);
    enum class KeyboardFocusRelease { FocusOut, EditingFinished };
    bool registerKeyboardEditor(QWidget* scope, QWidget* editor);
    void queueKeyboardFocusRelease(QWidget* editor, KeyboardFocusRelease reason);
    void syncWindowHints();
    QSize fixedWindowSizeHint() const;
    QPoint contentOffset() const;
    QPointF dragPositionForEvent(const QPoint& globalPosition) const;
    QPointF dragPositionForEvent(const QPoint& globalPosition,
                                 const QPointF& physicalPosition) const;

    ScreenshotToolPaletteHost* m_paletteHost = nullptr;
    adqt::widgets::AdDpiStableWindowController* m_dpiController = nullptr;
    QRect m_movementLogicalBounds;
    QRect m_movementPhysicalBounds;
    QPoint m_lastRequestedContentPosition;
    QPointF m_lastDragPosition;
    QPointF m_dragContentPosition;
    QPoint m_lastMainToolbarGlobalTopLeft;
    QPointer<QScreen> m_placementScreen;
    QPointer<QWidget> m_transientOwnerWindow;
    snow_shot::platform::RasterWindowPresentation m_windowPresentation{*this};
    QPointer<QWidget> m_keyboardFocusEditor;
    QHash<QWidget*, QPointer<QWidget>> m_keyboardEditorScopes;
    quint64 m_keyboardFocusInteractionGeneration = 0;
    qreal m_referenceDevicePixelRatio = 0.0;
    qreal m_committedWindowDevicePixelRatio = 0.0;
    qreal m_paletteScaleMultiplier = 1.0;
    // The fixed native frame is larger than the visible rows.  Keep the rows
    // at the frame's top edge for the normal arrangement and at its bottom
    // edge when the secondary row is above the main toolbar.
    bool m_styleToolbarAboveMain = false;
    qreal m_lastAppliedWindowDevicePixelRatio = 0.0;
    QSize m_lastAppliedWindowSize;
    QPoint m_lastAppliedContentOffset;
    QRect m_lastAppliedMainToolbarContentRect;
    bool m_draggingPalette = false;
    bool m_lastRequestedContentPositionValid = false;
    bool m_lastMainToolbarGlobalTopLeftValid = false;
    bool m_processingNativeDpiChange = false;
    bool m_keyboardFocusInteractionActive = false;
    bool m_applyingWindowHints = false;
    bool m_geometryCommitActive = false;
    bool m_geometryUpdatePending = false;
    bool m_pendingPreserveContentPosition = false;
    bool m_pendingForceRepaint = false;

#if defined(SNOW_SHOT_TEST_HOOKS)
    qreal m_testWindowDevicePixelRatio = 0.0;
    quint64 m_paletteGeometryRefreshCount = 0;
    quint64 m_windowResizeOrReanchorCount = 0;
    quint64 m_coalescedGeometryRequestCount = 0;
    quint64 m_committedGeometryPassCount = 0;
#endif

    friend class ScreenshotFloatingToolPaletteWindowTestAccess;
};

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTFLOATINGTOOLPALETTEWINDOW_H
