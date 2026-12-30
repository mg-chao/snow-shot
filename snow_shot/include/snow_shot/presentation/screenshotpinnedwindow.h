#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTPINNEDWINDOW_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTPINNEDWINDOW_H

#include "snow_shot/platform/openwith.h"
#include "snow_shot/presentation/screenshotrecognitioncopy.h"
#include "snow_shot/presentation/mouseoperationinput.h"
#include "snow_shot/presentation/screenshotexporttasks.h"
#include "snow_shot/app/editionfeatures.h"
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
#include "snow_shot/presentation/screenshotclipboardformularenderer.h"
#endif

#include "snow_draw_qt/snow_canvas_runtime.h"
#include "snow_shot/presentation/pinnedsurface.h"
#include "snow_shot/presentation/screenshotclipboardcontent.h"
#include "snow_shot/presentation/screenshotclipboardservice.h"
#include "snow_shot/presentation/screenshotexportcoordinator.h"
#include "snow_shot/presentation/screenshotimagesource.h"
#include "snow_shot/presentation/screenshotpinnedimagesnapshot.h"
#include "snow_shot/image/screenshotanimationsource.h"
#include "snow_shot/presentation/screenshotwheelinput.h"
#include "snow_shot/presentation/screenshotrecognitionresults.h"
#include "snow_shot/presentation/screenshotrecognitionfileexport.h"
#include "snow_shot/presentation/screenshotresultcompositor.h"
#include "snow_shot/shortcuts/shortcutbinding.h"
#include "snow_shot/storage/pinnedwindowtypes.h"
#include "snow_shot/storage/pinnedimageexportoptions.h"
#include "snow_shot/storage/pinnedwindowplacement.h"
#include "snow_shot/presentation/screenshottextannotation.h"
#include "snow_shot/presentation/screenshottextannotationrenderer.h"

#include <QByteArray>
#include <QJsonObject>

#include <QColor>
#include <QDeadlineTimer>
#include <QImage>
#include <QMap>
#include <QMetaObject>
#include <QPoint>
#include <QPointer>
#include <QRect>
#include <QRectF>
#include <QSize>
#include <QString>
#include <QTransform>
#include <QWidget>

#include <memory>
#include <optional>
#include <utility>
#include <functional>
#include <variant>
#include <vector>

Q_MOC_INCLUDE("snow_shot/presentation/screenshotexportartifact.h")

template <typename T> class QFutureWatcher;

namespace adqt::widgets {
class AdButton;
class AdContextMenu;
class AdModal;
class AdSlider;
class AdMessageHandle;
} // namespace adqt::widgets
namespace snow_shot::presentation {
struct ImageEditingSource;
class WindowShortcutManager;
class PinnedWindowGroupManager;
enum class PinnedBatchScope;
class PinnedWindowSelectionController;
class PinnedWindowPlatform;
class PinnedWindowStackingCoordinator;
class LiveWindowSource;
} // namespace snow_shot::presentation
namespace snow_shot::platform {
class PhysicalCursor;
} // namespace snow_shot::platform

class QAction;
class QActionGroup;
class QFrame;
class QLabel;
class CanvasStatusReadout;
class QCloseEvent;
class QContextMenuEvent;
class QEvent;
class QHideEvent;
class QDragEnterEvent;
class QDragMoveEvent;
class QDragLeaveEvent;
class QDropEvent;
class QKeyEvent;
class QMouseEvent;
class ScreenshotQuickTextAnnotationToolbar;
class QMoveEvent;
class QResizeEvent;
class QScreen;
class QShowEvent;
class QTimer;
class QVariantAnimation;
class QWheelEvent;
class SnowCanvasWidget;
class ScreenshotCanvasRenderer;
class ScreenshotOcrPresentation;
class ScreenshotOcrRecognitionPort;
class ScreenshotQrRecognitionPort;
class SnowShotApiClient;
class ScreenshotRecognitionWindow;
class ScreenshotRecognitionSessionController;
class ScreenshotPinnedEditController;
class ScreenshotFloatingToolPaletteWindow;
class ScreenshotExportArtifact;
class ScreenshotExportSource;
struct ScreenshotPinnedViewportExportSource;
class ScreenshotPrintService;
class ScreenshotAirDropService;
struct ScreenshotExportImageResult;
class ScreenshotPinnedDragExport;
class ScreenshotAnimationPlayback;
class ScreenshotPinnedHideToTopController;
class ScreenshotPinnedControlsPresence;
struct ScreenshotPinnedShakeGesture;
class ScreenshotPinnedNativeGeometryController;
class ScreenshotPinnedAccessibility;
class QTextDocument;
class QAbstractButton;

// GUI-thread MIME access. Native snapshots retain platform-specific image formats.
class ScreenshotPinnedClipboard {
  public:
    virtual ~ScreenshotPinnedClipboard() = default;
    virtual const QMimeData* mimeData() const = 0;
    virtual std::optional<ScreenshotClipboardContentSnapshot> snapshot(qreal devicePixelRatio) = 0;
    virtual ScreenshotClipboardCommitHandle
    publish(QObject* receiver, std::unique_ptr<QMimeData> data,
            ScreenshotClipboardService::PublicationId id,
            ScreenshotClipboardService::CommitCompletion completion) = 0;
};

struct ScreenshotPinnedRecognitionProviders {
    ScreenshotOcrRecognitionPort* recognition = nullptr;
    ScreenshotQrRecognitionPort* qrRecognition = nullptr;
    SnowShotApiClient* tableRecognition = nullptr;
};

struct ScreenshotRecognitionFileSnapshot;

class ScreenshotPinnedWindow final : public QWidget {
    Q_OBJECT

  public:
    QRectF autoFilterSourceBounds() const {
        return m_cropRect ? visibleCanvasRect() : m_backgroundCanvasRect;
    }
    void requestAutoFilterSource(std::function<void(QImage)> completion);
    [[nodiscard]] const snow_shot::storage::PinnedSourceIdentity& sourceIdentity() const {
        return m_sourceIdentity;
    }
    [[nodiscard]] bool sourcePinAvailable() const {
        return m_sourcePinAvailable && !isClosing();
    }
    [[nodiscard]] QDateTime sourceCreatedUtc() const {
        return m_createdUtc;
    }
    void shakeForAttention();
    [[nodiscard]] bool isLiveWindow() const {
        return m_liveSource != nullptr;
    }
    [[nodiscard]] bool liveFrameAvailable() const;
    Q_INVOKABLE void closeLiveWindow();
    struct OtherWindowsVisibilityResult {
        enum class Action { Hide, Show };
        bool success = false;
        // Includes changing desired visibility for a pending presentation/restore.
        bool changed = false;
        Action action = Action::Hide;
    };
    enum class PresentationPolicy { Activate, PreserveFocus, PersistOnly };
    enum class ReplacementPersistenceResult { Accepted, PendingCreation, Failed };
    using ReplacementPersistenceWriter =
        std::function<ReplacementPersistenceResult(const snow_shot::storage::PinnedWindowRecord&)>;
    // All pins backed by the same store share this object. Resolve retention once
    // per accepted Close batch. Stores without a policy always receive snapshots.
    struct ClosePersistence {
        std::function<bool()> retainClosedWindows;
        std::function<void(const QVector<snow_shot::storage::PinnedWindowRecord>&)> close;
        // Destroy and Close without history remove records before retiring windows.
        std::function<bool(const QVector<QString>&)> remove;
    };
    struct Config {
        PresentationPolicy presentationPolicy = PresentationPolicy::Activate;
        QPointer<snow_shot::presentation::PinnedWindowStackingCoordinator> stackingCoordinator;
        snow_shot::storage::PinnedSourceIdentity sourceIdentity;
        QDateTime sourceCreatedUtc;
        snow_shot::storage::PinnedWindowPlacement placement;
        // Content rectangle in platform units, without the permanent decoration margin.
        // Native platform/controller rectangles include that margin.
        QRect nativeGeometry;
        // The source bitmap includes selection effects. The outline is
        // retained separately for the window decoration and toolbar.
        QRectF canvasSourceRect;
        std::optional<snow_shot::ImageFrame> borderAppearance;
        // Known from a selection's shape or rendered text. Imported images
        // with unknown opacity use their alpha capability conservatively.
        std::optional<bool> checkerboardEnabled;
        std::optional<bool> initialBorderVisible;
        std::optional<bool> initialShadowVisible;
        QSize initialWindowSize;
        QString mouseWheelZoomMode = QStringLiteral("mouse_position");
        ScreenshotImageSource imageSource;
        std::shared_ptr<snow_shot::presentation::LiveWindowSource> liveSource;
        std::shared_ptr<const ScreenshotAnimationSource> animationSource;
        // Identity-transform sRGB view of imageSource; original pixels remain available.
        QImage preparedDisplayImage;
        QImage initialPreparedAnimationFrame;
        QTransform initialPreparedAnimationTransform;
        ScreenshotImageLoader imageLoader;
        ScreenshotPrintService* printService = nullptr;
        ScreenshotAirDropService* airDropService = nullptr;
        snow_shot::platform::OpenWithLauncher openWith = {};
        QScreen* screen = nullptr;
        bool enableEditing = true;
        bool initialAnnotationMode = false;
        bool automaticTextRecognition = !snow_shot::app::edition::isMini;
        std::shared_ptr<QTextDocument> formattedTextDocument;
        QString formattedPlainText;
        qreal formattedTextDevicePixelRatio = 1.0;
        ScreenshotClipboardOriginalContent originalClipboardContent;
        ScreenshotOcrRecognitionPort* recognition = nullptr;
        ScreenshotQrRecognitionPort* qrRecognition = nullptr;
        SnowShotApiClient* tableRecognition = nullptr;
        std::function<ScreenshotPinnedRecognitionProviders()> recognitionProvider;
        ScreenshotRecognitionResults recognitionResults;
        bool recognitionVisible = false;
        bool translationVisible = false;
        QString persistenceId;
        bool restorePersistentState = false;
        int persistedAnimationSpeedPercent = 100;
        bool persistedAnimationPlaying = true;
        double persistedFirstCreationTextDpi = 1.0;
        int persistedOpacityPercent = 100;
        int persistedClickThroughOpacityPercent = 50;
        QSizeF persistedExactInitialWindowSize;
        double persistedScalePercent = 0;
        std::optional<QRectF> persistedCropRect;
        QRectF persistedContentCanvasRect;
        QTransform persistedImageTransform;
        int persistedQuarterTurns = 0;
        bool persistedHideToTopMode = false;
        QRect persistedHideToTopHandleNativeGeometry;
        int persistedHideToTopAccentIndex = -1;
        bool persistedThumbnailMode = false;
        bool persistedClickThroughMode = false;
        bool persistedLockedMode = false;
        bool persistedAlwaysOnTop = true;
        bool persistedShowBorder = true;
        bool persistedShowShadow = false;
        std::optional<snow_shot::storage::PinnedTransparentLayerMode> persistedTransparentLayerMode;
        QRect persistedPreThumbnailNativeGeometry;
        snow_shot::storage::PinnedWindowPlacement persistedPreThumbnailPlacement;
        QByteArray persistedCanvasSession;
        QByteArray persistedRecognitionResults;
        QByteArray persistedTextAnnotations;
        std::optional<snow_shot::storage::PinnedTextType> persistedTextType;
        std::optional<bool> persistedQuickTextSelection;
        bool persistedRecognitionVisible = false;
        bool persistedTranslationVisible = false;
        std::function<void(const snow_shot::storage::PinnedWindowRecord&)> persistenceWriter;
        ReplacementPersistenceWriter replacementPersistenceWriter;
        std::shared_ptr<ClosePersistence> closePersistence;
        std::function<void()> cancelPendingRestore;
        std::function<bool(const snow_shot::storage::PinnedWindowRecord&)> persistenceHider;
        std::function<void()> showAllWindowsRequested;
        std::function<void(const QString&)> hideOtherWindowsRequested;
        std::function<snow_shot::storage::UnpresentedPins(const QString&, const QSet<QString>&)>
            unpresentedGroupPins;
        std::function<bool(const QString&, const snow_shot::storage::UnpresentedPins&)>
            closeUnpresentedPins;
        std::function<OtherWindowsVisibilityResult(const QString&)>
            shakeToggleOtherWindowsRequested;
        snow_shot::storage::PinnedWindowCreationSource creationSource =
            snow_shot::storage::PinnedWindowCreationSource::Other;
        snow_shot::presentation::PinnedWindowGroupManager* groupManager = nullptr;
        QPointer<snow_shot::presentation::PinnedWindowSelectionController> selectionController;
        QString groupId = QStringLiteral("default");
        // Editable document imports seed the model without restoring window preferences.
        QByteArray initialCanvasSession;
        QString initialCanvasTool;
    };

    explicit ScreenshotPinnedWindow(QWidget* parent = nullptr);
    ~ScreenshotPinnedWindow() override;

    bool present(const Config& config, std::function<void(bool, QImage)> completion = {});
    [[nodiscard]] QTransform contentReplacementTransform() const;
    [[nodiscard]] bool animationTransformPending() const;
    bool prewarm(QScreen* screen = nullptr);
    QRect currentNativeGeometry() const;
    [[nodiscard]] snow_shot::storage::PinnedWindowRecord persistenceSnapshot() const;
    void acknowledgePersistedFile(const snow_shot::storage::PinnedWindowRecord& snapshot);
    void initialPersistenceFailed();
    static void showPersistenceFailure(QWidget* owner = nullptr);
    void requestRenderedImageSnapshot(
        std::function<void(ScreenshotPinnedImageSnapshot)> ready,
        ScreenshotPinnedRenderMode mode = ScreenshotPinnedRenderMode::WindowAppearance);
    void requestRenderedImageSnapshot(std::function<void(ScreenshotPinnedImageSnapshot)> ready,
                                      ScreenshotPinnedRenderMode mode,
                                      snow_shot::storage::PinnedImageExportOptions options);
    [[nodiscard]] std::shared_ptr<ScreenshotExportArtifact> fileSaveArtifact();
    void checkpointStorage();
    [[nodiscard]] ScreenshotPinnedImageSnapshot stitchingSnapshot();
    [[nodiscard]] ScreenshotPinnedImageSnapshot splittingSnapshot();
    void suspendStorageWrites();
    void resumeStorageWrites(const QString& oldRoot, const QString& newRoot);
    [[nodiscard]] QString persistenceId() const {
        return m_persistenceId;
    }
    [[nodiscard]] QString groupId() const {
        return m_groupId;
    }
    [[nodiscard]] snow_shot::storage::PinnedTransparentLayerMode transparentLayerMode() const {
        return m_transparentLayerMode.value_or(
            snow_shot::storage::PinnedTransparentLayerMode::Checkerboard);
    }
    [[nodiscard]] QJsonObject automationState() const;
    [[nodiscard]] bool blocksMemoryTrimming() const;
    // Prepare any live pixels before the caller rechecks its revision and applies the update.
    void prepareAutomationUpdate(const QJsonObject& properties,
                                 std::function<void(QImage, QString)> completion);
    [[nodiscard]] bool automationUpdate(const QJsonObject& properties, QString* error,
                                        const QImage& liveFrame = {});
    [[nodiscard]] bool automationAction(const QString& action);
    [[nodiscard]] QJsonObject automationEdit(const QString& action, const QJsonObject& payload,
                                             QString* error);
    [[nodiscard]] bool automationReplaceContent(ScreenshotClipboardContent content);
    [[nodiscard]] std::shared_ptr<ScreenshotExportArtifact>
    automationArtifact(bool original = false, bool viewport = false);
    [[nodiscard]] std::unique_ptr<QMimeData> automationClipboardMimeData(bool original) const;
    bool prepareAutomationClipboard(bool original,
                                    ScreenshotClipboardService::PublicationId publication,
                                    QObject* receiver,
                                    std::function<void(std::unique_ptr<QMimeData>)> ready);
    [[nodiscard]] std::optional<ScreenshotRecognitionFileSnapshot> automationFileSnapshot() const;
    [[nodiscard]] ScreenshotRecognitionResults recognitionSnapshot() const;
    [[nodiscard]] static ScreenshotRecognitionResults
    decodeRecognitionSnapshot(const QByteArray& data);
    [[nodiscard]] static ScreenshotRecognitionResults
    transformedRecognitionSnapshot(ScreenshotRecognitionResults results, const QRectF& sourceRect,
                                   const QSize& sourcePixels, const QTransform& imageTransform,
                                   const QSize& transformedPixels, const QRectF& contentRect);
    [[nodiscard]] ScreenshotClipboardOriginalContent automationOriginalContent() const;
    void cancelAutomationRecognition();
    [[nodiscard]] bool automationWorkflowBusy() const;

    // nullopt means the surface does not belong to a pin. Owned surfaces route
    // through the pin's command so its controls and persisted state stay in sync.
    [[nodiscard]] static std::optional<bool> toggleAlwaysOnTopForSurface(WId id);

  public slots:
    void setAlwaysOnTop(bool enabled);
    void setTransparentLayerMode(snow_shot::storage::PinnedTransparentLayerMode mode);
    void setGroupId(const QString& id);
    void closeForInactiveGroup();
    Q_INVOKABLE bool requestHide();
    bool requestDestroy();
    void retireRemovedWindow();
    void showFromManagement();
    void showPreservingStacking();
    void cancelDeferredInactiveGroupClose();

  public:
    static void setRuntimeBorderWidth(int logicalWidth);
    static void setRuntimeBorderColor(const QColor& color);
    static void setRuntimeBorderActiveColor(const QColor& color);
    static void setRuntimeLockedBorderColor(const QColor& color);
    static void setRuntimeShadowColor(const QColor& color);
    static void setRuntimeShadowActiveColor(const QColor& color);
    static void setRuntimeLockedShadowColor(const QColor& color);
    static void setRuntimeTrayEnabled(bool enabled);

  signals:
    void menuShortcutDisplaysChanged();
    void lockModeChanged();
    void renderedImageSnapshotInvalidated();
    void batchClipboardTextChanged();
    void automationWorkflowStateChanged() const;
    void showMainWindowRequested();
    void splitRequested(const ScreenshotPinnedImageSnapshot& snapshot);
    void imageEditingRequested(const QString& recordId);
    void imageCompressionRequested(const ScreenshotPinnedImageSnapshot& snapshot);
    void imageEditingSnapshotRequested(const snow_shot::presentation::ImageEditingSource& source);
    void imageEditingOutputRequested(const ScreenshotExportSource& source);
    // Destroy and Close without history carry only the removed pin's identity.
    void closingForPersistence(const snow_shot::storage::PinnedWindowRecord& snapshot,
                               snow_shot::storage::PinnedWindowCloseIntent intent);

  private:
    friend class ScreenshotPinnedAccessibility;
    std::unique_ptr<ScreenshotPinnedAccessibility> m_accessibility;
    friend class ScreenshotPinnedEditController;
    friend class ScreenshotPinnedWindowTestAccess;
    friend class ScreenshotLivePinnedWindowTestAccess;
    friend class ScreenshotPinnedBatchSaveSession;
    friend class PinnedWindowWindowsEvents;
    bool m_destroying = false;
    std::shared_ptr<snow_shot::presentation::LiveWindowSource> m_liveSource;
    QWidget* m_liveStatusView = nullptr;
    quint64 m_liveFrameGeneration = 0;
    bool m_livePresentationUpdatePending = false;
    bool m_liveNativePresentation = false;
    bool m_livePresentationConnected = false;
    std::optional<QTransform> m_pendingLiveTransform;
    int m_pendingLiveQuarterTurns = 0;
    bool m_liveSnapshotPending = false;
    friend class snow_shot::presentation::PinnedWindowSelectionController;

    enum class GeometryMutation {
        Move,
        Scale,
        ImageTransform,
        ImageTransformRollback,
        Thumbnail,
        Animation,
        Attention,
        HideToTop,
        ContentReplacement,
    };

    bool event(QEvent* event) override;
    bool nativeEvent(const QByteArray& eventType, void* message, qintptr* result) override;
    void changeEvent(QEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;
    void closeEvent(QCloseEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void setWindowSelected(bool selected);
    void setSelectionResizeBlocked(bool blocked);
    void updateSelectionIndicator();
    void resizeEvent(QResizeEvent* event) override;
    void moveEvent(QMoveEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dragLeaveEvent(QDragLeaveEvent* event) override;
    void dropEvent(QDropEvent* event) override;
    [[nodiscard]] bool acceptsDrop(const QDropEvent& event) const;
    void setFileDragActive(bool active);

    [[nodiscard]] QRectF visibleCanvasRect() const;
    [[nodiscard]] QSizeF scaleReferenceSize() const;
    [[nodiscard]] bool cropSelectionAllowed(std::optional<QPointF> press = {}) const;
    [[nodiscard]] bool cropActionsAllowed() const;
    bool beginCropSelection(const QPointF& nativePosition);
    void updateCropSelection(const QPointF& nativePosition);
    void endCropSelection(bool cancel);
    struct MouseStroke {
        snow_shot::mouse::Press press;
        QPointer<QObject> receiver;
        QPointF nativeOrigin;
        std::optional<QPoint> physicalOrigin;
        std::optional<QPoint> lastPhysicalPosition;
        std::optional<QPoint> physicalRelease;
        std::optional<int> resizeHandle;
        std::optional<QRectF> panOrigin;
        std::optional<quint64> recognitionPressTimestamp;
        bool clearSelection = false;
        bool started = false;
    };
    snow_shot::mouse::ClickSequence m_clickSequence;
    snow_shot::mouse::ClickSequence m_topHandleClickSequence;
    std::optional<MouseStroke> m_mouseStroke;
    bool m_startingMouseDrag = false;
    bool handleMouseOperation(QObject* watched, QEvent* event, bool toolFallback = false,
                              bool topHandle = false);
    bool continueMouseOperation(QMouseEvent& event, const QPointF& local);
    bool beginMouseOperation(QObject* receiver, QMouseEvent& event, const QPointF& local,
                             bool toolFallback, bool topHandle);
    void updateMouseDrag(const QMouseEvent& event, const QPointF& local, bool immediate);
    void updatePhysicalDrag(const QPoint& position, bool immediate);
    void updateGeometryDrag(const QPointF& desktop, std::optional<QPoint> physicalDelta,
                            bool immediate);
    bool startPendingMouseDrag(const QMouseEvent* event);
    void confirmPendingMouseDrag();
    void cancelCropInteraction();
    bool cancelMouseOperation();
    void finishMouseDrag(const QMouseEvent* release);
    bool startMouseDrag(const MouseStroke& stroke, bool released, bool spontaneous);
    void updateCropPan(const QRectF& original, const QPointF& nativeDelta);
    void executeMouseClick(snow_shot::mouse::Action action, const QPoint& global);
    bool setCropCanvasRect(std::optional<QRectF> rect);
    void applyCrop();
    void cancelCrop();
    void cancelCropPreparation();
    bool commitPreparedCrop(const QRect& pixels, QImage original, QImage transformed,
                            const QTransform& transform,
                            std::shared_ptr<const ScreenshotAnimationSource> animation);
    ScreenshotExportJobHandle m_cropJob;
    quint64 m_cropPreparationGeneration = 0;
    [[nodiscard]] QRectF cropSelectionViewRect(const QWidget* target) const;
    void paintCropSelection(QPainter& painter, const QWidget* target) const;
    void updateCropPresentation();
    QSizeF m_exactInitialWindowSize;
    std::optional<QRectF> m_cropRect;
    std::optional<QPointF> m_cropSelectionOrigin;
    QPointF m_cropSelectionEnd;
    QRect m_cropSelectionGeometry;
    QRectF m_cropSelectionCanvas;
    QRectF m_cropSelectionBounds;
    qreal m_cropSelectionScale = 1;
    std::optional<QRectF> m_interactionCropRect;
    QRectF m_interactionCropCanvas;
    QRectF m_liveAppliedCrop;

    void createUi();
    void registerWindowShortcuts();
    void reloadPinnedWindowShortcuts();
    void refreshPinnedShortcutDisplays();
    void refreshMenuShortcutDisplays();
    void refreshSelectionMenuShortcutDisplays(adqt::widgets::AdContextMenu* menu) const;
    void createContextMenu();
    void resetContextMenuActions();
    [[nodiscard]] bool liveCommandAllowed(const QString& command) const;
    [[nodiscard]] QRectF liveSourceViewport() const;
    bool initializeLivePresentation(QString* error = nullptr);
    void scheduleLivePresentation();
    bool synchronizeLivePresentation(QString* error = nullptr);
    bool commitLiveTransform(const QTransform& transform, int quarterTurns);
    void requestLiveTransformFrame();
    void updateLiveState();
    void queueLiveFrame(QImage frame);
    void installLiveFrame(QImage original);
    [[nodiscard]] std::shared_ptr<ScreenshotExportArtifact>
    liveViewportArtifact(bool applyWindowOpacity = true);
    enum class ViewportExportMode {
        Complete,
        RecognitionBackground,
        SourceResolution,
        ImageOutput,
        StandardComposite,
    };
    using ExportOptions = snow_shot::storage::PinnedImageExportOptions;
    void requestViewportSnapshot(ViewportExportMode mode,
                                 std::function<void(ScreenshotPinnedImageSnapshot)> ready,
                                 ExportOptions options);
    [[nodiscard]] ScreenshotExportSource liveExportSource(ExportOptions options, QSize& size);
    void requestLiveSnapshot(std::function<void(QImage, QString)> completion,
                             ViewportExportMode mode, ExportOptions options);
    void convertLiveToImage();
    void splitLiveImage();
    void editLiveImage();
    void finishLiveConversion(QImage image, ExportOptions options = {});
    void stopLiveSource();
    enum class MenuCommand {
        SplitImage,
        ImageEditing,
        ImageCompression,
        ApplyCrop,
        CancelCrop,
        ShowAllWindows,
        HideOtherWindows,
        CloseOtherWindows,
        CloseAllWindows
    };
    [[nodiscard]] bool menuCommandAvailable(MenuCommand command) const;
    bool executeMenuCommand(MenuCommand command);
    bool imageCommandAvailable(const QString& id) const;
    bool executeImageCommand(const QString& id);
    void confirmDestroy();
    enum class CloseCommand {
        Close,
        Destroy,
        CloseOthers,
        CloseAll,
        CloseDisplayed,
        DestroyDisplayed
    };
    struct CloseTargets {
        QList<QPointer<ScreenshotPinnedWindow>> windows;
        QString groupId{};
        snow_shot::storage::UnpresentedPins unpresented{};

        bool isEmpty() const {
            return windows.isEmpty() && unpresented.isEmpty();
        }
    };
    struct CloseBatch;
    void requestCloseCommand(CloseCommand command, bool useSelection = true);
    static QList<QPointer<ScreenshotPinnedWindow>>& livePinnedWindows();
    CloseTargets groupCloseTargets(const QList<QPointer<ScreenshotPinnedWindow>>& keep) const;
    void runCloseBatch(CloseCommand command, const CloseTargets& targets,
                       bool selectionDependent = false);
    bool reuseOrDismissCloseConfirmation(const CloseBatch& next, bool confirm);
    void retranslateCloseConfirmations();
    void rebuildGroupMenu();
    void refreshContextMenuIfVisible();
    void refreshContextMenuForGroup(const QString& groupId);
    void deleteIfInGroup(const QString& groupId);
    void applyRuntimeBorderColor();
    void updateShowMainInterfaceAction();
    void retranslateUi();
    void refreshContextMenu();
    void configureAnimationPlayback(int speedPercent = 100, bool playing = true);
    void updateAnimationSuspension();
    void executeAnimationCommand(const QString& id);
    void acknowledgeAnimationPaint();
    void restorePaintedAnimationTransform();
    [[nodiscard]] bool animatedImage() const;
    void showContextMenu(const QPoint& globalPosition);
    void updateCanvasViewport();
    void updateImageUpscalingMode();
    void updateBorderOutline();
    void updateTransparentLayer();
    void updateChildStackingOrder();
    void updateControlsGeometry();
    void refreshControlsPointerPresence();
    void setControlsPointerInside(bool inside);
    void updateControlsVisibility();
    void updateControlsVisibility(const QSizeF& imageSize);
    void destroyCanvas();
    void closeAfterGeometryFailure();
    using MaterializationCallback = std::function<void(bool)>;
    using PresentationCompletion = std::function<void(bool, QImage)>;
    void requestMaterializedImage(MaterializationCallback callback);
    void finishMaterializedImage(ScreenshotExportTaskResult result);
    void requestFirstContentFramePaint();
    void handleFirstContentFramePainted();
    void finishMaterializationCallbacks(bool succeeded);
    bool installMaterializedImage(QImage image);
    void configureRecognitionTarget();
    void scheduleDeferredPresentationSetup();
    void finishDeferredPresentationSetup(quint64 generation);
    void scheduleAutomaticTextRecognition();
    void finishPresentation(bool succeeded, QImage image = {});
    void commitClipboardPayload(ScreenshotClipboardPayload payload,
                                ScreenshotClipboardService::PublicationId publicationId);
    void ensureEditController();
    void configureEditToolbar(ScreenshotFloatingToolPaletteWindow* toolbarWindow);
    enum class Transition { Animated, Immediate };
    enum class EditResult { Unavailable, PendingExpansion, Applied };
    enum class PendingEdit { None, FirstFrame, Expansion, Confirm };
    bool restoreWindowInput();
    void exitEditingForDisplayMode(bool* deferredExit);
    bool canEnterEditMode() const;
    bool editModeActive() const;
    bool editModeRequested() const;
    bool toggleEditMode();
    EditResult setEditMode(bool enabled, Transition transition = Transition::Animated);
    void cancelPendingEdit();
    void updateDrawingAction();
    void confirmEdit();
    void stopRecognition();
    void configureRecognitionSession();
    ScreenshotRecognitionWindow* ensureRecognitionContent();
    void synchronizeHiddenTextSelection();
    void synchronizeRectangularTextSelection();
    [[nodiscard]] bool backgroundMouseOperationsAllowed(std::optional<QPointF> press) const;
    void synchronizeTextAnnotations(bool bindEmptySource = false);
    void synchronizeQuickTextAnnotationToolbar();
    void destroyQuickTextAnnotationToolbar();
    void clearTextAnnotations();
    void textAnnotationsChanged();
    [[nodiscard]] ScreenshotTextAnnotationRenderSnapshot
    textAnnotationSnapshot(const QTransform& displayedToExportCanvas = {}) const;
    [[nodiscard]] bool copyHiddenTextSelection(bool closeAfter = false);
    void updateOcrPresentation();
    void updateRecognitionContentGeometry();
    void updateOriginalImagePreviewVisibility();
    void beginAuxiliaryWindowInteraction();
    void endAuxiliaryWindowInteraction();
    bool activateRecognitionMode(int mode,
                                 std::optional<Transition> openToolbar = Transition::Animated);
    void toggleTextRecognitionResults();
    void copyRecognizedText();
    void initializeTextSettings(const Config& config);
    void updateTextType(snow_shot::storage::PinnedTextType type);
    void setTextType(snow_shot::storage::PinnedTextType type);
    enum class TextDisplaySource { User, Capture, Restore, Crop };
    void activateSelectedTextResults(TextDisplaySource source = TextDisplaySource::User);
    void scheduleRectangularSelectionPrompt();
    void showRectangularSelectionPrompt();
    void refreshRectangularSelectionPrompt();
    void completePendingTextTranslation();
    void ensureRecognitionProviders();
    void deactivateRecognition();
    void updateRecognitionToolbarState();
    [[nodiscard]] bool recognitionModeAvailable(int mode) const;
    bool activateTextTranslation(Transition transition = Transition::Animated);
    void handleTextEditingRequested();
    void handleTextTranslationRequested();
    void handleTextResetRequested();
    void handleTextSettingsRequested();
    void handleTextFormattingRequested(const QString& value);
    void handleTextPunctuationRequested(const QString& value);
    void handleTableMergeRequested();
    void handleTableSplitRequested();
    void handleTableResetRequested();
    QPointF canvasPositionForViewPosition(const QPointF& position) const;
    bool
    copyEditToolbarContent(bool closeAfter = false,
                           ScreenshotRecognitionCopy intent = ScreenshotRecognitionCopy::Result);
    void copyCurrentAndMaybeClose(bool closeAfter);
    bool scheduleCloseAfterPublication(ScreenshotClipboardService::PublicationId id,
                                       bool closeTask = false);
    void scheduleCloseAfterExport(ScreenshotClipboardService::PublicationId id = 0);
    void publishCopyMime(std::unique_ptr<QMimeData> mime,
                         ScreenshotClipboardService::PublicationId id, bool selectedText = false);
    void copyCurrentViewport();
    using CopyOutputOptions = ScreenshotExportTasks;
    void copyCurrentViewportWithOptions(CopyOutputOptions output, bool closeAfter);
    void copyOriginalContent();
    void copyOriginalImage(ScreenshotClipboardService::PublicationId publicationId);
    void loadImageFile();
    void loadClipboardContent();
    void requestContentReplacement(QStringList paths,
                                   std::optional<ScreenshotClipboardContentSnapshot> snapshot = {},
                                   bool clipboardFormula = false);
    bool replaceContent(ScreenshotClipboardContent content, bool* rejectedByLock = nullptr);
    void finishContentReplacement(ScreenshotClipboardContent content, quint64 generation);
    void finishQueuedContentReplacement();
    void cancelContentReplacement();
    void printContent();
    void airDropContent();
    void openInAnotherApp();
    void
    requestImageOutputArtifact(std::function<void(std::shared_ptr<ScreenshotExportArtifact>)> ready,
                               ExportOptions options);
    void requestImageOutputArtifact(
        std::function<void(std::shared_ptr<ScreenshotExportArtifact>)> ready);
    void requestNativeExportImage(std::function<void(ScreenshotExportImageResult)> ready);
    void saveAsFile();
    [[nodiscard]] bool imageEditingOutputAvailable() const;
    bool openImageOutputInEditor();
    void saveImageAsFile(std::shared_ptr<ScreenshotExportArtifact> artifact);
    void saveDisplayedPinnedWindowsToDirectory(const QString& directory);
    void savePinnedWindows(const QList<QPointer<ScreenshotPinnedWindow>>& targets,
                           snow_shot::presentation::PinnedBatchScope scope);
    void copyPinnedWindowFiles(const QList<QPointer<ScreenshotPinnedWindow>>& targets);
    void copyPinnedWindowText(const QList<QPointer<ScreenshotPinnedWindow>>& targets);
    [[nodiscard]] QString batchClipboardText() const;
    [[nodiscard]] static bool
    hasBatchClipboardText(const QList<QPointer<ScreenshotPinnedWindow>>& targets);
    void notifyBatchClipboardTextChanged();
    [[nodiscard]] static bool batchSavePending();
    [[nodiscard]] bool canStartBatchExport() const;
    void uploadToCloud();
    ScreenshotExportTasks tasksFor(snow_shot::storage::ExportTrigger trigger);
    void runTasks(const ScreenshotExportTasks& tasks,
                  std::shared_ptr<ScreenshotExportArtifact> image = {},
                  ScreenshotEncodedExport file = {}, QImage printed = {},
                  ScreenshotClipboardService::PublicationId copyPublication = 0);
    void cancelCloudUpload();
    struct ExportBackground {
        QImage image;
        QRectF canvasRect;
        QTransform imageTransform;
        QTransform displayedToExportCanvas;
        std::optional<QRectF> crop;
    };
    [[nodiscard]] ExportBackground exportBackground(bool ignoreTransform) const;
    [[nodiscard]] ScreenshotPinnedImageSnapshot renderedImageSnapshot(ViewportExportMode mode,
                                                                      ExportOptions options);
    [[nodiscard]] std::shared_ptr<ScreenshotExportArtifact>
    viewportArtifact(ViewportExportMode mode = ViewportExportMode::Complete);
    [[nodiscard]] std::shared_ptr<ScreenshotExportArtifact>
    viewportArtifact(ViewportExportMode mode, ExportOptions options);
    [[nodiscard]] ScreenshotExportSource
    cachedPinnedExportSource(ScreenshotPinnedViewportExportSource request,
                             ScreenshotPinnedImageSnapshot& snapshot, bool recognitionImage,
                             const QTransform& orientation);
    [[nodiscard]] std::optional<SnowCanvasRenderSnapshot> exportDocumentSnapshot() const;
    void quickSave();
    void quickSavePreparedImage(std::shared_ptr<ScreenshotExportArtifact> artifact,
                                const ScreenshotExportTasks& tasks);
    void invalidatePendingCopy();
    void saveRecognitionSnapshot(ScreenshotRecognitionFileSnapshot snapshot, QString path,
                                 QString baseName = {}, bool automatic = false);
    [[nodiscard]] ScreenshotClipboardService::PublicationId
    beginCopyRequest(bool closeAfter = false);
    void copyRenderedImage(std::shared_ptr<ScreenshotExportArtifact> artifact);
    void copyRenderedImage(std::shared_ptr<ScreenshotExportArtifact> artifact,
                           const CopyOutputOptions& output,
                           ScreenshotClipboardService::PublicationId publicationId);
    bool applyImageOperation(const QTransform& operation, int quarterTurnDelta = 0);
    bool resetImageTransform();
    bool applyImageTransform(const QTransform& transform, int quarterTurns,
                             const QImage* preparedLiveFrame = nullptr);
    bool commitImageTransformGeometry(const QTransform& transform, int quarterTurns);
    void commitPreparedAnimationTransform(const QTransform& transform, int quarterTurns,
                                          QImage original, QImage transformed, int frameIndex,
                                          quint64 token);
    [[nodiscard]] QRect imageTransformGeometry(int quarterTurns) const;
    void rebuildTransformedImage(QRectF displayedCanvas);
    bool canScaleContent() const;
    const char* validateAutomationUpdate(const QJsonObject& properties);
    const char* applyAutomationGeometry(const QJsonObject& properties, bool& exitEditing,
                                        const QImage& liveFrame);
    bool applyScale(double percent, std::optional<QPointF> nativeCursor = {},
                    bool exitingRecognition = false);
    void applyPointerScale(double percent, const QPointF& nativeCursor);
    void applyWheelScaleSteps(int steps, const QPointF& nativeCursor, int step = 0);
    std::optional<snow_shot::mouse::Action> wheelAction(const QWheelEvent& event);
    std::optional<snow_shot::mouse::Action> m_wheelAction;
    bool handleOpacityWheel(QObject* watched, QWheelEvent* event);
    bool handleScaleWheel(QObject* watched, QWheelEvent* event);
    QSize orientedInitialWindowSize() const;
    QRect logicalRectForNativeRect(const QRect& nativeRect) const;
    void setEffectiveScale(double percent, bool showReadout);
    void showScaleReadout();
    void showOpacityReadout();
    void showLockedReadout();
    [[nodiscard]] QList<QPointer<ScreenshotPinnedWindow>> commandWindows();
    static bool allWindowsLocked(const QList<QPointer<ScreenshotPinnedWindow>>& targets);
    void toggleLockMode();
    void setLockedMode(bool enabled);
    [[nodiscard]] bool rejectLockedGeometryChange(const QRect& target);
    void scheduleNativeScaleAdoption();
    void adoptSettledNativeScale();
    void setOpacityPercent(int percent);
    void schedulePersistence();
    void persistNow();
    [[nodiscard]] bool hasPendingPersistenceSource() const {
        return m_replacementPersistenceWriter &&
               m_persistenceSourceRevision != m_savedPersistenceSourceRevision;
    }
    bool
    persistPendingReplacementBeforeClose(const snow_shot::storage::PinnedWindowRecord& snapshot);
    ReplacementPersistenceResult
    writePersistenceRecord(const snow_shot::storage::PinnedWindowRecord& snapshot);
    [[nodiscard]] std::optional<snow_shot::storage::PinnedWindowRecord>
    capturePersistenceRecord() const;
    void restorePersistentState(const Config& config);
    [[nodiscard]] QRect intendedNativeGeometry() const;
    [[nodiscard]] QRect authoritativeNativeGeometry() const;
    [[nodiscard]] QRect currentContentNativeGeometry() const;
    [[nodiscard]] QRect authoritativeContentNativeGeometry() const;
    [[nodiscard]] QRectF contentViewRect() const;
    [[nodiscard]] bool containsContentPosition(const QPointF& position) const;
    [[nodiscard]] std::optional<QTransform> appearanceToCanvasTransform() const;
    [[nodiscard]] std::optional<QRectF> imageCanvasRect() const;
    [[nodiscard]] QRectF imageViewRect(const QRectF& viewport) const;
    [[nodiscard]] QRect toolbarAnchorNativeGeometry() const;
    [[nodiscard]] bool borderResizeMarginEnabled() const;
    [[nodiscard]] std::optional<int> resizeHandleAt(const QPointF& position) const;
    [[nodiscard]] QRect observedNativeGeometry() const;
    bool setHideToTop(bool enabled, bool* deferredEditExit = nullptr);
    void toggleHideToTop();
    void exitHideToTop();
    [[nodiscard]] bool hideToTopActive() const;
    [[nodiscard]] bool setClickThroughMode(bool enabled, bool* deferredEditExit = nullptr);
    void toggleClickThrough();
    void toggleAlwaysOnTop();
    void setShowBorder(bool enabled);
    void toggleShowBorder();
    void setShowShadow(bool enabled);
    void toggleShowShadow();
    [[nodiscard]] bool ensureClickThroughExitButton();
    [[nodiscard]] bool updateClickThroughExitButtonGeometry();
    void setClickThroughScreen(QScreen* screen);
    void shutdownClickThrough();
    void applyEffectiveOpacity();
    void setClickThroughOpacityPercent(int percent);
    void updateThumbnailPresentation();
    bool setThumbnailMode(bool enabled, Transition transition = Transition::Animated,
                          bool* deferredEditExit = nullptr);
    bool restoreFromThumbnailImmediately();
    void animateThumbnailTo(const QRect& nativeTarget);
    void rollBackThumbnail(bool previousMode, const QRect& previousGeometry);
    void stopAttentionShake();
    bool applyWindowGeometry(const QRect& nativeGeometry, GeometryMutation mutation);
    bool applyAndVerifyNativeGeometry(const QRect& target);
    void commitNativeGeometry(bool adoptScale = false);
    void handleNativeGeometryObservation();
    bool finishNativeGeometryInteraction();
    [[nodiscard]] bool controlsInteractiveGeometry() const;
    bool shouldReconcileNativeGeometry() const;
    bool reconcilePassiveNativeGeometry();
    bool restoreCommittedNativeGeometry(bool closeOnFailure = true);
    [[nodiscard]] QList<QPointer<ScreenshotPinnedWindow>> displayedPinnedWindows() const;
    enum class DisplayedAction {
        SelectAll,
        Stitch,
        CopyFiles,
        CopyText,
        Save,
        EnableThumbnail,
        DisableThumbnail,
        EnableHideToTop,
        DisableHideToTop,
        Lock,
        Unlock,
        Close,
        Destroy
    };
    bool displayedActionAvailable(DisplayedAction action,
                                  const QList<QPointer<ScreenshotPinnedWindow>>& targets) const;
    bool runDisplayedAction(DisplayedAction action);
    void createBatchActionsMenu(adqt::widgets::AdContextMenu* menu);
    void refreshBatchActionsMenu();
    void showAllPinnedWindows();
    void hideOtherPinnedWindows();
    void requestUserClose();
    struct Open {};
    struct FinalizedClose {
        snow_shot::storage::PinnedWindowCloseIntent intent;
        snow_shot::storage::PinnedWindowRecord snapshot;
    };
    struct Released {};
    [[nodiscard]] bool isClosing() const {
        return !std::holds_alternative<Open>(m_lifecycle);
    }
    [[nodiscard]] std::optional<FinalizedClose>
    prepareClose(snow_shot::storage::PinnedWindowCloseIntent intent);
    void finalizeClose(const FinalizedClose& state);
    void queueClose(const FinalizedClose& state);
    void queueRemovedWindowClose(snow_shot::storage::PinnedWindowCloseIntent intent);
    void preserveForClose();
    void releaseWindowResources();
    static bool removeWindowRecords(QWidget* owner, const std::shared_ptr<ClosePersistence>& store,
                                    const QVector<QString>& ids,
                                    snow_shot::storage::PinnedWindowCloseIntent intent);
    [[nodiscard]] std::optional<QPoint> physicalCursorPosition() const;
    bool cursorMovementEnabled() const;
    bool moveCursorOnePixel(const QPoint& direction);
    bool startWindowMove(std::optional<QPoint> nativePress = {});
    void finishWindowMove(bool cancel = false,
                          Qt::KeyboardModifiers modifiers = QGuiApplication::keyboardModifiers());
    void beginWindowShake(const QPointF& pointer, bool physical);
    void sampleWindowShake(const QPointF& pointer);
    void updateWindowShake(const QPointF& pointer, qint64 timeMs);
    void endWindowShake(bool cancel);
    [[nodiscard]] OtherWindowsVisibilityResult toggleOtherWindowsForShake();
    void showShakeMessage(bool restart = true);
    void setShowWithoutActivating(bool enabled);
    bool windowDragEnabled() const;
    bool windowDragEligible() const;
    bool windowDragEligibleAt(const QPoint& position,
                              Qt::KeyboardModifiers modifiers = Qt::NoModifier) const;
    bool windowDragEnabledAt(const QPoint& position,
                             Qt::KeyboardModifiers modifiers = Qt::NoModifier) const;
    bool windowMoveEligibleForPointer(const QPoint& position,
                                      Qt::KeyboardModifiers modifiers) const;
    bool windowMoveEnabledForPointer(const QPoint& position, Qt::KeyboardModifiers modifiers) const;
    void
    updateWindowDragCursor(const QPointF& position,
                           Qt::KeyboardModifiers modifiers = QGuiApplication::keyboardModifiers());
    void setWindowDragCursor(Qt::CursorShape shape);
    void clearWindowDragCursor(std::optional<QPointF> hover = {});
    [[nodiscard]] QPointF localCursorPosition() const;
    bool nativeTrackSizeConstraintsEnabled() const;
    [[nodiscard]] bool recognitionBlocksResizing() const;
    bool interactiveResizingEnabled() const;
    QPointF windowPositionForEvent(QObject* watched, const QPointF& position) const;
    QPointF nativePositionForWindowPosition(const QPointF& position) const;
    bool isControlsPanelPosition(const QPoint& position) const;
    void refreshColorSwatch();
    void updateColorSwatchControls();
    std::array<QAbstractButton*, 3> m_colorSwatchButtons{};
    std::array<QRectF, 3> m_colorSwatchCopyRects{};

    void reconcilePlatformEnvironment(bool layoutChanged = false);
    bool handleExportDrag(QObject* watched, QEvent* event);
    bool exportDragEnabledAt(const QPointF& position, Qt::MouseButton button) const;
    void beginExportDrag(ExportOptions options);
    void cancelExportDrag();
    std::unique_ptr<ScreenshotPinnedDragExport> m_dragExport;
    Qt::MouseButton m_exportButton = Qt::LeftButton;
    std::optional<QPoint> m_exportDragOrigin;
    bool m_exportDragSpontaneous = false;
    bool m_exportDragAborted = false;
    bool m_exportDragPreparing = false;
    quint64 m_exportDragGeneration = 0;
    void resetPinnedGestures();
    bool handlePinnedGesture(QObject* watched, QEvent* event);
    bool beginControlledInteraction(const QPointF& desktopPosition,
                                    std::optional<int> resizeHandle);
    void updateControlledInteraction(const QPointF& desktopPosition,
                                     std::optional<QPoint> physicalDelta = {});
    bool translatePhysicalDrag(const QPoint& delta);
    void endControlledInteraction(bool cancel);
    snow_shot::presentation::PinnedSurface m_surface;
    std::unique_ptr<ScreenshotPinnedClipboard> m_clipboard;
    bool m_platformReconciliationPending = false;
    bool m_platformRecoveryPending = false;
    bool m_nativeRestoreInFlight = false;
    std::optional<snow_shot::storage::PinnedWindowPlacement> m_platformPlacement;
    std::optional<snow_shot::storage::PinnedWindowPlacement> m_interactionPlacement;
    QPointF m_interactionPointer;
    QPointF m_interactionAnchor;
    std::optional<int> m_interactionResizeHandle;
    int m_interactionEffectiveResizeHandle = 0;
    QPointer<QWidget> m_interactionGrabber;
    snow_shot::presentation::WheelStepAccumulator m_scrollWheelSteps;
    double m_scrollOpacity = 0;
    bool m_pinchActive = false;
    bool m_controlledEscapeRelease = false;
    SnowCanvasRuntime m_runtime;
    quint64 m_automationRevision = 0;
    std::unique_ptr<snow_shot::presentation::WindowShortcutManager> m_shortcutManager;
    std::unique_ptr<snow_shot::platform::PhysicalCursor> m_physicalCursor;
    QMap<QString, quint64> m_pinnedShortcutBindings;
    snow_shot::shortcuts::ShortcutBindingMap m_menuShortcuts;
    std::shared_ptr<ScreenshotExportArtifact> m_exportArtifact;
    ScreenshotClipboardService::PublicationId m_closeAfterPublication = 0;
    ScreenshotClipboardService::PublicationId m_copyPublicationId = 0;
    struct PinnedRenderCache;
    std::unique_ptr<PinnedRenderCache> m_pinnedRenderCache;
    std::function<void()> m_cancelNativeImageRequest;
    QPointer<ScreenshotPrintService> m_printService;
    bool m_printPending = false;
    QPointer<ScreenshotAirDropService> m_airDropService;
    snow_shot::platform::OpenWithLauncher m_openWith;
    std::optional<std::pair<quint64, quint64>> m_openWithPending;
    bool m_airDropPending = false;
    ScreenshotExportJobHandle m_materializationJob;
    ScreenshotExportJobHandle m_contentReplacementJob;
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    ScreenshotClipboardFormulaRenderer m_clipboardFormulaRenderer;
#endif
    quint64 m_contentReplacementGeneration = 0;
    ScreenshotExportJobHandle m_fileSaveJob;
    ScreenshotExportJobHandle m_recognitionSaveJob;
    quint64 m_recognitionSaveGeneration = 0;
    bool m_recognitionSavePending = false;
    std::shared_ptr<ScreenshotExportArtifact> m_quickSaveArtifact;
    bool m_quickSavePending = false;
    std::unique_ptr<QObject> m_exportTaskOwner;
    QPointer<ScreenshotCloudUploadJob> m_cloudUploadJob;
    bool m_cloudUploadPreparing = false;
    ScreenshotClipboardCommitHandle m_clipboardCommit;
    std::vector<MaterializationCallback> m_materializationCallbacks;
    PresentationCompletion m_presentationCompletion;
    ScreenshotImageLoader m_imageLoader;
    bool m_materializationLoading = false;
    bool m_firstContentFramePublished = false;
    bool m_firstFramePaintPending = false;
    bool m_firstFramePaintSucceeded = true;
    bool m_deferFirstFrameNativeFlush = false;
    bool m_completePresentationAfterFirstFrame = false;
    bool m_recognitionTargetReady = false;
    bool m_deferredPresentationSetupScheduled = false;
    PendingEdit m_pendingEdit = PendingEdit::None;
    quint64 m_editRequestRevision = 0;
    std::function<void()> m_afterEditExpansion;
    quint64 m_presentationGeneration = 0;
    SnowCanvasWidget* m_canvas = nullptr;
    std::unique_ptr<ScreenshotCanvasRenderer> m_screenshotRenderer;
    QFrame* m_borderFrame = nullptr;
    QFrame* m_controlsPanel = nullptr;
    CanvasStatusReadout* m_scaleLabel = nullptr;
    QTimer* m_nativeScaleSettleTimer = nullptr;
    ScreenshotPinnedEditController* m_editController = nullptr;
    adqt::widgets::AdButton* m_editButton = nullptr;
    adqt::widgets::AdButton* m_closeButton = nullptr;
    std::unique_ptr<adqt::widgets::AdButton> m_clickThroughMoveButton;
    std::optional<QPoint> m_clickThroughDragOrigin;
    QRect m_clickThroughDragGeometry;
    std::unique_ptr<adqt::widgets::AdButton> m_clickThroughExitButton;
    std::unique_ptr<QWidget> m_clickThroughOpacityEditor;
    adqt::widgets::AdSlider* m_clickThroughOpacitySlider = nullptr;
    QPointer<adqt::widgets::AdContextMenu> m_contextMenu;
    std::shared_ptr<CloseBatch> m_pendingCloseBatch;
    QPointer<adqt::widgets::AdContextMenu> m_groupMenu;
    QPointer<adqt::widgets::AdContextMenu> m_batchActionsMenu;
    QPointer<QAction> m_groupMenuAction;
    QPointer<QAction> m_ocrAction;
    QPointer<QAction> m_textSettingsAction;
    QPointer<QActionGroup> m_textTypeActions;
    QPointer<QAction> m_quickTextSelectionAction;
    QPointer<QAction> m_applyCropAction;
    QPointer<QAction> m_cancelCropAction;
    QPointer<QAction> m_drawingAction;
    QPointer<QAction> m_animationToggleAction;
    QPointer<QAction> m_animationSpeedAction;
    QPointer<QAction> m_animationDecreaseAction;
    QPointer<QAction> m_animationIncreaseAction;
    QPointer<QAction> m_thumbnailAction;
    QPointer<QAction> m_hideToTopAction;
    QPointer<QAction> m_clickThroughAction;
    QPointer<QAction> m_lockAction;
    QPointer<QAction> m_alwaysOnTopAction;
    QPointer<QAction> m_showBorderAction;
    QPointer<QAction> m_showShadowAction;
    QPointer<QActionGroup> m_transparentLayerActions;
    QPointer<QAction> m_showMainInterfaceAction;
    QPointer<QAction> m_closeAction;
    QPointer<QAction> m_loadContentAction;
    QPointer<QAction> m_splitImageAction;
    QPointer<QAction> m_imageEditingAction;
    QPointer<QAction> m_imageCompressionAction;
    QPointer<QActionGroup> m_opacityActions;
    QPointer<QActionGroup> m_scaleActions;
    QPointer<QAction> m_scaleMenuAction;
    QPointer<QAction> m_opacityReadoutAction;
    QPointer<QAction> m_scaleReadoutAction;
    std::unique_ptr<ScreenshotPinnedHideToTopController> m_hideToTop;
    QVariantAnimation* m_geometryAnimation = nullptr;
    QRect m_thumbnailTransitionOrigin;
    QVariantAnimation* m_attentionAnimation = nullptr;
    QRect m_attentionOrigin;
    std::optional<snow_shot::storage::PinnedWindowPlacement> m_attentionPlacement;
    bool m_attentionPending = false;
    bool m_sourcePinAvailable = false;
    snow_shot::storage::PinnedSourceIdentity m_sourceIdentity;
    QRectF m_canvasSourceRect;
    QRectF m_backgroundCanvasRect;
    std::optional<snow_shot::ImageFrame> m_borderAppearance;
    ScreenshotImageSource m_imageSource;
    QImage m_originalImage;
    QImage m_transformedImage;
    std::shared_ptr<const ScreenshotAnimationSource> m_animationSource;
    std::unique_ptr<ScreenshotAnimationPlayback> m_animationPlayback;
    QPointer<QScreen> m_animationScreen;
    QMetaObject::Connection m_animationRefreshRateConnection;
    QImage m_pendingAnimationOriginal;
    QImage m_pendingAnimationTransformed;
    quint64 m_pendingAnimationToken = 0;
    struct AnimationTransformSnapshot {
        QRectF backgroundRect;
        QTransform transform;
        QRect contentGeometry;
        int quarterTurns = 0;
    };
    std::optional<AnimationTransformSnapshot> m_animationTransformSnapshot;
    std::optional<QTransform> m_requestedAnimationTransform;
    int m_requestedAnimationQuarterTurns = 0;
    std::optional<ScreenshotClipboardContent> m_queuedAnimationReplacement;
    int m_animationSpeedPercent = 100;
    bool m_animationPlaying = true;
    bool m_staticEditingEnabled = true;
    bool m_staticAutomaticTextRecognition = true;
    std::optional<bool> m_checkerboardEnabled;
    std::optional<snow_shot::storage::PinnedTransparentLayerMode> m_transparentLayerMode;
    QTransform m_imageTransform;
    std::shared_ptr<ScreenshotOcrPresentation> m_originalOcrPresentation;
    std::shared_ptr<ScreenshotOcrPresentation> m_displayOcrPresentation;
    std::shared_ptr<QTextDocument> m_formattedTextDocument;
    QString m_formattedPlainText;
    qreal m_formattedTextDevicePixelRatio = 1.0;
    ScreenshotClipboardOriginalContent m_originalClipboardContent;
    QPointer<ScreenshotOcrRecognitionPort> m_recognition;
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
    QPointer<ScreenshotQrRecognitionPort> m_qrRecognition;
#endif
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION || SNOW_SHOT_ENABLE_LATEX_RECOGNITION ||                    \
    SNOW_SHOT_ENABLE_IMAGE_CONVERSION || SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    QPointer<SnowShotApiClient> m_tableRecognition;
#endif
    std::function<ScreenshotPinnedRecognitionProviders()> m_recognitionProvider;
    ScreenshotRecognitionResults m_recognitionResults;
    ScreenshotTextAnnotationDocument m_textAnnotations;
    ScreenshotTextAnnotationRenderer m_textAnnotationRenderer;
    ScreenshotTextAnnotationRenderSnapshot m_textAnnotationSnapshot;
    ScreenshotQuickTextAnnotationToolbar* m_quickTextAnnotationToolbar = nullptr;
    QVector<ScreenshotTextSelectionRange> m_quickTextAnnotationSelection;
    quint64 m_quickTextAnnotationSelectionRevision = 0;
    quint64 m_quickTextAnnotationModelRevision = ~quint64(0);
    bool m_quickTextAnnotationSelectionSuperseded = false;
    bool m_synchronizingQuickTextAnnotation = false;
    const void* m_hiddenTextSelectionSource = nullptr;
    bool m_hiddenTextSelectionFormatted = false;
    QTransform m_hiddenTextSelectionSourceTransform;
    quint64 m_textAnnotationRenderedRevision = ~quint64(0);
    QTransform m_textAnnotationRenderedTransform;
    const ScreenshotOcrPresentation* m_textAnnotationSourceOcr = nullptr;
    const QTextDocument* m_textAnnotationSourceDocument = nullptr;
    int m_textAnnotationSourceDocumentRevision = -1;
    bool m_textAnnotationSourceAvailable = false;
    QPointer<QTextDocument> m_textAnnotationObservedDocument;
    QMetaObject::Connection m_textAnnotationDocumentConnection;
    ScreenshotRecognitionWindow* m_recognitionContent = nullptr;
    std::optional<bool> m_recognitionEmptyViewportVisibility;
    // Scale is 100 * current content width / oriented initial content width.
    // Content units are logical pixels on macOS and physical pixels on Windows;
    // source image density and formatted-text DPR affect rendering only.
    QSize m_initialWindowSize;
    QSize m_originalPixelSize;
    QRect m_preThumbnailNativeGeometry;
    snow_shot::storage::PinnedWindowPlacement m_preThumbnailPlacement;
    std::function<void(const snow_shot::storage::PinnedWindowRecord&)> m_persistenceWriter;
    ReplacementPersistenceWriter m_replacementPersistenceWriter;
    quint64 m_persistenceSourceRevision = 0;
    quint64 m_savedPersistenceSourceRevision = 0;
    std::shared_ptr<ClosePersistence> m_closePersistence;
    std::function<void()> m_cancelPendingRestore;
    std::function<bool(const snow_shot::storage::PinnedWindowRecord&)> m_persistenceHider;
    std::function<void()> m_showAllWindowsRequested;
    std::function<void(const QString&)> m_hideOtherWindowsRequested;
    decltype(Config::unpresentedGroupPins) m_unpresentedGroupPins;
    decltype(Config::closeUnpresentedPins) m_closeUnpresentedPins;
    std::function<OtherWindowsVisibilityResult(const QString&)> m_shakeToggleOtherWindowsRequested;
    std::unique_ptr<ScreenshotPinnedShakeGesture> m_shakeGesture;
    QPointer<adqt::widgets::AdMessageHandle> m_shakeMessage;
    OtherWindowsVisibilityResult::Action m_shakeMessageAction =
        OtherWindowsVisibilityResult::Action::Hide;
    QDeadlineTimer m_shakeMessageDeadline{0};
    snow_shot::storage::PinnedWindowCreationSource m_creationSource =
        snow_shot::storage::PinnedWindowCreationSource::Other;
    QDateTime m_createdUtc;
    QPointer<snow_shot::presentation::PinnedWindowGroupManager> m_groupManager;
    QPointer<snow_shot::presentation::PinnedWindowStackingCoordinator> m_stackingCoordinator;
    QPointer<snow_shot::presentation::PinnedWindowSelectionController> m_selectionController;
    adqt::widgets::AdButton* m_selectionIndicator = nullptr;
    bool m_windowSelected = false;
    bool m_selectionResizeBlocked = false;
    bool m_selectionGeometryActive = false;
    bool m_selectionPersistenceDirty = false;
    std::unique_ptr<ScreenshotRecognitionSessionController> m_recognitionSession;
    double m_viewportZoom = 1.0;
    QPointF m_viewportCenter;
    bool m_synchronizingViewportGeometry = false;
    // Derived value: 100 * expanded native width / oriented initial window
    // width. In thumbnail mode the saved expansion rectangle supplies that
    // width. Never carries an externally computed or DPI-translated percent.
    double m_scalePercent = 100.0;
    QString m_mouseWheelZoomMode = QStringLiteral("mouse_position");
    int m_wheelAngleRemainder = 0;
    int m_opacityWheelAngleRemainder = 0;
    int m_opacityPercent = 100;
    int m_clickThroughOpacityPercent = 50;
    int m_quarterTurns = 0;
    bool m_ocrReady = false;
    bool m_ocrSupported = false;
    bool m_formattedTextAvailable = false;
    bool m_ocrMode = false;
    bool m_quickTextSelection = false;
    bool m_hiddenTextSelection = false;
    std::optional<TextDisplaySource> m_initialTextDisplay;
    bool m_selectionPromptPending = false;
    QPointer<adqt::widgets::AdModal> m_selectionPrompt;
    snow_shot::storage::PinnedTextType m_textType =
        snow_shot::storage::PinnedTextType::RecognitionResults;
    bool m_translateAfterRecognition = false;
    bool m_preferCachedTranslation = false;
    bool m_automaticTextRecognition = !snow_shot::app::edition::isMini;
    bool m_automationRecognition = false;
    bool m_thumbnailMode = false;
    bool m_clickThroughActive = false;
    bool m_lockedMode = false;
    bool m_alwaysOnTop = true;
    bool m_showBorder = true;
    bool m_showShadow = false;
#if defined(Q_OS_WIN) || defined(_WIN32)
    unsigned int m_windowsNativeDpi = 0;
#endif
    bool m_geometryAnimating = false;
    bool m_preserveScaleForSettledGeometry = false;
    bool m_presented = false;
    std::variant<Open, FinalizedClose, Released> m_lifecycle;
    bool m_deferredInactiveGroupClose = false;
    bool m_inactiveGroupClosing = false;
    QString m_persistenceId;
    QString m_groupId = QStringLiteral("default");
    bool m_persistenceEnabled = true;
    bool m_storageWritesSuspended = false;
    qreal m_firstCreationTextDpi = 1.0;
    QTimer* m_persistenceTimer = nullptr;
    bool m_systemSizingActive = false;
    bool m_windowDragActive = false;
    bool m_auxiliaryWindowInteractionActive = false;
    bool m_windowDragCursorSet = false;
    bool m_deferCursorUpdate = false;
    QPointer<QScreen> m_clickThroughScreen;
    QMetaObject::Connection m_clickThroughScreenGeometryConnection;
    QMetaObject::Connection m_clickThroughScreenDpiConnection;
    std::unique_ptr<ScreenshotPinnedControlsPresence> m_pointerPresence;
    bool m_nonClientPointerInside = false;
    bool m_nonClientTrackingPending = false;
    bool m_windowActive = false;
    bool m_fileDragActive = false;
    bool m_passiveGeometryReconciliationActive = false;
    bool m_forwardingNativeExposeEvent = false;
};

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTPINNEDWINDOW_H
