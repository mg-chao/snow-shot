#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTOVERLAYWINDOW_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTOVERLAYWINDOW_H

#include "snow_shot/presentation/mouseoperationinput.h"
#include "snow_shot/presentation/screenshotscrollingtypes.h"
#include "snow_shot/platform/windowpresentation.h"

#include <QColor>
#include <QJsonObject>
#include <QPointer>
#include <QRectF>
#include "snow_shot/image/screenshotregiongeometry.h"
#include <QWidget>

#include <memory>
#include <optional>

class QEvent;
class CanvasStatusReadout;
class QImage;
class QKeyEvent;
class QMouseEvent;
class QPaintEvent;
class QRectF;
class QResizeEvent;
class QScreen;
class QWheelEvent;
class SnowCanvasWidget;
class ScreenshotCanvasRenderer;
class ScreenshotOcrPresentation;
class ScreenshotOverlayEventSink;
class ScreenshotOverlayFramePresenter;
class ScreenshotScrollingThumbnailWidget;
class ScreenshotRegionTypeControl;
struct ScreenshotSelectionVisualState;

struct ScreenshotImageSource;

#if defined(SNOW_SHOT_BENCH_INTERNALS)
enum class ScreenshotBackingStorePreparationMode { Disabled, AllocationOnly, PageTouch };

struct ScreenshotBackingStorePreparationCounters {
    quint64 allocationRequests = 0;
    quint64 pageTouchSlices = 0;
    quint64 touchedBytes = 0;
    quint64 pageWrites = 0;
    quint64 maximumSliceBytes = 0;
    quint64 completedPreparations = 0;
    quint64 canceledPreparations = 0;
};
#endif

class ScreenshotOverlayWindow final : public QWidget {
    Q_OBJECT

  public:
    explicit ScreenshotOverlayWindow(ScreenshotOverlayEventSink& eventSink,
                                     SnowCanvasWidget* canvas, QWidget* parent = nullptr);
    ~ScreenshotOverlayWindow() override;

    SnowCanvasWidget* canvas() const {
        return m_canvas;
    }
    void confirmPendingCanvasDrag();
    // Display coordinates describe the canvas, independently of native frame padding.
    void setCaptureGeometry(const QRect& displayGeometry);
    [[nodiscard]] QRect captureGeometry() const;
    [[nodiscard]] QPoint canvasLocalPosition(const QPoint& globalPosition) const;
    void setScreenshotImage(QImage image, const QRectF& canvasRect);
    void setScreenshotImageSource(ScreenshotImageSource source, const QRectF& damage = {});
    void setScreenshotImageSource(ScreenshotImageSource source, const QRectF& damage,
                                  const ScreenshotImageSource& samplingSource);
    void setScreenshotMaskVisible(bool visible);
    void setScreenshotSelectionBorderColor(const QColor& color);
    void setScreenshotMaskColor(const QColor& color);
    void setScreenshotGuideLines(const QPointF& cursorPosition, const QColor& cursorColor,
                                 const QColor& monitorCenterColor);
    void setSelectionCenterGuideLineColor(const QColor& color);
    void setSelectionGridGuide(const QRectF& bounds, const QColor& color);
    [[nodiscard]] QRectF screenshotSelection() const;
    [[nodiscard]] std::optional<QPointF> selectionGuideCenter() const;
    void clearScreenshotGuideLines();
    void setScreenshotSelection(const QRectF& selection, bool handlesVisible, int cornerRadius,
                                int shadowWidth = 0,
                                const QColor& shadowColor = QColor(0x33, 0x33, 0x33),
                                bool selectionToolbarHovered = false);
    void setScreenshotSelectionState(const ScreenshotSelectionVisualState& state);
    void setRegionTypeControlVisible(bool visible, ScreenshotRegionType type,
                                     const QRectF& selectionGlobal = {},
                                     const QPointF& cursorGlobal = {});
    void setSelectionDraft(const QPainterPath& path, const QVector<QPointF>& vertices);
    void clearScreenshotSelection();
    [[nodiscard]] bool hasScreenshotSelection() const;
    [[nodiscard]] bool screenshotSelectionHandlesVisible() const;
    void setScreenshotSelectionBorderVisible(bool visible);
    [[nodiscard]] bool screenshotSelectionBorderVisible() const;
    void setScreenshotOcrBackground(std::shared_ptr<ScreenshotOcrPresentation> presentation);
    void setScreenshotOcrFilteredImage(QImage image, const QRectF& canvasRect);
    void clearScreenshotOcrBackground();
    void setScreenshotOcrVisible(bool visible);
    void setHistoryLoadingVisible(bool visible);
    void resetScreenshotRendering();
    void commitInitialSelectionCursor();
    void setCanvasClearBackgroundEnabled(bool enabled);
    [[nodiscard]] QJsonObject scrollingDiagnostics() const;
    void setScrollingCaptureMode(bool enabled, const QRectF& viewport = {});
    [[nodiscard]] QRect initialScrollingThumbnailGeometry(const QRect& localSelection,
                                                          ScreenshotScrollingRecognitionMode mode,
                                                          const QSize& viewportSize) const;
    void beginScrollingThumbnail(
        const QRect& localSelection,
        ScreenshotScrollingRecognitionMode mode = ScreenshotScrollingRecognitionMode::Vertical,
        const QSize& captureViewportSize = {}, ScreenshotScrollingCropMapper cropMapper = {});
    void updateScrollingThumbnail(const ScreenshotScrollingPreviewUpdate& preview,
                                  ScreenshotScrollingTrimRange trim);
    void reanchorScrollingThumbnail(const QRect& localSelection);
    void clearScrollingThumbnail();
    [[nodiscard]] QWidget* scrollingThumbnailWindow() const;
    [[nodiscard]] ScreenshotScrollingTrimRange scrollingThumbnailTrim() const;
    void setScrollingTrimRange(ScreenshotScrollingTrimRange trim);
    void setScrollingResultPreview(const QImage& image, const QRectF& canvasRect,
                                   bool showStatus = true,
                                   const ScreenshotScrollingCropGuides& cropGuides = {});
    // Repaint the cleared surface before the controller resumes capture.
    void clearScrollingResultPreview();
#if defined(SNOW_SHOT_BENCH_INTERNALS)
    [[nodiscard]] quint64 transparentClearCountForTesting() const;
    [[nodiscard]] ScreenshotCanvasRenderer* screenshotRendererForTesting() const;
    void setBackingStorePreparationModeForTesting(ScreenshotBackingStorePreparationMode mode);
    void resetBackingStorePreparationCountersForTesting();
    [[nodiscard]] ScreenshotBackingStorePreparationCounters
    backingStorePreparationCountersForTesting() const;
    [[nodiscard]] bool isBackingStorePreparationPendingForTesting() const;
    [[nodiscard]] bool hasValidFullPreparationSampleForTesting() const {
        const auto& counters = m_backingStorePreparationCounters;
        return m_backingStorePreparationComplete && counters.completedPreparations == 1 &&
               counters.canceledPreparations == 0 && counters.touchedBytes > 0;
    }
#endif
    // Allocate hidden raster pixels and fault in their pages in bounded event-loop slices.
    // Preparation never paints the screenshot, shows the window, or flushes its store.
    void prepareBackingStore();
    void cancelBackingStorePreparation();
    void warmPresentationSurface();
    void showPreparedFrame(bool deferFirstPaint = false);
    // A reservation covers deferred reveal and focus. A retired surface rejects all
    // reservations until the pool restores it for another capture.
    [[nodiscard]] quint64 beginPresentation();
    [[nodiscard]] quint64 presentationGeneration() const;
    [[nodiscard]] bool isPresentationCurrent(quint64 generation) const;
    [[nodiscard]] bool showPreparedFrameForPresentation(quint64 generation,
                                                        bool deferFirstPaint = false);
    void setVisible(bool visible) override;
    // End input and painting before hiding. Export may still need the renderer.
    void hideForCaptureEnd();
    // Drop the frame and raster pixels, retaining the native window where supported.
    void releasePresentationBuffers();
    // Pool eviction must also destroy the native window before deferred deletion.
    void releaseNativeSurface();
    // Low-priority prewarming lets input run before rebuilding a retired native window.
    void prewarmNativeSurface();
    // Enable painting and create a native window only if one is missing.
    void restoreNativeSurface();

  signals:
    void scrollingThumbnailHoverChanged(const QRect& sourceRect,
                                        std::optional<int> draggedBoundary);
    void scrollingThumbnailTrimBoundaryMoved(ScreenshotScrollingTrimEdge edge, int position);

  protected:
    bool event(QEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    bool nativeEvent(const QByteArray& eventType, void* message, qintptr* result) override;
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

  private:
    bool forwardCanvasInputEvent(QEvent* event);
    bool handleCanvasEvent(QEvent* event);
    bool handleCanvasKeyPress(QKeyEvent* event);
    bool handleCanvasMouseEvent(QMouseEvent* event);
    bool handleCompletionPointer(QMouseEvent* event, bool deferSelection = false);
    struct CompletionPress {
        snow_shot::mouse::Press gesture;
        std::optional<QPointF> selectionOrigin;
    };
    snow_shot::mouse::ClickSequence m_clickSequence;
    std::optional<CompletionPress> m_completionPress;
    bool handleCanvasWheel(QWheelEvent* event);
    bool dispatchHandledMouseEvent(QMouseEvent* event);
    void initializeScreenshotSurface();
    void layoutRegionTypeControl();
    void layoutScrollingThumbnail();
    void updateScrollingInputTransparency();
    void updateScrollingResultPreviewReadout();
    void retirePresentation();
    void prepareForSurfaceRelease();
    void prepareForSurfaceRestore();
    void continueBackingStorePreparation(quint64 generation);
    void postBackingStorePreparation();

    ScreenshotOverlayEventSink& m_eventSink;
    QMargins m_captureFrameMargins;
    SnowCanvasWidget* m_canvas = nullptr;
    const QEvent* m_forwardedCanvasInputEvent = nullptr;
    bool m_forwardedCanvasInputGenuine = false;
    ScreenshotRegionTypeControl* m_regionTypeControl = nullptr;
    ScreenshotScrollingThumbnailWidget* m_scrollingThumbnail = nullptr;
    CanvasStatusReadout* m_scrollingResultPreviewReadout = nullptr;
    std::unique_ptr<ScreenshotOverlayFramePresenter> m_framePresenter;
    std::unique_ptr<ScreenshotCanvasRenderer> m_screenshotRenderer;
    QRect m_scrollingThumbnailAnchor;
    QRectF m_scrollingResultPreviewCanvasRect;
    bool m_scrollingResultPreviewStatusVisible = false;
    ScreenshotScrollingRecognitionMode m_scrollingThumbnailMode =
        ScreenshotScrollingRecognitionMode::Vertical;
    bool m_scrollingCaptureMode = false;
    bool m_canvasContentWasVisible = true;
    bool m_canvasClearBackgroundWasEnabled = true;
    bool m_canvasInteractionWasEnabled = true;
    enum class PresentationState { Ready, Prewarming, Active, Retired };
    PresentationState m_presentationState = PresentationState::Ready;
    quint64 m_presentationGeneration = 0;
    bool m_showingPreparedFrame = false;
    snow_shot::platform::RasterWindowPresentation m_windowPresentation{*this};
    quint64 m_backingStorePreparationGeneration = 0;
    QSize m_backingStorePreparationSize;
    QPointer<QScreen> m_backingStorePreparationScreen;
    qreal m_backingStorePreparationDevicePixelRatio = 0.0;
    WId m_backingStorePreparationNativeId = 0;
    qsizetype m_backingStorePreparationNextByte = 0;
    bool m_backingStorePreparationActive = false;
    bool m_backingStorePreparationAllocated = false;
    bool m_backingStorePreparationComplete = false;
#if defined(SNOW_SHOT_BENCH_INTERNALS)
    quint64 m_transparentClearCount = 0;
    ScreenshotBackingStorePreparationMode m_backingStorePreparationMode =
        ScreenshotBackingStorePreparationMode::PageTouch;
    ScreenshotBackingStorePreparationCounters m_backingStorePreparationCounters;
#endif
};

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTOVERLAYWINDOW_H
