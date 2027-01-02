#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTCONTROLLER_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTCONTROLLER_H

#include "snow_shot/presentation/firstpresentation.h"
#include <QObject>
#include <QImage>
#include <QJsonObject>
#include <QPointF>
#include <QRectF>
#include <QString>
#include "snow_shot/platform/openwith.h"
#include "snow_shot/presentation/globalmousetypes.h"
#include "snow_shot/presentation/screenshotclipboardpin.h"
Q_MOC_INCLUDE("snow_shot/presentation/screenshotpinnedimagesnapshot.h")
Q_MOC_INCLUDE("snow_shot/presentation/imagesplitwindow.h")

#include <memory>
#include <optional>
#include <functional>

namespace snow_shot::platform {
struct SelectedFileTarget;
}
namespace snow_shot::storage {
struct CaptureHistoryRecord;
}
namespace snow_shot::presentation {
struct GlobalMouseDragKeys;
class PinnedWindowGroupManager;
class ScreenshotCopyTracker;
enum class GlobalShortcutAction;
struct AppPermissionSnapshot;
struct ImageSplitSource;
} // namespace snow_shot::presentation
class ScreenshotOcrRecognitionPort;
class ScreenshotQrRecognitionPort;
class SnowShotApiClient;
class ScreenshotExportArtifact;
class ScreenshotPrintService;
class ScreenshotAirDropService;
class ScreenRecordingController;
class ScreenshotExportSource;
struct ScreenshotExportImageResult;
struct ScreenshotPinnedImageSnapshot;
struct ScreenshotClipboardContent;
struct ScreenshotClipboardContentSnapshot;
struct ScreenshotHistoryEntry;
struct ScreenshotSelectionParams;
struct ScreenshotPinnedSelectionRequest;

class ScreenshotController : public QObject {
    Q_OBJECT

  public:
    enum class CaptureAction {
        None,
        Pin,
        RecognizeText,
        RecognizeTextTranslation,
        Copy,
        Save,
        QuickSave,
        StartVideo,
        StartScrolling,
        RecognizeTable,
        RecognizeQr,
        RecognizeFormula,
        ConvertMarkdown,
        ConvertHtml,
        RecognizeTextAndCopy,
        PinWindow,
    };
    Q_ENUM(CaptureAction)
    enum class CaptureOrigin { Other, GlobalShortcut, GlobalMouse };
    [[nodiscard]] bool captureForAction(CaptureAction action,
                                        CaptureOrigin origin = CaptureOrigin::Other);
    // Consumes supported global tool shortcuts in an active capture, including rejected tools.
    [[nodiscard]] bool
    handleActiveScreenshotShortcut(snow_shot::presentation::GlobalShortcutAction action,
                                   CaptureOrigin origin = CaptureOrigin::GlobalShortcut);
    void pinDroppedContent(ScreenshotClipboardContentSnapshot snapshot, QStringList paths);
    // Finishes once the first file is presented, consumed as a duplicate, or fails.
    void pinFilesToScreen(QStringList paths, std::function<void()> firstFileFinished = {},
                          bool initialAnnotationMode = false);
    explicit ScreenshotController(
        QObject* parent = nullptr,
        snow_shot::presentation::PinnedWindowGroupManager* groupManager = nullptr,
        ScreenshotOcrRecognitionPort* sharedOcrRecognition = nullptr,
        SnowShotApiClient* sharedApiClient = nullptr,
        std::shared_ptr<snow_shot::presentation::ScreenshotCopyTracker> copyTracker = {});
    ~ScreenshotController() override;
    void pinSelectedFilesToScreen(snow_shot::platform::SelectedFileTarget target);
    [[nodiscard]] bool captureAvailable() const;
    [[nodiscard]] bool recordingOpen() const;
    [[nodiscard]] bool captureIdle() const;
    enum class InteractiveCapture { Screenshot, Recording };
    void requestInteractiveCapture(InteractiveCapture kind,
                                   snow_shot::presentation::FirstPresentation completion = {});
    // Runs on the GUI thread and returns an optional wait for this capture's worker.
    void setPrepareCaptureAcquisition(std::function<std::function<void()>()> prepare);
    void setCaptureSuspended(bool suspended);
#ifdef Q_OS_MACOS
    void setCaptureBackgroundWindow(QWidget* window);
    void releaseCaptureBackgroundWindow();
#endif
    [[nodiscard]] bool captureAcquisitionActive() const;
    // Final handoff revalidation already owns capture suspension; it must still observe actual
    // work without treating its own closed admission as newly admitted work.
    [[nodiscard]] bool blocksApplicationUpdate(bool includeCaptureSuspension = true) const;
    // Final transition checks may exclude their own acquired suspension, retaining all
    // actual input, preparation, export and resource blockers.
    [[nodiscard]] bool blocksMemoryTrimming(bool includeCaptureSuspension = true) const;
    [[nodiscard]] bool beginGlobalMouseCapture(
        snow_shot::presentation::settings::SettingsGlobalMouseAction action, quint64 gestureId,
        const QPointF& position,
        snow_shot::presentation::GlobalMouseCoordinateSpace space =
            snow_shot::presentation::GlobalMouseCoordinateSpace::PhysicalPixels);
    void setGlobalMouseDragKeys(snow_shot::presentation::GlobalMouseDragKeys keys);
    void requestGlobalMouseFrame(quint64 gestureId, const QPointF& position);
    void updateGlobalMouseCapture(quint64 gestureId, const QPointF& position);
    void finishGlobalMouseCapture(quint64 gestureId, const QPointF& position);
    void cancelGlobalMouseCapture(quint64 gestureId);

    void setPrintService(ScreenshotPrintService* service);
    void setAirDropService(ScreenshotAirDropService* service);
    void setOpenWithLauncher(snow_shot::platform::OpenWithLauncher launcher);
    // Accepted handoffs report the editor's load result through the completion callback.
    using ImageEditingPresenter =
        std::function<bool(ScreenshotExportImageResult, std::function<void(bool)>)>;
    void setImageEditingPresenter(ImageEditingPresenter presenter);
    void setRecordingPermissionCheck(std::function<bool(bool, bool, bool, bool)> check);
#ifdef Q_OS_MACOS
    void setRecordingPreviewPermissionSnapshot(
        const snow_shot::presentation::AppPermissionSnapshot& snapshot);
#endif
    void prepareForSessionEnd(int timeoutMs);

    [[nodiscard]] QJsonObject mcpState() const;
    using McpCompletion = std::function<void(QJsonObject, QString)>;
    void mcpCommand(const QString& method, const QJsonObject& params, McpCompletion completion);
    void mcpCancelCommand();
    void mcpDetached();
    [[nodiscard]] bool mcpBegin(const QJsonObject& options, QString* error);
    // Returns "busy" without mutation while a selection input transaction owns the model.
    [[nodiscard]] bool mcpSetSelection(const QJsonObject& params, QString* error);
    [[nodiscard]] bool mcpSetTool(const QString& tool, QString* error);
    [[nodiscard]] bool mcpApplyAnnotations(const QByteArray& payload, QJsonObject* result,
                                           QString* error);
    [[nodiscard]] std::shared_ptr<ScreenshotExportArtifact> mcpExportArtifact(qreal scale);
    [[nodiscard]] bool mcpPinArtifact(std::shared_ptr<ScreenshotExportArtifact> artifact,
                                      std::function<void(bool)> completion);
    [[nodiscard]] ScreenRecordingController* automationRecordingController();
    [[nodiscard]] ScreenshotQrRecognitionPort* mcpQrRecognition();
    void mcpPinnedImage(const QString& id, std::function<void(QImage, QString)> completion);
    [[nodiscard]] bool mcpPinContent(ScreenshotClipboardContent content,
                                     std::function<void(bool)> completion);
    [[nodiscard]] bool mcpPinDocument(ScreenshotPinnedSelectionRequest pin, QImage image,
                                      std::function<void(bool)> completion);
    [[nodiscard]] bool mcpPresentDocument(ScreenshotHistoryEntry entry,
                                          std::function<void(bool)> completion);
    [[nodiscard]] std::optional<ScreenshotSelectionParams> selectionForRepeatCapture(
        const std::optional<snow_shot::storage::CaptureHistoryRecord>& pendingDirectCapture) const;
    [[nodiscard]] bool pinDirectCapture(const ScreenshotClipboardContent& content,
                                        const QRect& logicalBounds,
                                        const ScreenshotPinTarget& target = {});

  public slots:
    void prewarmResources();
    void restorePinnedWindows();
    void restoreLastClosedPinnedWindow();
    void togglePinnedWindowsVisibility();
    void showPinnedRecord(const QString& id);
    void showPinnedRecords(const QStringList& ids);
    void destroyPinnedRecords(const QVector<QString>& ids);
    void restoreActivePinnedGroupWindows();
    void startDelayedCapture(int delaySeconds);
    void captureAndPinSelection();
    void captureAndRecognizeText();
    void captureAndTranslateText();
    void captureAndCopySelection();
    void startOrStopScreenRecordingAndCopy();
    void openScreenRecordingFolder();
    void editHistoryRecord(const QString& recordId);
    void pinHistoryRecord(const QString& recordId);
    void pinClipboardContentToScreen();
    void pinSelectedFilesToScreen();
    // MCP uses the same controller actions as the toolbar. These narrow
    // adapters preserve the controller's GUI-thread affinity.
    void mcpCancelCapture();
    void mcpCopySelectionToClipboard();
    void mcpPinSelectionToScreen();
    void mcpUndoCanvasEdit();
    void mcpRedoCanvasEdit();

  signals:
    void imageStitchingRequested(const QVector<ScreenshotPinnedImageSnapshot>& snapshots);
    void imageSplittingRequested(const snow_shot::presentation::ImageSplitSource& source);
    void imageEditingSourceRequested(const ScreenshotExportSource& source);
    void imageCompressionRequested(const ScreenshotPinnedImageSnapshot& snapshot);
    void pinnedImageEditingRequested(const QString& recordId);
    void recordingExportNotificationRequested(const QString& path);
    void exportTaskFailed(const QString& message);
    void captureActivityChanged(const QString& source, bool active);
    void selectedFilePinFailed(const QString& message);
    void showMainWindowRequested();
    void accessibilityPermissionRequested();
    void translationPageRequested(const QString& text);
    void captureAvailabilityChanged(bool available);
    void captureIdleAvailable();
    void globalMouseSampleRequested(quint64 gestureId, bool includeTerminal);
    void globalMouseCaptureEnded(quint64 gestureId);
    void mcpCapturePresented();
    void mcpCaptureTerminated();
    void mcpCanvasChanged();

  private:
    friend class ScreenshotControllerTestAccess;
    struct Impl;

    std::unique_ptr<Impl> m_impl;

    [[nodiscard]] bool
    handleActiveScreenshotShortcut(snow_shot::presentation::GlobalShortcutAction action,
                                   bool requireActivation, CaptureOrigin origin);
};

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTCONTROLLER_H
