#include "snow_shot/presentation/recordinginputs.h"
#include "snow_shot/presentation/screenshotcapturecommands.h"
#include "snow_shot/presentation/screenshotcanvastoolmapping.h"
#include "snow_shot/presentation/screenshotcanvastools.h"
#include "snow_shot/presentation/screenshotmanualsave.h"
#include "screenshotsaveexportpipeline.h"
#include "snow_shot/runtime/runtimeactivitytracker.h"
#include "snow_shot/diagnostics/diagnostics.h"
#include "snow_shot/presentation/screenshotcursorimagesource.h"
#include "../pinned/screenshotclipboardplacementgeometry.h"
#include "snow_shot/presentation/screenshotstylebinding.h"
#include "snow_shot/presentation/screenshotqrcontroller.h"
#include "snow_shot/presentation/screenshotencodingsettings.h"
#include "snow_shot/presentation/pinnedgeometry.h"
#include "snow_shot/presentation/screenshotautofiltercontroller.h"
#include "snow_shot/presentation/screenshotsourceimagecomposer.h"
#include "snow_shot/presentation/screenshotcontroller.h"
#include "snow_shot/presentation/shortcutupdates.h"
#include "snow_shot/presentation/globalmousedragkeys.h"
#include "snow_shot/presentation/imagesplitwindow.h"
#include "snow_shot/presentation/screenshotexporttasks.h"
#ifdef SNOW_SHOT_CONTROLLER_LIFETIME_TESTS
#include "../../../tests/screenshot_controller_test_access.h"
#include "../capture/screenshotscrollingpipeline.h"
#endif
#include "snow_shot/presentation/screenshotexportnaming.h"
#include "snow_shot/presentation/screenshotlivewindowrequest.h"
#include "snow_shot/presentation/globalshortcuttypes.h"
#include "snow_shot/presentation/screenshotprintservice.h"
#include "snow_shot/presentation/screenshotairdropservice.h"
#include "screenshotprintinteractionguard.h"
#include "screenshotprintcompletion.h"
#include "screenshotairdropcompletion.h"
#include "screenshotdeferredpresentation_p.h"
#include "screenshotdelayedcapture_p.h"
#include "snow_shot/presentation/screenshotcontentdrop.h"
#include "snow_shot/presentation/screenshotoverlaycanvaspresenter.h"
#include "snow_shot/presentation/screenshottoolbarpresentationstatefactory.h"
#include "snow_shot/app/mcp/screenshotmcpselection.h"
#include "snow_shot/app/mcp/mcpstylepatch.h"
#include "snow_shot/platform/screenshotnative.h"
#include <QJsonDocument>
#include <QThread>
#include <QSysInfo>
#include <cmath>
#include "snow_shot/platform/screenshotnative.h"
#ifdef Q_OS_MACOS
#include "snow_shot/presentation/apppermissionservice.h"
#include "snow_shot/platform/macos/recapturefocus.h"
#include "snow_shot/platform/macos/applicationactivation.h"
#include "snow_shot/platform/macos/screenshotsessionfocus.h"
#endif
#include "snow_shot/presentation/screenshotglobalmousedrag.h"
#include "snow_shot/presentation/pinnedwindowgroupmanager.h"
#include "snow_shot/network/snowshotapiclient.h"
#include "snow_shot/translation/translationservice.h"
#include "snow_shot/presentation/languagemanager.h"
#include "snow_shot/shortcuts/shortcutdisplayservice.h"

#include "snow_shot/app/editionfeatures.h"
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
#include "snow_shot/presentation/screenshotclipboardformularenderer.h"
#endif

#include "snow_shot/platform/physicalcursor.h"
#include "snow_shot/platform/windowcaptureexclusion.h"
#include "snow_shot/platform/windows/windowchrome.h"
#include "snow_shot/presentation/screenshotcaptureruntimeadapter.h"
#include "snow_shot/presentation/screenshotcapturestate.h"
#include "snow_shot/presentation/screenshotcaptureworkflow.h"
#include "../capture/camerashuttersound.h"
#include "snow_shot/presentation/screenshotcanvascolorsampler.h"
#include "snow_shot/presentation/screenshotcanvascolorsamplerwindow.h"
#include "snow_shot/presentation/screenshotclipboardservice.h"
#include "snow_shot/presentation/screenshotclipboardcontent.h"
#include "snow_shot/presentation/screenshotfilepinbatch.h"
#include "snow_shot/presentation/screenshotcopytracker.h"
#include "snow_shot/presentation/screenshotcolorpickercontroller.h"
#include "snow_shot/presentation/screenshotdisplayconfigurationobserver.h"
#include "snow_shot/platform/selectedfiles.h"
#include "snow_shot/presentation/screenshotdefaultstyles.h"
#include "snow_shot/presentation/canvasdrawingpreferences.h"
#include "snow_shot/presentation/screenshotcanvastoolstyles.h"
#include "snow_shot/presentation/screenshotdisplaysession.h"
#include "snow_shot/presentation/screenshotexportservice.h"
#include "snow_shot/presentation/screenshotexportartifact.h"
#include "snow_shot/presentation/screenshotopenwith.h"
#include "snow_shot/presentation/screenshothidpiimagescaling.h"
#include "snow_shot/presentation/screenshotclouduploadservice.h"
#include "snow_shot/presentation/screenshotexportcoordinator.h"
#include "snow_shot/presentation/screenshotimagefileservice.h"
#include "snow_shot/presentation/screenshotrecognitionfileexport.h"
#include "snow_shot/presentation/screenshotsaveasfiledialog.h"
#include "snow_shot/presentation/screenshotdialogowner.h"
#include "snow_shot/presentation/components/windowconfirmation.h"
#include "widgets/modal.h"
#include "widgets/message.h"
#include "snow_shot/presentation/screenshotactionresult.h"
#include "snow_shot/presentation/screenshotsilentexecution.h"
#include "snow_shot/presentation/screenshotrecognitionsessioncontroller.h"
#include "snow_shot/presentation/historypinplacement.h"
#include "snow_shot/presentation/screenshotgeometry.h"
#include "snow_shot/presentation/screenshothistoryservice.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/capturehistoryrepository.h"
#include "snow_shot/storage/settingsadapters.h"
#include "snow_shot/presentation/screenshotintelligentselectionmodel.h"
#include "snow_shot/presentation/screenshotinteractionstate.h"
#include "snow_shot/presentation/screenshotmessageservice.h"
#include "snow_shot/presentation/screenshotocrcontroller.h"
#include "snow_shot/presentation/screenshotocrrecognitionservice.h"
#include "snow_shot/presentation/screenshotocrproxyconfiguration.h"
#include "snow_shot/presentation/screenshotqrrecognitionservice.h"
#include "snow_shot/presentation/screenshotselectioneditworkflow.h"
#include "snow_shot/presentation/screenshotselectionexportuiservices.h"
#include "snow_shot/presentation/screenshotselectionlimits.h"
#include "snow_shot/presentation/screenshotselectionmodel.h"
#include "snow_shot/presentation/screenshotselectionresizeworkflow.h"
#include "snow_shot/presentation/screenshotselectionsettingsstore.h"
#include "snow_shot/presentation/screenshotuipreferences.h"
#include "snow_shot/presentation/screenshotscrollingcapturecontroller.h"
#include "snow_shot/presentation/screenshotoverlaycoordinator.h"
#include "snow_shot/presentation/screenshotoverlayinteractionadapter.h"
#include "snow_shot/presentation/screenshotoverlayinputhandler.h"
#include "snow_shot/presentation/screenshotoverlayshortcutcontroller.h"
#include "snow_shot/presentation/screenshotoverlaywindow.h"
#include "snow_shot/presentation/screenshotpresentationservices.h"
#include "snow_shot/presentation/screenshotpinnedwindow.h"
#include "snow_shot/presentation/screenshotselectorcoordinator.h"
#include "snow_shot/presentation/screenshotselectorworkflow.h"
#include "snow_shot/presentation/screenshotshortcutexitconfirmation.h"
#include "snow_shot/presentation/screenshottoolbarcommands.h"
#include "snow_shot/presentation/screenshottoolbarpresenter.h"
#include "snow_shot/presentation/screenshottoolbarwindow.h"
#include "snow_shot/presentation/screenshotwheelinput.h"
#include "snow_shot/presentation/screenshottoolcommandworkflow.h"
#include "snow_shot/presentation/screenrecordingcontroller.h"
#include "snow_shot/presentation/screenrecordingfolder.h"
#include "snow_shot/presentation/windowshortcutmanager.h"
#include "../pinned/screenshotpintoperfinstrumentation.h"
#include "../recording/screenshotrecordingworkflow.h"
#include "../capture/windowcaptureexclusion.h"
#include "../capture/windowinputtransparency.h"
#include "../capture/screenshotcaptureinputblockers.h"

#include "snow_draw_qt/snow_canvas_runtime.h"
#include "snow_draw_qt/snow_canvas_widget.h"
#include "widgets/color_picker.h"
#include <QApplication>
#include <QClipboard>
#include <QCoreApplication>
#include <QCursor>
#include <QDir>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFileInfo>
#include <QGuiApplication>
#include <QProcessEnvironment>
#include <QPointer>
#include <QRectF>
#include <QScreen>
#include <QScopedValueRollback>
#include <QSet>
#include <QUrl>
#include <QMimeData>
#include <QTimer>
#include <QWindow>

#include <algorithm>
#include <QHash>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#if defined(Q_OS_WIN) || defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {
constexpr auto kCopyMessageKey = "screenshot-copy";
constexpr auto kSaveMessageKey = "screenshot-save";
constexpr auto kImageEditingMessageKey = "screenshot-image-editing";
constexpr auto kPinClipboardMessageKey = "screenshot-pin-clipboard";
constexpr auto kPinHistoryMessageKey = "screenshot-pin-history";
constexpr int kRecaptureHideTimeoutMs = 1000;
constexpr int kRecaptureHidePollIntervalMs = 10;

using ExportTrigger = snow_shot::storage::ExportTrigger;
using ExportTask = snow_shot::storage::ExportTask;

bool subscribePinnedImage(const ScreenshotPinnedSelectionResultHandle& result, QObject* receiver,
                          std::function<void(QImage)> ready) {
    return result.subscribe(receiver, [ready = std::move(ready)](bool succeeded, QImage image) {
        ready(succeeded ? std::move(image) : QImage{});
    });
}

using CaptureAction = ScreenshotController::CaptureAction;
using snow_shot::presentation::ScreenshotCaptureCommand;
using snow_shot::presentation::ScreenshotCopyTracker;
using ClipboardPublication = ScreenshotClipboardService::PublicationId;
using ActionOutcome = ScreenshotActionResult::Outcome;

enum class ActionFeedback { Capture, Desktop };

struct CaptureStartOptions {
    CaptureAction action = CaptureAction::None;
    ScreenshotCaptureWorkflow::StartMode mode = ScreenshotCaptureWorkflow::StartMode::Normal;
    ScreenshotController::CaptureOrigin origin = ScreenshotController::CaptureOrigin::Other;
    QString historyRecordId{};
};

struct CaptureCommandInvocation {
    ActionFeedback feedback = ActionFeedback::Capture;
    bool quickOcr = false;
    bool directExport = false;
};

struct PendingCaptureCommand {
    const ScreenshotCaptureCommand* command = nullptr;
    CaptureCommandInvocation invocation;

    [[nodiscard]] bool copiesRecognizedText() const {
        return command && invocation.directExport &&
               (command->pending == CaptureAction::RecognizeText ||
                command->pending == CaptureAction::RecognizeTextAndCopy);
    }
};

struct CaptureActionStart {
    // A duplicate request or a locally reported failure can consume the input
    // without starting an export. Only Started changes the toolbar selection.
    enum Status { Rejected, Started, Consumed };
    Status status = Rejected;
    QString error{};

    [[nodiscard]] bool handled() const {
        return status != Rejected;
    }
};

QString captureActionMessage(CaptureAction action, bool success) {
    switch (action) {
    case CaptureAction::Copy:
        return success ? QCoreApplication::translate("ScreenshotController",
                                                     "Screenshot copied to clipboard")
                       : QCoreApplication::translate(
                             "ScreenshotController",
                             "The screenshot could not be copied to the clipboard");
    case CaptureAction::Pin:
        return success ? QCoreApplication::translate("ScreenshotController",
                                                     "Screenshot pinned to screen")
                       : QCoreApplication::translate("ScreenshotController",
                                                     "The selected screenshot could not be pinned");
    case CaptureAction::RecognizeText:
    case CaptureAction::RecognizeTextAndCopy:
        return success
                   ? QCoreApplication::translate("ScreenshotController", "Text copied to clipboard")
                   : QCoreApplication::translate("ScreenshotRecognitionSessionController",
                                                 "Text recognition failed");
    case CaptureAction::QuickSave:
        return success ? QCoreApplication::translate("ScreenshotController", "Screenshot saved")
                       : QCoreApplication::translate("ScreenshotController",
                                                     "The screenshot could not be saved");
    default:
        Q_UNREACHABLE();
    }
}

struct RecognitionCopyMessages {
    QString success;
    QString empty;
};

RecognitionCopyMessages recognitionCopyMessages(ScreenshotRecognitionMode mode, bool translate) {
    using Mode = ScreenshotRecognitionMode;
    switch (mode) {
    case Mode::Text:
        if (translate)
            return {QCoreApplication::translate("ScreenshotController",
                                                "Translation results copied to clipboard"),
                    QCoreApplication::translate("ScreenshotController", "No text recognized")};
        return {QCoreApplication::translate("ScreenshotController", "Text copied to clipboard"),
                QCoreApplication::translate("ScreenshotController", "No text recognized")};
    case Mode::Table:
        return {QCoreApplication::translate("ScreenshotController", "Table copied to clipboard"),
                QCoreApplication::translate("ScreenshotController", "No table recognized")};
    case Mode::Document:
        return {QCoreApplication::translate("ScreenshotController", "Document copied to clipboard"),
                QCoreApplication::translate("ScreenshotController", "No document recognized")};
    case Mode::Latex:
        return {QCoreApplication::translate("ScreenshotController",
                                            "LaTeX formula copied to clipboard"),
                QCoreApplication::translate("ScreenshotController", "No LaTeX formula recognized")};
    case Mode::Qr:
        return {QCoreApplication::translate("ScreenshotController",
                                            "Barcode content copied to clipboard"),
                QCoreApplication::translate("ScreenshotController", "No barcode recognized")};
    case Mode::Markdown:
        return {
            QCoreApplication::translate("ScreenshotController", "Markdown copied to clipboard"),
            QCoreApplication::translate("ScreenshotController", "No Markdown content recognized")};
    case Mode::Html:
        return {QCoreApplication::translate("ScreenshotController", "HTML copied to clipboard"),
                QCoreApplication::translate("ScreenshotController", "No HTML content recognized")};
    }
    Q_UNREACHABLE();
}

void showSilentResult(bool success, QString text) {
    adqt::widgets::AdMessage::Request message;
    message.type =
        success ? adqt::widgets::AdMessage::Type::Success : adqt::widgets::AdMessage::Type::Error;
    message.content = std::move(text);
    adqt::widgets::AdMessageService::openOnCursorScreen(std::move(message));
}

struct ScreenshotImageOutputOptions {
    ScreenshotExportTasks tasks;
    qreal imageScale = 1.0;
    ScreenshotCopyTracker::Handle copy{};
    ActionFeedback feedback = ActionFeedback::Capture;
    QString successMessage{};
};

ScreenshotActionResult fileActionResult(const ScreenshotExportTaskResult& result) {
    if (result.succeeded())
        return {ActionOutcome::Succeeded};
    if (result.failureStage == ScreenshotExportFailureStage::Cancelled)
        return {ActionOutcome::Cancelled};
    return {ActionOutcome::Failed, result.error};
}

QString exportQueueFullMessage() {
    return QCoreApplication::translate("ScreenshotController",
                                       "The screenshot export queue is full");
}

QString scrollingImagePreparationError() {
    return QCoreApplication::translate("ScreenshotController",
                                       "The scrolling screenshot could not be prepared");
}

#if SNOW_SHOT_ENABLE_DOCUMENT_RECOGNITION || SNOW_SHOT_ENABLE_IMAGE_CONVERSION ||                  \
    SNOW_SHOT_ENABLE_LATEX_RECOGNITION || SNOW_SHOT_ENABLE_QR_RECOGNITION ||                       \
    SNOW_SHOT_ENABLE_TABLE_RECOGNITION
ScreenshotExportJobHandle saveRecognitionFile(QObject* receiver,
                                              ScreenshotRecognitionFileSnapshot snapshot,
                                              QString path,
                                              std::optional<QString> quickSaveBaseName,
                                              ScreenshotExportCoordinator::Completion complete) {
    const auto workingBytes = ScreenshotRecognitionFileExport::estimatedWorkingBytes(snapshot);
    return ScreenshotExportCoordinator::shared().submit(
        receiver, ScreenshotExportCoordinator::Priority::Foreground,
        [snapshot = std::move(snapshot), path = std::move(path),
         baseName =
             std::move(quickSaveBaseName)](const ScreenshotExportCancellation& cancellation) {
            const auto cancelled = [&] { return cancellation.isCancellationRequested(); };
            const auto saved =
                baseName
                    ? ScreenshotRecognitionFileExport::quickSave(snapshot, path, *baseName,
                                                                 cancelled)
                    : ScreenshotRecognitionFileExport::saveToPath(snapshot, path, true, cancelled);
            if (!saved.succeeded())
                return ScreenshotExportTaskResult::failure(
                    saved.wasCancelled ? ScreenshotExportFailureStage::Cancelled
                                       : ScreenshotExportFailureStage::File,
                    saved.error);
            ScreenshotExportTaskResult result;
            result.savedPath = saved.path;
            return result;
        },
        std::move(complete), workingBytes);
}
#endif

struct ScreenshotSelectionImageOutput {
    ScreenshotExportSource source;
    qreal scale = 1.0;
    QSize sourceSize{};

    [[nodiscard]] QSize outputSize() const {
        return screenshotHiDpiImageSize(sourceSize, scale);
    }

    [[nodiscard]] ScreenshotExportSource scaledSource() && {
        return std::move(source).withOutputScale(scale);
    }

    [[nodiscard]] std::shared_ptr<ScreenshotExportArtifact>
    makeArtifact(ScreenshotExportTasks& tasks) && {
        // Share native rows when a follow-up pin also needs original-size pixels.
        if (scale != 1.0 && tasks.pin && !tasks.pinSource) {
            tasks.pinSource = std::make_shared<ScreenshotExportArtifact>(std::move(source));
            source = ScreenshotExportSource::fromArtifact(tasks.pinSource);
        }
        return std::make_shared<ScreenshotExportArtifact>(std::move(*this).scaledSource());
    }
};

using ScrollingImageReady = std::function<void(ScreenshotSelectionImageOutput)>;

template <typename Function> class ScopeExit final {
  public:
    explicit ScopeExit(Function function) : m_function(std::move(function)) {}
    ScopeExit(const ScopeExit&) = delete;
    ScopeExit& operator=(const ScopeExit&) = delete;
    ScopeExit(ScopeExit&& other) noexcept
        : m_function(std::move(other.m_function)), m_active(std::exchange(other.m_active, false)) {}
    ~ScopeExit() {
        if (m_active) {
            m_function();
        }
    }

  private:
    Function m_function;
    bool m_active = true;
};

template <typename Function> ScopeExit<Function> makeScopeExit(Function function) {
    return ScopeExit<Function>(std::move(function));
}

} // namespace

struct ScreenshotController::Impl final : public ScreenshotToolbarCommandSink,
                                          public ScreenshotSelectionToolbarCommandSink {
    using CapturedDisplay = CapturedDisplayModel;

    using PendingSelectionAction = ScreenshotController::CaptureAction;

    explicit Impl(ScreenshotController& controller,
                  snow_shot::presentation::PinnedWindowGroupManager* groupManager,
                  ScreenshotOcrRecognitionPort* sharedOcrRecognition,
                  SnowShotApiClient* sharedApiClient,
                  std::shared_ptr<ScreenshotCopyTracker> copyTracker);

    void createPresentationInfrastructure();
    void createSelectionWorkflows();
    [[nodiscard]] bool ensureRecognitionFeature();
    [[nodiscard]] bool ensureScrollingFeature();
    [[nodiscard]] bool ensureRecordingFeature();
    [[nodiscard]] bool ensureExportFeature();
    void restoreSelectionPreferences();
    [[nodiscard]] bool ensureCanvasSamplingUi();
    auto deactivateRecognition(
        ScreenshotToolActivationReason reason = ScreenshotToolActivationReason::Command);
    void invalidateRecognitionSession();
    void createSelectorWorkflow();
    void createToolCommandWorkflow();
    void createCaptureRuntimeAdapter();
    void createCaptureWorkflow();
    void createHistoryService();
    bool screenshotCursorVisible() const override {
        return m_displaySession.cursorVisible;
    }
    bool screenshotCursorAvailable() const override;
    bool setScreenshotCursorVisible(bool visible) override;
    void createDisplayConfigurationObserver();
    void createOverlayInputPipeline();
    void createToolbarCommands();
    void connectSelectorSignals();
    void reloadUiPreferences();
    snow_shot::SmartSelectionMode smartSelectionModeForCurrentRequest() const;
    void updateSmartSelectionSettingForCurrentSession(snow_shot::SmartSelectionMode mode);
    void shutdown();
    void handleCapturePresented();
    void invalidateDelayedCapture();
    void resetPendingCaptureRequest();
    [[nodiscard]] std::function<void()> beginSelectionCaptureActivity();
    [[nodiscard]] bool beginCapture(CaptureStartOptions options = {},
                                    snow_shot::presentation::FirstPresentation completion = {});
    void setPendingSelectionAction(PendingSelectionAction action, CaptureOrigin origin);
    [[nodiscard]] ScreenshotCaptureWorkflow::PresentationMode
    capturePresentation(CaptureOrigin origin) const;
    CaptureCommandInvocation commandInvocation(const ScreenshotCaptureCommand& command,
                                               CaptureOrigin origin, bool quickOcr) const;
    void showDesktopActionResult(CaptureAction action, ScreenshotActionResult result);
    CaptureActionStart copyRecognitionInBackground(CaptureAction action, bool userInitiated = true);
    void prepareGlobalMouseSelection();
    void updateGlobalMousePointer(const QPointF& canvasPosition);
    void applyGlobalMouseDrag();
    void finishGlobalMouseDragIfReleased(bool finishReleased);
    QPointF globalMouseCanvasPosition(const QPointF& point) const;
    void endGlobalMouseDrag();
    void handleSelectionConfirmed();
    void startAutomaticQrRecognition();
    void scheduleAutomaticQrRecognition();
    void synchronizeAutomaticQr();
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
    void cancelScheduledAutomaticQrRecognition();
    void tryStartScheduledAutomaticQrRecognition();
#endif
    void synchronizeQrToolbar();
    [[nodiscard]] ScreenshotSelectionRestoreTarget selectionRestoreTarget() const;
    [[nodiscard]] bool selectPreviousSelection(bool previous = true);
    void handleAutomaticTextRecognitionAction(bool available);
    void scheduleCaptureAvailabilityUpdate();
    void scheduleIdleCheck();
    [[nodiscard]] bool canBeginCapture(bool includeCaptureSuspension = true,
                                       bool includePreparation = true) const;
    [[nodiscard]] ScreenshotOverlayWindow* overlayUnderCursor() const;
    [[nodiscard]] ScreenshotOverlayWindow* overlayForWidget(QWidget* widget) const;
    [[nodiscard]] ScreenshotOverlayWindow* keyboardOwnerOverlay() const;
    void rememberKeyboardOwner(QWidget* widget = nullptr);
    void restoreKeyboardOwnerQueued(ScreenshotOverlayWindow* overlay);
    [[nodiscard]] snow_shot::presentation::ScreenshotCaptureCommandState
    commandState(const snow_shot::presentation::ScreenshotCaptureCommand& command) const;
    [[nodiscard]] bool recognitionSelectionTooLarge() const;
    [[nodiscard]] ScreenshotImageAvailability imageAvailability() const;
    bool invoke(ScreenshotToolbarCommandSink::Action action) override;
    bool invokeCaptureCommand(const ScreenshotCaptureCommand& command,
                              CaptureCommandInvocation invocation);
    bool canActivateDrawingShortcut(const QString& toolId) const;
    [[nodiscard]] bool activateScreenshotShortcut(const QString& actionId,
                                                  CaptureOrigin origin = CaptureOrigin::Other);
    [[nodiscard]] bool requestCancelCaptureViaShortcut();
    void setHistoryLoadingMessageVisible(bool visible);
    [[nodiscard]] bool canStartScrollingScreenshot() const;
    [[nodiscard]] bool requestScrollingScreenshot(ScreenshotScrollingRecognitionMode mode,
                                                  bool fromMcp = false);
    [[nodiscard]] bool beginScrollingScreenshot(ScreenshotScrollingRecognitionMode mode,
                                                bool presentationJustHidden);
    void showScrollingInterfacePrompt(ScreenshotOverlayWindow* dialogOwner,
                                      ScreenshotScrollingRecognitionMode mode, bool fromMcp);
    void cancelPendingScrollingStart(bool restorePresentation);
    void restoreScrollingStartPresentation();
    [[nodiscard]] bool stopScrollingCapture(bool restoreScreenshotPresentation);
    [[nodiscard]] std::optional<QRect> activeScrollingViewport() const;
    // A viewport can move independently of the editable selection during an async handoff.
    struct CaptureSelectionRevision {
        quint64 captureEpoch;
        quint64 selectionRevision;
        std::optional<QRect> viewport;
        bool operator==(const CaptureSelectionRevision&) const = default;
    };
    [[nodiscard]] CaptureSelectionRevision captureSelectionRevision() const {
        return {m_captureEpoch, m_selection.changeRevision(), activeScrollingViewport()};
    }
    [[nodiscard]] QRect captureBounds() const;
    [[nodiscard]] QRectF dialogSelectionBounds() const;
    void placeScrollingToolbar(WId previousId);
    void activateEditingTool(std::optional<SnowCanvasTool> canvasTool,
                             ScreenshotToolActivationReason reason);
    [[nodiscard]] bool activateTool(ScreenshotActiveTool tool,
                                    ScreenshotToolActivationReason reason);
    [[nodiscard]] auto toolActivationGuard() const;
    [[nodiscard]] auto beginToolActivation();
    void syncActiveTool();
    void commitRecognitionTool(ScreenshotActiveTool tool);
    enum class RecognitionIntent { Activate, Restore };
    CaptureActionStart
    activateRecognitionTool(ScreenshotActiveTool tool,
                            RecognitionIntent intent = RecognitionIntent::Activate,
                            CaptureCommandInvocation invocation = {});
    void activateRecognitionToolForSelection(ScreenshotActiveTool tool);
    [[nodiscard]] std::optional<quint64> beginImageExport();
    enum class ShutterSoundTiming { CaptureStart, ExportStart };
    [[nodiscard]] bool shouldPlayShutterSound(ShutterSoundTiming timing) const;
    void playExportShutterSound(bool userInitiated = true);
    [[nodiscard]] bool imageExportCurrent(quint64 generation) const;
    [[nodiscard]] bool imageExportNotificationCurrent(quint64 generation) const;
    [[nodiscard]] bool finishImageExport(quint64 generation);
    [[nodiscard]] bool hasPendingExports() const;
    void terminateCapture(ScreenshotCaptureEndReason reason);
    void detachCaptureForExport(
        ScreenshotCaptureFocusDisposition focus = ScreenshotCaptureFocusDisposition::KeepCurrent,
        std::optional<quint64> deferredGeneration = std::nullopt);
    void scheduleDeferredExportCleanup(quint64 generation);
    void completeScrollingResultExport(quint64 generation);
    void restoreToolUiAfterScrollingCapture();
    [[nodiscard]] bool resetCanvasEditingState(bool preserveTool = false);
    [[nodiscard]] bool prepareCanvasForImageExport(bool preserveTool = false);
    [[nodiscard]] bool prepareHistoryCandidate(std::optional<ScreenshotHistoryEntry>* candidate);
    [[nodiscard]] QPoint canvasColorPhysicalPositionAt(ScreenshotOverlayWindow* overlay,
                                                       const QPointF& localPosition) const;
    [[nodiscard]] QImage canvasColorPreviewAtPhysicalPoint(ScreenshotOverlayWindow* overlay,
                                                           const QPoint& physicalPosition);
    void updateCanvasColorSamplingPreview(ScreenshotOverlayWindow* overlay,
                                          const QPointF& localPosition);
    void updateCanvasColorSamplingPreviewAtPhysicalPoint(ScreenshotOverlayWindow* overlay,
                                                         const QPoint& physicalPosition);
    void setCanvasColorSamplingActive(bool enabled);
    void setCanvasColorSamplingShortcutScope(bool enabled);
    void clearCanvasColorSampling();
    [[nodiscard]] bool moveCursorOnePixel(const QPoint& direction);
    [[nodiscard]] bool canRecapture() const;
    void prepareRecaptureWindows(quint64 generation);
    void waitForRecaptureWindowsHidden(quint64 generation);
    void beginRecaptureCapture(quint64 generation,
                               const QVector<std::uint32_t>& excludedWindowIds = {});
    void finishRecapture(bool succeeded, bool reportFailure);
    void restoreRecaptureWindows();

    void undoCanvasEdit() override;
    void redoCanvasEdit() override;
    void requestRecapture() override;
    void setSelectionBackgroundOpacityPercent(int percent) override {
        updateSelectionBackgroundOpacity(percent, false);
    }
    void previewSelectionBackgroundOpacity(std::optional<int> percent) override {
        if (percent && !canEditSelectionBackground())
            return;
        if (m_interaction.setSelectionBackgroundPreviewOpacity(percent))
            m_presentationServices->requestSelectionEffectPresentation();
    }
    void adjustSelectionBackgroundOpacityFromWheel(int steps) override {
        updateSelectionBackgroundOpacity(snow_shot::presentation::wheelBackgroundPercent(
                                             m_selection.backgroundOpacityPercent(), steps),
                                         true);
    }
    void updateSelectionBackgroundOpacity(int percent, bool continuous) {
        if (!canEditSelectionBackground())
            return;
        if (m_selection.setBackgroundOpacityPercent(percent)) {
            m_selectionSettings->setBackgroundOpacityPercent(
                m_selection.backgroundOpacityPercent());
            if (continuous)
                m_presentationServices->requestSelectionEffectPresentation();
            else
                m_presentationServices->updateOverlayState();
        }
    }
    void adjustSelectionBackgroundBlurFromWheel(int steps) override {
        updateSelectionBackgroundBlur(snow_shot::presentation::wheelBackgroundPercent(
                                          m_selection.backgroundBlurPercent(), steps),
                                      true);
    }
    void setSelectionBackgroundBlurPercent(int percent) override {
        updateSelectionBackgroundBlur(percent, false);
    }
    void updateSelectionBackgroundBlur(int percent, bool continuous) {
        const bool clearedPreview = m_interaction.setSelectionBackgroundPreviewBlur(std::nullopt);
        if (canEditSelectionBackground() && m_selection.setBackgroundBlurPercent(percent)) {
            m_selectionSettings->setBackgroundBlurPercent(m_selection.backgroundBlurPercent());
            if (continuous)
                m_presentationServices->requestSelectionEffectPresentation();
            else
                m_presentationServices->updateOverlayState();
        } else if (clearedPreview) {
            m_presentationServices->requestSelectionEffectPresentation();
        }
    }
    void previewSelectionBackgroundBlur(std::optional<int> percent) override {
        if (percent && !canEditSelectionBackground())
            return;
        if (m_interaction.setSelectionBackgroundPreviewBlur(percent))
            m_presentationServices->requestSelectionEffectPresentation();
    }
    bool canEditSelectionBackground() const {
        return m_interaction.canEditSelectionProperties() && !m_interaction.dragging() &&
               m_selection.backgroundEditorAvailable();
    }
    void setSelectionBackgroundPreviewVisible(bool visible) override {
        if ((visible && !canEditSelectionBackground()) ||
            m_interaction.selectionBackgroundPreviewVisible() == visible)
            return;
        m_interaction.setSelectionBackgroundPreviewVisible(visible);
        m_presentationServices->updateOverlayState();
    }
    void setLayoutCompaction(bool enabled, int spacing) override {
        if (!m_interaction.canEditSelectionProperties() || m_interaction.dragging() ||
            !m_selection.layoutCompactionAvailable())
            return;
        if (m_selection.setLayoutCompaction({enabled, spacing})) {
            m_selectionSettings->setLayoutCompaction(m_selection.layoutCompaction());
            m_presentationServices->updateOverlayState();
        }
    }
    void setScreenshotRegionType(int type) override {
        m_overlayInputHandler->setRegionType(ScreenshotRegionType(type));
    }
    void addScreenshotRegion() override {
        m_overlayInputHandler->beginRegionOperation(false);
    }
    void subtractScreenshotRegion() override {
        m_overlayInputHandler->beginRegionOperation(true);
    }
    void setSelectionDisplayUnit(ScreenshotSelectionDisplayUnit unit) override;
    void setSelectionToolbarHidden(bool hidden) override;
    void setMoveTool() override;
    void setCanvasTool(SnowCanvasTool tool) override;
    void prepareAutoFilter();
    void fillAutoFilterCategory(const QString& category) override {
        if (m_autoFilterController) {
            m_autoFilterController->fillCategory(category);
        }
    }
    void setWatermarkConfigFromToolbar(const SnowCanvasWatermarkConfig& config) override;
    void setSpotlightConfigFromToolbar(const SnowCanvasSpotlightConfig& config) override;
    void previewSpotlightFromToolbar(const SnowCanvasSpotlightConfig& config) override;
    void previewWatermarkFromToolbar(const SnowCanvasWatermarkConfig& config) override;
    void setFilterStyleFromToolbar(const SnowCanvasFilterStyle& style, quint32 properties) override;
    void setOcrTool() override;
    void recognizeTextAndCopy() override;
    void enableCopyAfterRecognitionFromToolbar() override;
    void setTextTranslationTool() override;
    void setTableTool() override;
    void setDocumentTool() override;
    void openDocumentFile() override;
    void setQrTool() override;
    void setLatexTool() override;
    void setMarkdownTool() override;
    void setHtmlTool() override;
    void setRecognitionModel(const QString& selection) override;
    void mergeTableSelection() override;
    void splitTableSelection() override;
    void resetTable() override;
    void openSpreadsheetFile() override;
    void setShowOriginalImage(bool show) override;
    void toggleTextEditing() override;
    void toggleTextTranslation() override;
    void jumpToTranslationPage() override;
    void resetTextEditing() override;
    void openTextTranslationSettings() override;
    void convertTextCase(snow_shot::OcrCaseConversion conversion) override;
    void applyTextFormatting(const QString& value) override;
    void applyTextPunctuation(const QString& value) override;
    void applyTextRecognitionModel(const QString& value, bool translate) override;
    void applyTextTargetLanguage(const QString& language) override;
    void requestTextTranslationServices() override;
    void applyTextTranslationService(const QString& service) override;
    void startScrollingScreenshot() override;
    void splitScrollingScreenshot() override;
    void setScrollingScreenshotRecognitionMode(ScreenshotScrollingRecognitionMode mode) override;
    void setScrollingScreenshotAutoScroll(bool enabled) override;
    void setScrollingScreenshotAutoScrollReversed(bool reversed) override;
    void setScrollingScreenshotAutoScrollIntervalMs(int milliseconds) override;
    void beginScrollingSelectionMove(ScreenshotScrollingRecognitionMode axis,
                                     QPointF position) override;
    void updateScrollingSelectionMove(QPointF position) override;
    void endScrollingSelectionMove() override;
    void pinSelectionToScreen() override {
        pinSelection(true);
    }
    CaptureActionStart pinSelection(bool userInitiated,
                                    ActionFeedback feedback = ActionFeedback::Capture);
    void pinWindowSelectionToScreen() override;
    [[nodiscard]] ScreenshotExportSource::ImagePinPlacement
    scrollingPinPlacement(const QRect& viewport) const;
    void cancelLivePinInitialization();
    void completePinExport(bool success, quint64 generation,
                           std::shared_ptr<ScreenshotExportArtifact> artifact,
                           std::shared_ptr<std::optional<ScreenshotHistoryEntry>> historyCandidate,
                           ScreenshotImageOutputOptions output, bool scrolling);
    void pinClipboardContentToScreen();
    using ClipboardPin = std::shared_ptr<ScreenshotClipboardPin>;
    ClipboardPin beginClipboardPin(QScreen* screen,
                                   snow_shot::storage::PinnedSourceIdentity identity = {});
    void pinCopiedArtifact(ScreenshotExportTasks::Artifact artifact, const ClipboardPin& pin);
    void pinClipboardSnapshot(const ClipboardPin& pin);
    using ClipboardPresenter = std::function<void(std::optional<ScreenshotClipboardContent>)>;
    ClipboardPresenter clipboardPresenter(const ClipboardPin& pin);
    void pinHistoryRecord(const QString& recordId);
    void pinSelectedFilesToScreen(snow_shot::platform::SelectedFileTarget target);
    void cancelContentPin();
    [[nodiscard]] bool clipboardPinPending() const;
    void cancelHistoryPins();
    ScreenshotFilePinBatch::Present
    filePinPresenter(QScreen* screen, snow_shot::storage::PinnedWindowCreationSource source,
                     ScreenshotFilePinBatch::DuplicateFilter filter,
                     bool initialAnnotationMode = false,
                     ScreenshotSelectionExportUiServices::PinnedCompletion completion = {});
    ScreenshotFilePinBatch::DuplicateFilter filePinDuplicateFilter(const QString& action);
    void restorePinnedWindows();
    void restoreActivePinnedGroupWindows();
    void printSelection() override;
    void airDropSelection() override;
    void openSelectionInAnotherApp() override;
    void cancelNativeImageDialog();
    void saveSelectionToFile() override;
    [[nodiscard]] bool imageHandoffAllowed() const;
    void openSelectionInImageEditor() override;
    void cancelImageEditingHandoff();
    void saveSelectionWithSnowDialog();
    void saveRecognitionResultWithSystemDialog(const ScreenshotRecognitionFileSnapshot& snapshot);
#if SNOW_SHOT_ENABLE_DOCUMENT_RECOGNITION
    [[nodiscard]] CaptureActionStart
    saveRecognizedDocument(ScreenshotRecognitionFileSnapshot snapshot, QString path,
                           std::optional<QString> quickSaveBaseName = std::nullopt);
#endif
    [[nodiscard]] ScreenshotSelectionImageOutput selectionImageOutput(ScreenshotExportTasks& tasks);
    [[nodiscard]] bool requestScrollingImageOutput(
        ScrollingImageReady ready, std::function<void()> failed,
        ScreenshotScrollingCaptureController::SnapshotCancellationCallback cancelled = {});
    void requestScrollingImageInCapture(const QString& messageKey, ScrollingImageReady ready,
                                        std::function<bool()> releaseIfPending = {});
    [[nodiscard]] std::function<void()>
    detachedExportFailure(quint64 generation, QString error,
                          ActionFeedback feedback = ActionFeedback::Capture,
                          ClipboardPublication publication = 0);
    void prepareFollowUpPin(ScreenshotExportTasks& tasks,
                            std::optional<QRect> recognitionBounds = std::nullopt);
    [[nodiscard]] std::shared_ptr<ScreenshotExportArtifact>
    nativeImageOutputArtifact(ScreenshotExportTasks& tasks);
    void
    saveSelectionWithSystemDialog(ScreenshotSelectionImageOutput output,
                                  std::shared_ptr<std::optional<ScreenshotHistoryEntry>> history,
                                  ScreenshotExportTasks tasks);
    void quickSaveSelection() override {
        quickSaveSelection(ActionFeedback::Capture);
    }
    CaptureActionStart quickSaveSelection(ActionFeedback feedback);
    struct DetachedImageExport {
        quint64 generation;
        std::shared_ptr<ScreenshotExportArtifact> artifact;
        std::shared_ptr<std::optional<ScreenshotHistoryEntry>> history;
        ScreenshotExportTasks tasks;
    };
    CaptureActionStart
    startDetachedImageExport(const snow_shot::storage::ScreenshotExportContext& names,
                             ScreenshotExportTasks tasks, ActionFeedback feedback,
                             ScreenshotCaptureFocusDisposition focus,
                             std::function<bool(DetachedImageExport)> submit);
    void uploadSelectionToCloud() override;
    void cancelCloudUpload();
    QPointer<ScreenshotCloudUploadJob> m_cloudUploadJob;
    bool m_cloudUploadPreparing = false;
    quint64 m_cloudUploadGeneration = 0;
    [[nodiscard]] qreal imageExportScale() const;
    void saveSourceToFile(ScreenshotSelectionImageOutput output, const QString& outputPath,
                          ScreenshotImageFileFormat format, ScreenshotPdfOptions pdf,
                          ScreenshotImageEncodingOptions encoding, quint64 generation,
                          std::shared_ptr<std::optional<ScreenshotHistoryEntry>> historyCandidate,
                          ScreenshotExportTasks tasks);
    void completeFileSave(ScreenshotExportTaskResult result, quint64 generation,
                          std::shared_ptr<std::optional<ScreenshotHistoryEntry>> historyCandidate,
                          snow_shot::storage::CaptureHistorySource historySource,
                          std::shared_ptr<ScreenshotExportArtifact> artifact = {},
                          bool manualSave = true,
                          ActionFeedback feedback = ActionFeedback::Capture);
    void cancelCapture() override;
    void cancelCaptureWithFocus(ScreenshotCaptureFocusDisposition focus);
    void copySelectionToClipboard() override;
    CaptureActionStart copySelection(bool userInitiated,
                                     ActionFeedback feedback = ActionFeedback::Capture);
    void publishRecognitionPayload(std::unique_ptr<QMimeData> mime,
                                   ScreenshotClipboardService::PublicationId publication,
                                   ScreenshotImageOutputOptions output, bool userInitiated);
    snow_shot::storage::ScreenshotExportContext captureExportContext(const QString& directory,
                                                                     const QString& filename) const;
    ScreenshotExportTasks tasksFor(ExportTrigger trigger, bool userInitiated = true);
    void saveImageForCopy(QImage image, quint64 generation, ScreenshotImageOutputOptions output,
                          snow_shot::storage::CaptureHistorySource historySource,
                          std::shared_ptr<std::optional<ScreenshotHistoryEntry>> historyCandidate,
                          std::optional<ScreenshotClipboardPlacement> placement = {},
                          std::optional<ScreenshotClipboardAppearance> appearance = {});
    void exportArtifact(std::shared_ptr<ScreenshotExportArtifact> artifact, quint64 generation,
                        ScreenshotImageOutputOptions output,
                        snow_shot::storage::CaptureHistorySource historySource,
                        std::shared_ptr<std::optional<ScreenshotHistoryEntry>> historyCandidate);
    void completeCopyExport(bool success, quint64 generation,
                            snow_shot::storage::CaptureHistorySource historySource,
                            std::shared_ptr<std::optional<ScreenshotHistoryEntry>> historyCandidate,
                            std::shared_ptr<ScreenshotExportArtifact> artifact = {});
    void
    publishHistoryResult(std::shared_ptr<std::optional<ScreenshotHistoryEntry>> historyCandidate,
                         snow_shot::storage::CaptureHistorySource historySource,
                         std::shared_ptr<ScreenshotExportArtifact> artifact = {});
    void startScreenRecording() override;
    void replicateStyleEdit(const SnowCanvasStyleEdit& edit, SnowCanvasWidget* source) override {
        m_displaySession.forEachOverlay([&](qsizetype, ScreenshotOverlayWindow* overlay) {
            if (overlay != nullptr && overlay->canvas() != nullptr && overlay->canvas() != source) {
                snow_shot::presentation::replicateScreenshotStyleEdit(*overlay->canvas(), edit);
            }
        });
    }
    void setShapeStyleFromToolbar(const SnowCanvasShapeStyle& style, quint32 properties,
                                  SnowCanvasShapeKind kind) override;
    void setTextStyleFromToolbar(const SnowCanvasTextStyle& style, quint32 properties) override;
    void setSequenceNumberStyleFromToolbar(const SnowCanvasSerialNumberStyle& style) override;
    void setSequenceNumberStyleFromToolbar(const SnowCanvasSerialNumberStyle& style,
                                           quint32 properties);
    void decrementSelectedSequenceNumbers() override;
    void incrementSelectedSequenceNumbers() override;
    void createTextForSelectedSequenceNumber() override;
    void reorderSelectedElements(SnowCanvasSelectionOrder order) override;
    void alignSelectedElements(SnowCanvasSelectionAlignment alignment) override;
    void setSelectedElementsOpacity(qreal opacity) override;
    void duplicateSelectedElements() override;
    QByteArray selectedDrawTemplatePayload() override;
    void insertDrawTemplate(const QByteArray& payload) override;
    void deleteSelectedElements() override;
    void deleteAllElements() override;
    void repositionToolbarForContentChange() override;
    void repositionToolbarForPresentationChange() override;
    void toggleSelectionAspectRatioLockFromToolbar() override;
    void
    setSelectionAspectRatioPresetFromToolbar(ScreenshotSelectionAspectRatioPreset preset) override;
    ScreenshotSelectionToolbarQuickSets selectionQuickSetsForToolbar() const override;
    void applySelectionParamsFromToolbar(const ScreenshotSelectionParams& params) override;
    void openSelectionResizeModalFromToolbar() override;
    void hideColorPickersForScreenshotUi() override;
    void hideColorPicker();
    void updateGuideLinesForScreenshotUi(const QPoint& globalPosition) override;
    void beginCanvasColorSampling(adqt::widgets::AdColorPicker* picker) override;
    void adjustSelectionFromToolbar(int minDx, int minDy, int maxDx, int maxDy) override;
    void setSelectionCornerRadiusFromToolbar(int radius) override;
    void setSelectionEffectWidthFromToolbar(int effectWidth) override;
    void adjustSelectionEffectsFromWheel(int radiusDelta, int effectDelta) override {
        m_selectionEditWorkflow->adjustSelectionEffectsFromWheel(radiusDelta, effectDelta);
    }
    void setSelectionToolbarHovered(bool hovered) override;
    void setSelectionToolbarPopupVisible(bool visible) override;

    ScreenshotController& owner;
    std::shared_ptr<ScreenshotCopyTracker> m_copies;
    ScreenshotDeferredPresentation m_deferredPresentation;
    ScreenshotDelayedCapture m_delayedCapture;
    std::function<std::function<void()>()> m_prepareCaptureAcquisition;
    bool m_capturePreparing = false;
    bool m_recordingTransition = false;
    bool m_idleCheckScheduled = false;
    bool m_shuttingDown = false;
    ScreenshotSelectorCoordinator* m_selectorCoordinator = nullptr;
    ScreenshotCaptureState m_captureState;
    std::unique_ptr<snow_shot::presentation::WindowShortcutManager> m_windowShortcutManager;
    snow_shot::presentation::WindowShortcutManager::InputSuspensionHandle
        m_selectionToolbarPopupInputSuspension = 0;
    std::unique_ptr<ScreenshotOverlayEventAdapter> m_overlayEventAdapter;
    std::unique_ptr<ScreenshotOverlayCoordinator> m_overlayCoordinator;
    std::unique_ptr<ScreenshotPresentationServices> m_presentationServices;
    std::unique_ptr<ScreenshotCaptureRuntimeAdapter> m_captureRuntime;
    std::unique_ptr<ScreenshotCaptureWorkflow> m_captureWorkflow;
    std::unique_ptr<ScreenshotDisplayConfigurationObserver> m_displayConfigurationObserver;
    std::unique_ptr<ScreenshotHistoryService> m_historyService;
    std::unique_ptr<ScreenshotSelectionSettingsStore> m_selectionSettings;
    std::unique_ptr<ScreenshotExportService> m_exportService;
    std::unique_ptr<ScreenshotSelectionExportUiServices> m_selectionExportUiServices;
    snow_shot::presentation::PinnedWindowGroupManager* m_groupManager = nullptr;
    std::unique_ptr<ScreenshotSelectionEditWorkflow> m_selectionEditWorkflow;
    std::unique_ptr<snow_shot::platform::PhysicalCursor> m_physicalCursor;
    std::unique_ptr<ScreenshotColorPickerController> m_colorPickerController;
    std::unique_ptr<ScreenshotCanvasColorSamplingSession> m_canvasColorSampling;
    ScreenshotCanvasColorSampler m_canvasColorSampler;
    std::unique_ptr<ScreenshotToolbarPresenter> m_toolbarPresenter;
    std::unique_ptr<ScreenshotToolCommandWorkflow> m_toolCommandWorkflow;
    quint64 m_toolActivationGeneration = 0;
    quint64 m_queuedRecognitionRequestId = 0;
    ScreenshotOcrRecognitionPort* m_ocrRecognition = nullptr;
    std::unique_ptr<ScreenshotOcrRecognitionService> m_ownedOcrRecognition;
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
    struct AutomaticQrConfirmation {
        quint64 sessionId;
        quint64 captureEpoch;
    };
    std::unique_ptr<ScreenshotQrRecognitionPort> m_qrRecognition;
    std::unique_ptr<ScreenshotQrController> m_qrController;
    QTimer m_qrConfirmationTimer;
    std::optional<AutomaticQrConfirmation> m_pendingQrConfirmation;
    std::optional<quint64> m_qrScannedSession;
    QPointer<ScreenshotToolPalette> m_qrPalette;
#endif
    std::unique_ptr<ScreenshotMessageService> m_messages;
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION || SNOW_SHOT_ENABLE_LATEX_RECOGNITION ||                    \
    SNOW_SHOT_ENABLE_IMAGE_CONVERSION || SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    std::unique_ptr<QObject> m_ownedApiClient;
    QPointer<SnowShotApiClient> m_tableRecognition;
#endif
    std::unique_ptr<ScreenshotOcrController> m_ocrController;
    QPointer<adqt::widgets::AdModal> m_copyAfterRecognitionPrompt;
    std::unique_ptr<ScreenshotSelectionResizeWorkflow> m_selectionResizeWorkflow;
    std::unique_ptr<ScreenshotScrollingCaptureController> m_scrollingCaptureController;
    struct PendingScrollingStart {
        QPointer<adqt::widgets::AdModal> modal;
        QPointer<ScreenshotOverlayWindow> keyboardOwner;
        quint64 sessionId;
        quint64 selectionRevision;
        snow_shot::presentation::WindowShortcutManager::InputSuspensionHandle suspension;
        bool fromMcp;
    };
    std::optional<PendingScrollingStart> m_pendingScrollingStart;
    bool m_scrollingInterfaceAcknowledged = false;
    bool m_scrollingToolbarMoved = false;
    WId m_scrollingDragToolbarId = 0;
    std::unique_ptr<ScreenshotOverlayInputHandler> m_overlayInputHandler;
    std::unique_ptr<ScreenshotOverlayShortcutController> m_overlayShortcutController;
    std::unique_ptr<snow_shot::presentation::ScreenshotShortcutExitConfirmation>
        m_shortcutExitConfirmation;
    std::unique_ptr<ScreenshotSelectorWorkflow> m_selectorWorkflow;
    QPointer<ScreenshotOverlayWindow> m_historyLoadingMessageOwner;
    QPointer<ScreenshotOverlayWindow> m_keyboardOwnerOverlay;
    bool m_canvasColorSamplingCursorOverridden = false;
    std::unique_ptr<snow_shot::presentation::WindowCaptureExclusion> m_recaptureExclusion;
    std::unique_ptr<snow_shot::presentation::WindowInputTransparency> m_recaptureInputTransparency;
#if defined(Q_OS_WIN) || defined(_WIN32)
    std::unique_ptr<snow_shot::platform::windows::CursorRefresh> m_recaptureCursorRefresh;
#endif
#ifdef Q_OS_MACOS
    QPointer<QWidget> m_captureBackgroundWindow;
    std::unique_ptr<snow_shot::platform::macos::ScreenshotSessionFocus> m_sessionFocus =
        snow_shot::platform::macos::createScreenshotSessionFocus(
            {}, [this] { return m_captureBackgroundWindow.data(); });
    std::unique_ptr<snow_shot::platform::macos::RecaptureFocus> m_recaptureFocus;
    QPointer<ScreenshotOverlayWindow> m_recaptureKeyboardOwner;
#endif
    QVector<QPointer<QWidget>> m_recaptureHiddenWindows;
    QElapsedTimer m_recaptureHideTimer;
    quint64 m_recaptureGeneration = 0;
    bool m_recaptureBusy = false;
    QString m_pendingHistoryEditRecordId;
    std::optional<ScreenshotHistoryEntry> m_pendingMcpDocument;
    std::function<void(bool)> m_pendingMcpDocumentCompletion;
    quint64 m_imageExportGeneration = 0;
    std::function<void()> m_playShutterSound = playCameraShutterSound;
#ifdef SNOW_SHOT_CONTROLLER_LIFETIME_TESTS
    std::function<QString(const QString&, QString*)> m_manualSaveDialogForTest;
#endif
    std::shared_ptr<snow_shot::presentation::LiveWindowSource> m_livePinInitializing;
    QSet<quint64> m_activeImageExports;
    ScreenshotController::ImageEditingPresenter m_imageEditingPresenter;
    std::shared_ptr<ScreenshotExportArtifact> m_imageEditingArtifact;
    quint64 m_imageEditingExportGeneration = 0;
    std::function<void()> m_cancelSaveDialog;
    std::function<void()> m_cancelNativeImageDialog;
    QPointer<ScreenshotPrintService> m_printService;
    std::shared_ptr<ScreenshotExportArtifact> m_printArtifact;
    bool m_printPending = false;
    QPointer<ScreenshotAirDropService> m_airDropService;
    snow_shot::platform::OpenWithLauncher m_openWith;
    // Also covers a scrolling snapshot which has not reached PNG preparation yet.
    std::weak_ptr<const ScreenshotOpenWith> m_pendingOpenWith;
    std::shared_ptr<ScreenshotExportArtifact> m_airDropArtifact;
    bool m_airDropPending = false;
    QHash<quint64, quint64> m_imageExportCaptureEpochs;
    quint64 m_captureEpoch = 0;
    ScreenshotExportJobHandle m_exportJob;
#if SNOW_SHOT_ENABLE_DOCUMENT_RECOGNITION
    ScreenshotExportJobHandle m_documentSaveJob;
#endif
    std::vector<std::weak_ptr<ScreenshotExportArtifact>> m_saveArtifacts;
    QHash<quint64, ScreenshotExportJobHandle> m_recognitionSaveJobs;
    quint64 m_nextRecognitionSaveId = 0;
    ScreenshotClipboardCommitScope m_clipboardScope;
    ScreenshotExportJobHandle m_clipboardPinJob;
    std::weak_ptr<ScreenshotClipboardPin> m_clipboardPin;
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    ScreenshotClipboardFormulaRenderer m_clipboardFormulaRenderer;
#endif
    ScreenshotFilePinBatch m_filePinBatch;
    ScreenshotFilePinQueue m_filePinQueue;
    quint64 m_clipboardPinGeneration = 0;
    ScreenshotExportTasks::Artifact m_clipboardPinArtifact;
    ScreenshotExportQueue m_historyPinQueue{ScreenshotExportCoordinator::shared()};
    quint64 m_historyPinEpoch = 0;
    PendingCaptureCommand m_pendingCaptureCommand;
    QSet<QObject*> m_backgroundCopies;
    ScreenshotGlobalMouseDrag m_globalMouseDrag;
    snow_shot::presentation::GlobalMouseDragKeys m_globalMouseDragKeys;
    bool m_ocrFromQuickOcrAction = false;
    bool m_ocrTranslateAfterRecognition = false;
    quint64 m_ocrActivationId = 0;
    quint64 m_ocrAutoActionHandledActivationId = 0;
    SnowCanvasRuntime m_canvasRuntime;
    std::unique_ptr<ScreenshotAutoFilterController> m_autoFilterController;
    ScreenshotGeometryMapper m_geometry;
    ScreenshotDisplaySession m_displaySession;
    ScreenshotInteractionState m_interaction;
    ScreenshotSelectionModel m_selection;
    quint64 m_mcpCommandGeneration = 0;
    McpCompletion m_mcpCompletion;
    QString m_mcpOperationError;
    QPointer<QTimer> m_mcpPoll;
    ScreenshotExportJobHandle m_mcpFileJob;
    QJsonObject m_mcpOptions;
    bool m_mcpObserving = false;
    QRectF m_mcpFocusedBounds;
    ScreenshotIntelligentSelectionModel m_intelligentSelection;
    QSet<SnowCanvasTool> m_quickSelectionDisabledTools;
    std::function<bool(bool, bool, bool, bool)> m_recordingPermissionCheck;
#ifdef Q_OS_MACOS
    std::optional<snow_shot::presentation::AppPermissionSnapshot> m_recordingPreviewPermissions;
#endif
    std::unique_ptr<ScreenRecordingController> m_screenRecordingController;
    bool m_constructingRecognitionFeature = false;
    bool m_constructingScrollingFeature = false;
    bool m_constructingRecordingFeature = false;
    bool m_constructingExportFeature = false;
    bool m_constructingCanvasSamplingUi = false;
};

ScreenshotController::Impl::Impl(ScreenshotController& controller,
                                 snow_shot::presentation::PinnedWindowGroupManager* groupManager,
                                 ScreenshotOcrRecognitionPort* sharedOcrRecognition,
                                 SnowShotApiClient* sharedApiClient,
                                 std::shared_ptr<ScreenshotCopyTracker> copyTracker)
    : owner(controller),
      m_copies(copyTracker ? std::move(copyTracker)
                           : std::make_shared<ScreenshotCopyTracker>(QApplication::clipboard())),
      m_deferredPresentation(controller,
                             {[this] {
                                  const QPointer<ScreenshotController> guard(&owner);
                                  m_captureWorkflow->prewarmResources();
                                  if (guard && m_captureState.sessionId == 0 &&
                                      m_captureState.sessionState ==
                                          ScreenshotSessionState::IdlePrepared &&
                                      m_overlayCoordinator->toolbar() == nullptr) {
                                      // Build the hidden toolbar in the startup pass so the first
                                      // capture can dispatch its display and selector results
                                      // sooner.
                                      static_cast<void>(m_overlayCoordinator->ensureToolbar());
                                  }
                              },
                              [this] {
                                  if (!ensureExportFeature() || !m_selectionExportUiServices)
                                      return;
                                  QScreen* screen = QGuiApplication::screenAt(QCursor::pos());
                                  if (!screen)
                                      screen = QGuiApplication::primaryScreen();
                                  m_selectionExportUiServices->prewarmPinnedWindow(screen);
                              },
                              [this] {
                                  if (ensureExportFeature() && m_selectionExportUiServices)
                                      m_selectionExportUiServices->restorePersistedWindows();
                              }},
                             [this] { return owner.captureIdle(); }),
      m_delayedCapture({[this] { return canBeginCapture(); },
                        [this] { static_cast<void>(beginCapture()); },
                        [this](bool active) {
                            if (!active)
                                scheduleIdleCheck();
                            emit owner.captureActivityChanged(QStringLiteral("delay"), active);
                        },
                        [this](int milliseconds, auto task) {
                            QTimer::singleShot(milliseconds, &owner, std::move(task));
                        }}),
      m_groupManager(groupManager), m_ocrRecognition(sharedOcrRecognition),
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION || SNOW_SHOT_ENABLE_LATEX_RECOGNITION ||                    \
    SNOW_SHOT_ENABLE_IMAGE_CONVERSION || SNOW_SHOT_ENABLE_TEXT_TRANSLATION
      m_tableRecognition(sharedApiClient),
#endif
      m_canvasRuntime(
          SnowCanvasRuntimeConfig{snow_shot::presentation::screenshotCanvasToolStyleDefaults()}) {
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
    m_qrConfirmationTimer.setSingleShot(true);
    QObject::connect(&m_qrConfirmationTimer, &QTimer::timeout, &owner,
                     [this] { tryStartScheduledAutomaticQrRecognition(); });
#endif
#if !SNOW_SHOT_ENABLE_TABLE_RECOGNITION && !SNOW_SHOT_ENABLE_LATEX_RECOGNITION &&                  \
    !SNOW_SHOT_ENABLE_IMAGE_CONVERSION && !SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    Q_UNUSED(sharedApiClient)
#endif
    createPresentationInfrastructure();
    reloadUiPreferences();
    snow_shot::presentation::bindCanvasDrawingPreferences(
        m_canvasRuntime, owner, [this](const QSet<SnowCanvasTool>& tools) {
            m_quickSelectionDisabledTools = tools;
            if (m_presentationServices != nullptr) {
                m_presentationServices->setQuickSelectionDisabledTools(tools);
            }
        });
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    if (storage.isInitialized()) {
        snow_shot::presentation::observeShortcutChanges(
            storage.configuration(), &owner,
            snow_shot::storage::ScreenshotShortcutSettings::affectsActiveShortcuts, [this] {
                if (m_presentationServices)
                    m_presentationServices->reloadConfiguredShortcuts();
            });
        QObject::connect(
            &storage.configuration(), &snow_shot::storage::ConfigurationStore::valueChanged, &owner,
            [this](const QString& key, const QJsonValue& value) {
                if (key == QStringLiteral("screenshot_selection/smart_selection")) {
                    updateSmartSelectionSettingForCurrentSession(
                        smartSelectionModeForCurrentRequest());
                } else if (key == QStringLiteral("screenshot/capture_ui_in_scrolling_screenshot")) {
                    if (m_scrollingCaptureController &&
                        snow_shot::platform::supportsWindowCaptureExclusion())
                        static_cast<void>(m_scrollingCaptureController->restart());
                } else if (key == QStringLiteral("screenshot/auto_recognize_qr_code")) {
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
                    cancelScheduledAutomaticQrRecognition();
                    if (m_qrController)
                        m_qrController->setEnabled(value.toBool());
#endif
                    if (value.toBool())
                        startAutomaticQrRecognition();
                    synchronizeQrToolbar();
                } else if (key.startsWith(QStringLiteral("screenshot_ui/"))) {
                    reloadUiPreferences();
                } else if (key == QStringLiteral("text_recognition/model_type") &&
                           m_ownedOcrRecognition != nullptr) {
                    m_ownedOcrRecognition->setModelType(
                        screenshotOcrModelTypeFromValue(value.toString()));
                } else if (key == QStringLiteral("text_recognition/text_detection_processing") &&
                           m_ownedOcrRecognition != nullptr) {
                    m_ownedOcrRecognition->setTextDetectionProcessing(
                        screenshotOcrTextDetectionProcessingFromValue(value.toString()));
                } else if (key == QStringLiteral("text_recognition/hardware_acceleration") &&
                           m_ownedOcrRecognition != nullptr) {
                    m_ownedOcrRecognition->setHardwareAcceleration(value.toBool());
                }
            });
    }
    createSelectionWorkflows();
    createSelectorWorkflow();
    createToolCommandWorkflow();
    createCaptureRuntimeAdapter();
    createCaptureWorkflow();
    createHistoryService();
    createDisplayConfigurationObserver();
    createOverlayInputPipeline();
    createToolbarCommands();
    connectSelectorSignals();
}

snow_shot::SmartSelectionMode
ScreenshotController::Impl::smartSelectionModeForCurrentRequest() const {
    const auto configured = snow_shot::storage::ApplicationStorage::instance().smartSelectionMode();
    const auto override = m_mcpOptions.value(QStringLiteral("smart_selection"));
    return snow_shot::smartSelectionModeWithOverride(
        configured, override.isBool() ? std::optional<bool>(override.toBool()) : std::nullopt);
}

void ScreenshotController::Impl::updateSmartSelectionSettingForCurrentSession(
    snow_shot::SmartSelectionMode mode) {
    if (!m_interaction.inactive() && m_selectorWorkflow != nullptr)
        m_selectorWorkflow->updateSmartSelectionMode(mode);
}

void ScreenshotController::Impl::reloadUiPreferences() {
    ScreenshotUiPreferences preferences;
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    if (storage.isInitialized()) {
        const snow_shot::storage::ScreenshotUiSettings settings;
        preferences.selectionTransitionAnimation = settings.selectionTransitionAnimation();
        preferences.selectionDisplayUnit =
            screenshotSelectionDisplayUnitFromId(settings.selectionDisplayUnit());
        preferences.colorPickerDisplayMode =
            screenshotColorPickerDisplayModeFromString(settings.colorPickerDisplayMode());
        preferences.selectionBorderColor = settings.selectionBorderColor();
        preferences.selectionMaskColor = settings.selectionMaskColor();
        preferences.shortcutHintOpacity =
            static_cast<qreal>(settings.shortcutHintOpacity()) / 100.0;
        preferences.screenshotAreaTypeHintEnabled = settings.screenshotAreaTypeHintEnabled();
        preferences.showGuidesByDefault = settings.showGuidesByDefault();
        preferences.adaptiveGuideColors = settings.adaptiveGuideColors();
        preferences.cursorGuideLineColor = settings.cursorGuideLineColor();
        preferences.selectionCenterGuideLineColor = settings.selectionCenterGuideLineColor();
        preferences.selectionGridGuideLineColor = settings.selectionGridGuideLineColor();
        preferences.monitorCenterGuideLineColor = settings.monitorCenterGuideLineColor();
        preferences.colorPickerCenterGuideLineColor = settings.colorPickerCenterGuideLineColor();
    }
    if (m_presentationServices)
        m_presentationServices->setUiPreferences(preferences);
}

void ScreenshotController::Impl::hideColorPicker() {
    if (m_presentationServices)
        m_presentationServices->discardColorPickerPresentation();
    m_colorPickerController->hide();
}

void ScreenshotController::Impl::createHistoryService() {
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    m_historyService = std::make_unique<ScreenshotHistoryService>(
        ScreenshotHistoryServiceContext{
            m_displaySession,
            m_canvasRuntime,
            m_selection,
            m_interaction,
            m_intelligentSelection,
            [this]() {
                invalidateRecognitionSession();
                m_overlayCoordinator->applyDisplayModels(m_displaySession);
                const bool smartSelecting = m_interaction.intelligentSelecting();
                const bool hasConfirmedSelection =
                    !smartSelecting && m_selection.hasPixelSelection();
                m_captureState.sessionState = hasConfirmedSelection
                                                  ? ScreenshotSessionState::Editing
                                                  : ScreenshotSessionState::OverlayVisible;
                if (m_overlayInputHandler != nullptr)
                    m_overlayInputHandler->discardReselectionTool();
                if (smartSelecting) {
                    m_overlayCoordinator->setCanvasInteractionEnabled(m_displaySession, false);
                    syncActiveTool();
                } else {
                    setMoveTool();
                }
                if (auto* toolbar = m_overlayCoordinator->toolbar())
                    toolbar->synchronizeCursorState();
                if (m_presentationServices != nullptr) {
                    if (smartSelecting) {
                        m_presentationServices->hideToolbar();
                    }
                    m_presentationServices->updateOverlayState();
                    if (smartSelecting) {
                        m_presentationServices->updateOverlayCursors();
                    } else if (!m_captureWorkflow->suppressCaptureToolbar()) {
                        m_presentationServices->showToolbar();
                    }
                }
                m_presentationServices->refreshCursorPresentation();
            },
            [this](bool loading) {
                setHistoryLoadingMessageVisible(loading);
                if (!loading) {
                    if (auto* toolbar = m_overlayCoordinator->toolbar())
                        toolbar->synchronizeCursorState();
                }
            },
            [this]() {
                if (m_selectorWorkflow == nullptr) {
                    return;
                }
                static_cast<void>(m_selectorWorkflow->updateSelectionAt(
                    m_geometry.physicalPositionForLogicalPoint(
                        m_displaySession, m_displaySession.logicalCursorPosition())));
            },
        },
        storage.captureHistory());
    QObject::connect(&storage, &snow_shot::storage::ApplicationStorage::captureHistoryChanged,
                     m_historyService.get(), &ScreenshotHistoryService::refreshMetadata);
}

ScreenshotOverlayWindow* ScreenshotController::Impl::overlayUnderCursor() const {
    const QPoint cursorPosition = m_displaySession.logicalCursorPosition();
    ScreenshotOverlayWindow* result = nullptr;
    m_displaySession.forEachActiveOverlay(
        [&result, &cursorPosition](qsizetype, const CapturedDisplayModel& display,
                                   ScreenshotOverlayWindow* overlay) {
            if (result == nullptr && overlay != nullptr && overlay->isVisible() &&
                display.logicalRect.contains(cursorPosition, false)) {
                result = overlay;
            }
        });
    return result;
}

ScreenshotOverlayWindow* ScreenshotController::Impl::overlayForWidget(QWidget* widget) const {
    if (widget == nullptr) {
        return nullptr;
    }

    QWidget* widgetWindow = widget->window();
    QWindow* widgetHandle = widgetWindow != nullptr ? widgetWindow->windowHandle() : nullptr;
    ScreenshotOverlayWindow* result = nullptr;
    m_displaySession.forEachActiveOverlay(
        [widget, widgetWindow, widgetHandle, &result](qsizetype, const CapturedDisplayModel&,
                                                      ScreenshotOverlayWindow* overlay) {
            if (result != nullptr || overlay == nullptr) {
                return;
            }
            if (widget == overlay || overlay->isAncestorOf(widget) || widgetWindow == overlay) {
                result = overlay;
                return;
            }

            QWindow* candidate = widgetHandle;
            QSet<QWindow*> visited;
            while (candidate != nullptr && !visited.contains(candidate)) {
                visited.insert(candidate);
                if (candidate == overlay->windowHandle()) {
                    result = overlay;
                    return;
                }
                candidate = candidate->transientParent();
            }

            // Before a QtTool surface has a native handle, Qt retains the
            // QObject parent used by setParent(owner, Qt::Tool).
            for (QWidget* parent = widgetWindow != nullptr ? widgetWindow->parentWidget() : nullptr;
                 parent != nullptr; parent = parent->parentWidget()) {
                if (parent == overlay || parent->window() == overlay) {
                    result = overlay;
                    return;
                }
            }
        });
    return result;
}

ScreenshotOverlayWindow* ScreenshotController::Impl::keyboardOwnerOverlay() const {
    if (m_keyboardOwnerOverlay != nullptr && m_keyboardOwnerOverlay->isVisible()) {
        return m_keyboardOwnerOverlay.data();
    }
    if (ScreenshotOverlayWindow* focused = overlayForWidget(QApplication::focusWidget())) {
        return focused;
    }
    return overlayUnderCursor();
}

void ScreenshotController::Impl::rememberKeyboardOwner(QWidget* widget) {
    ScreenshotOverlayWindow* overlay = overlayForWidget(widget);
    if (overlay != nullptr && overlay->isVisible()) {
        m_keyboardOwnerOverlay = overlay;
    }
}

void ScreenshotController::Impl::restoreKeyboardOwnerQueued(ScreenshotOverlayWindow* overlay) {
    QPointer<ScreenshotOverlayWindow> target(overlay != nullptr ? overlay : keyboardOwnerOverlay());
    if (target == nullptr) {
        return;
    }
    m_keyboardOwnerOverlay = target;
    const quint64 presentationGeneration = target->presentationGeneration();
    const QPointer<ScreenshotController> controller(&owner);
    QTimer::singleShot(0, &owner, [target, controller, presentationGeneration]() {
        if (!controller || target == nullptr ||
            !target->isPresentationCurrent(presentationGeneration) || !target->isVisible()) {
            return;
        }
        target->raise();
        target->activateWindow();
        if (target == nullptr || !target->isPresentationCurrent(presentationGeneration) ||
            !target->isVisible()) {
            return;
        }
        if (target->canvas() != nullptr) {
            target->canvas()->setFocus(Qt::OtherFocusReason);
        }
        if (target == nullptr || !target->isPresentationCurrent(presentationGeneration) ||
            !target->isVisible()) {
            return;
        }
        target->commitInitialSelectionCursor();
        QTimer::singleShot(0, target, [target, controller, presentationGeneration]() {
            if (!controller || target == nullptr ||
                !target->isPresentationCurrent(presentationGeneration) || !target->isVisible()) {
                return;
            }
            target->activateWindow();
            if (target == nullptr || !target->isPresentationCurrent(presentationGeneration) ||
                !target->isVisible()) {
                return;
            }
            if (target->canvas() != nullptr) {
                target->canvas()->setFocus(Qt::OtherFocusReason);
            }
        });
    });
}

snow_shot::presentation::ScreenshotCaptureCommandState ScreenshotController::Impl::commandState(
    const snow_shot::presentation::ScreenshotCaptureCommand& command) const {
    using Sink = ScreenshotToolbarCommandSink;
    snow_shot::presentation::ScreenshotCaptureCommandState state;
    state.supported = snow_shot::app::editionActionToolAvailable(command.item);
    state.checked = command.tool && *command.tool == m_interaction.activeTool();
    if (!state.supported || m_interaction.inactive() || !command.availableWith(imageAvailability()))
        return state;
    state.enabled = true;
    if (command.tool && isScreenshotRecognitionTool(*command.tool)) {
        state.enabled = !recognitionSelectionTooLarge();
    } else if (command.execute == &Sink::uploadSelectionToCloud) {
        state.busy = m_cloudUploadPreparing || m_cloudUploadJob;
        state.enabled = !state.busy && ScreenshotCloudUploadService::configuration().has_value();
    } else if (command.execute == &Sink::requestRecapture) {
        state.busy = m_recaptureBusy;
        state.enabled = canRecapture();
    } else if (command.execute == &Sink::openSelectionInAnotherApp) {
        state.busy = !m_pendingOpenWith.expired();
        state.enabled = !state.busy && imageHandoffAllowed();
    } else if (command.execute == &Sink::openSelectionInImageEditor) {
        state.busy = m_imageEditingExportGeneration != 0;
        state.enabled = !state.busy && m_imageEditingPresenter && imageHandoffAllowed();
    } else if (command.execute == &Sink::undoCanvasEdit ||
               command.execute == &Sink::redoCanvasEdit) {
        if (const auto* toolbar = m_overlayCoordinator->toolbar(); toolbar && toolbar->palette())
            state.enabled = toolbar->palette()->canActivateScreenshotShortcut(command.shortcut);
        else
            state.enabled = command.execute == &Sink::undoCanvasEdit ? m_canvasRuntime.canUndo()
                                                                     : m_canvasRuntime.canRedo();
    }
    return state;
}

bool ScreenshotController::Impl::recognitionSelectionTooLarge() const {
    const auto pixels =
        screenshotSelectionRenderSpec(m_displaySession, m_selection.pixelSelection()).pixelSize;
    return !pixels.isEmpty() && !screenshotOcrImageWithinPixelLimit(pixels);
}

ScreenshotImageAvailability ScreenshotController::Impl::imageAvailability() const {
    if (!m_scrollingCaptureController || !m_scrollingCaptureController->active())
        return ScreenshotImageAvailability::Interactive;
    const QSize size = m_scrollingCaptureController->trimmedSize();
    if (size.isEmpty())
        return ScreenshotImageAvailability::Preparing;
    return isScrollingScreenshotFileOnly(size) ? ScreenshotImageAvailability::FileOnly
                                               : ScreenshotImageAvailability::Interactive;
}

bool ScreenshotController::Impl::canActivateDrawingShortcut(const QString& toolId) const {
    if (const auto* toolbar = m_overlayCoordinator->toolbar())
        return toolbar->palette() && toolbar->palette()->canActivateDrawingShortcut(toolId);
    // Option cycling requires the active tool's controls. Ordinary drawing commands
    // can be preflighted before committing a provisional region or presenting its toolbar.
    return toolId == QStringLiteral("reset_canvas") ||
           ScreenshotToolPalette::drawingShortcutTool(toolId).has_value();
}

bool ScreenshotController::Impl::invoke(ScreenshotToolbarCommandSink::Action action) {
    const auto* command = snow_shot::presentation::captureCommandForAction(action);
    return command &&
           invokeCaptureCommand(*command, commandInvocation(*command, CaptureOrigin::Other, false));
}

bool ScreenshotController::Impl::invokeCaptureCommand(const ScreenshotCaptureCommand& command,
                                                      CaptureCommandInvocation invocation) {
    if (!commandState(command).enabled)
        return false;
    if (!invocation.directExport) {
        if (command.selection == snow_shot::presentation::ToolbarSelection::Dispatch)
            m_overlayCoordinator->rememberToolbarAction(command.item);
        if (command.pending == CaptureAction::RecognizeText)
            activateRecognitionTool(ScreenshotActiveTool::Ocr, RecognitionIntent::Activate,
                                    invocation);
        else
            (this->*command.execute)();
        return true;
    }

    const auto action = command.pending;
    const auto feedback = invocation.feedback;
    const bool silent = feedback == ActionFeedback::Desktop;
    const QPointer<ScreenshotController> lifetime(&owner);
    const quint64 epoch = m_captureEpoch;
    const quint64 sessionId = m_captureState.sessionId;
    CaptureActionStart start;
    switch (action) {
    case CaptureAction::RecognizeText:
        start = activateRecognitionTool(ScreenshotActiveTool::Ocr, RecognitionIntent::Activate,
                                        invocation);
        break;
    case CaptureAction::RecognizeTextAndCopy:
        start = copyRecognitionInBackground(action);
        break;
    case CaptureAction::Copy:
        start = copySelection(true, feedback);
        break;
    case CaptureAction::Pin:
        start = pinSelection(true, feedback);
        break;
    case CaptureAction::QuickSave:
        start = quickSaveSelection(feedback);
        break;
    default:
        Q_UNREACHABLE();
    }
    // Successful exports retire the session synchronously. A newer capture owns its
    // own toolbar selection if an observer started it during teardown.
    if (start.status == CaptureActionStart::Started && lifetime && epoch == m_captureEpoch)
        m_overlayCoordinator->rememberToolbarAction(command.item);
    if (start.handled() || !lifetime || sessionId != m_captureState.sessionId)
        return true;
    if (action == CaptureAction::RecognizeTextAndCopy)
        return false;
    if (!silent)
        return true;
    const auto key = action == CaptureAction::QuickSave ? kSaveMessageKey : kCopyMessageKey;
    m_messages->error(QString::fromLatin1(key),
                      start.error.isEmpty() ? captureActionMessage(action, false) : start.error);
    return false;
}

bool ScreenshotController::Impl::activateScreenshotShortcut(const QString& actionId,
                                                            CaptureOrigin origin) {
    const auto* command = snow_shot::presentation::captureCommandForShortcut(actionId);
    if (!command)
        return false;
    const auto state = commandState(*command);
    if (!state.enabled)
        return false;
    const auto invocation =
        commandInvocation(*command, origin, origin == CaptureOrigin::GlobalShortcut);
    if (command->pending == CaptureAction::RecognizeTextAndCopy)
        return invokeCaptureCommand(*command, invocation);
    if (auto* toolbar = m_overlayCoordinator->toolbar()) {
        if (auto* palette = toolbar->palette()) {
            if (m_interaction.selecting())
                toolbar->setRecognitionEnabled(
                    makeScreenshotToolbarPresentationState(m_interaction, m_selection)
                        .ocrAvailable);
            if ((invocation.feedback == ActionFeedback::Desktop || invocation.quickOcr) &&
                !state.checked)
                return palette->canActivateScreenshotShortcut(actionId) &&
                       invokeCaptureCommand(*command, invocation);
            return palette->activateScreenshotShortcut(actionId);
        }
    }
    if (state.checked) {
        setMoveTool();
        return true;
    }
    return invokeCaptureCommand(*command, invocation);
}

bool ScreenshotController::Impl::requestCancelCaptureViaShortcut() {
    const bool confirmationRequired =
        snow_shot::storage::ScreenshotSettings().confirmBeforeExitingViaShortcut();
    if (!confirmationRequired) {
        return invoke(&ScreenshotToolbarCommandSink::cancelCapture);
    }

    rememberKeyboardOwner(QApplication::focusWidget());
    const QPointer<ScreenshotOverlayWindow> keyboardOwner(keyboardOwnerOverlay());
    const QRectF dialogSelection = dialogSelectionBounds();
    ScreenshotOverlayWindow* dialogOwner = screenshotSelectionDialogOwner(
        m_displaySession, m_geometry, dialogSelection, keyboardOwner.data());
    if (dialogOwner == nullptr) {
        dialogOwner = overlayUnderCursor();
    }
    return m_shortcutExitConfirmation != nullptr &&
           m_shortcutExitConfirmation->request(true, dialogOwner);
}

void ScreenshotController::Impl::setHistoryLoadingMessageVisible(bool visible) {
    if (!visible) {
        if (m_historyLoadingMessageOwner != nullptr) {
            m_historyLoadingMessageOwner->setHistoryLoadingVisible(false);
            m_historyLoadingMessageOwner = nullptr;
        }
        return;
    }

    ScreenshotOverlayWindow* messageOwner = overlayUnderCursor();
    if (messageOwner == nullptr) {
        if (m_historyLoadingMessageOwner != nullptr) {
            m_historyLoadingMessageOwner->setHistoryLoadingVisible(false);
            m_historyLoadingMessageOwner = nullptr;
        }
        return;
    }
    if (m_historyLoadingMessageOwner != nullptr && m_historyLoadingMessageOwner != messageOwner) {
        m_historyLoadingMessageOwner->setHistoryLoadingVisible(false);
    }
    messageOwner->setHistoryLoadingVisible(true);
    m_historyLoadingMessageOwner = messageOwner;
}

void ScreenshotController::Impl::createPresentationInfrastructure() {
    m_windowShortcutManager =
        std::make_unique<snow_shot::presentation::WindowShortcutManager>(&owner);
    m_overlayEventAdapter = std::make_unique<ScreenshotOverlayEventAdapter>();
    m_overlayCoordinator = std::make_unique<ScreenshotOverlayCoordinator>(
        *m_overlayEventAdapter, m_canvasRuntime, *m_windowShortcutManager);
    QObject::connect(qApp, &QApplication::focusChanged, &owner, [this](QWidget*, QWidget* focused) {
        rememberKeyboardOwner(focused);
        if (m_globalMouseDrag.ready() && !m_globalMouseDrag.released() && m_keyboardOwnerOverlay &&
            focused == m_keyboardOwnerOverlay->canvas() && m_keyboardOwnerOverlay->isVisible()) {
            m_overlayShortcutController->reconcileExternalDragHolds(focused, m_globalMouseDragKeys);
        }
    });
    m_messages = std::make_unique<ScreenshotMessageService>(
        m_displaySession, m_geometry, m_selection, [this]() {
            return m_overlayCoordinator != nullptr ? m_overlayCoordinator->toolbar() : nullptr;
        });
    m_physicalCursor = std::make_unique<snow_shot::platform::PhysicalCursor>();
    m_colorPickerController = std::make_unique<ScreenshotColorPickerController>(
        *m_overlayCoordinator, m_geometry, m_displaySession, *m_physicalCursor);
    m_toolbarPresenter = std::make_unique<ScreenshotToolbarPresenter>(*m_overlayCoordinator,
                                                                      m_geometry, m_displaySession);
    m_selectorCoordinator = new ScreenshotSelectorCoordinator(
        &owner, {}, [this] { return smartSelectionModeForCurrentRequest(); },
        [this] { return m_intelligentSelection.smartSelectionMode(); });
    m_selectionSettings = std::make_unique<ScreenshotSelectionSettingsStore>();
    m_presentationServices =
        std::make_unique<ScreenshotPresentationServices>(ScreenshotPresentationServicesContext{
            m_captureState,
            *m_overlayCoordinator,
            *m_toolbarPresenter,
            *m_colorPickerController,
            m_geometry,
            m_displaySession,
            m_interaction,
            m_selection,
            m_intelligentSelection,
            m_quickSelectionDisabledTools,
            [this] {
                synchronizeAutomaticQr();
                if (m_mcpObserving)
                    emit owner.mcpCanvasChanged();
            },
            {},
            ScreenshotPresentationFrameScheduler::Backend::Automatic,
            [this] {
                if (m_globalMouseDrag.ready())
                    emit owner.globalMouseSampleRequested(m_globalMouseDrag.id(), false);
            },
            [this] { return activeScrollingViewport(); },
        });
    QObject::connect(&snow_shot::shortcuts::ShortcutDisplayService::instance(),
                     &snow_shot::shortcuts::ShortcutDisplayService::displayChanged, &owner,
                     [this]() {
                         if (m_presentationServices != nullptr && !m_interaction.inactive()) {
                             m_presentationServices->updateOverlayState();
                         }
                     });
}

bool ScreenshotController::Impl::ensureRecognitionFeature() {
    if (m_ocrController != nullptr) {
        return true;
    }
    if (m_constructingRecognitionFeature || m_overlayCoordinator == nullptr ||
        m_colorPickerController == nullptr) {
        return false;
    }

    const QScopedValueRollback<bool> constructingGuard(m_constructingRecognitionFeature, true);
    auto& applicationStorage = snow_shot::storage::ApplicationStorage::instance();
    ScreenshotOcrRecognitionService::Options ocrOptions;
    ocrOptions.hardwareAcceleration =
        applicationStorage.configuration()
            .value(QStringLiteral("text_recognition/hardware_acceleration"))
            .toBool();
    ocrOptions.modelType =
        screenshotOcrModelTypeFromValue(applicationStorage.configuration()
                                            .value(QStringLiteral("text_recognition/model_type"))
                                            .toString());
    ocrOptions.textDetectionProcessing = screenshotOcrTextDetectionProcessingFromValue(
        applicationStorage.configuration()
            .value(QStringLiteral("text_recognition/text_detection_processing"))
            .toString());
    ocrOptions.offlineRoot =
        QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("assets/ocr"));
    if (applicationStorage.isInitialized() &&
        !applicationStorage.configurationDirectory().trimmed().isEmpty()) {
        ocrOptions.cacheRoot = QDir(applicationStorage.configurationDirectory())
                                   .filePath(QStringLiteral("assets/ocr"));
    }
    if (m_ocrRecognition == nullptr) {
        m_ownedOcrRecognition =
            std::make_unique<ScreenshotOcrRecognitionService>(ocrOptions, &owner);
        m_ocrRecognition = m_ownedOcrRecognition.get();
        QObject::connect(m_ownedOcrRecognition.get(),
                         &ScreenshotOcrRecognitionService::switchedToCpuAfterGpuCrash, &owner,
                         &ScreenshotMessageService::showOcrGpuCrashWarning, Qt::QueuedConnection);
        if (applicationStorage.isInitialized())
            snow_shot::presentation::bindOcrProxyConfiguration(*m_ownedOcrRecognition,
                                                               applicationStorage.configuration());
    }
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
    if (!m_qrRecognition)
        m_qrRecognition = std::make_unique<ScreenshotQrRecognitionService>(&owner);
#endif
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION || SNOW_SHOT_ENABLE_LATEX_RECOGNITION ||                    \
    SNOW_SHOT_ENABLE_IMAGE_CONVERSION || SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    if (m_tableRecognition == nullptr) {
        m_ownedApiClient =
            std::make_unique<SnowShotApiClient>(SnowShotApiClient::configuredBaseUrl());
        m_tableRecognition = static_cast<SnowShotApiClient*>(m_ownedApiClient.get());
    }
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    snow_shot::translation::TranslationService::forClient(
        *m_tableRecognition, applicationStorage.configuration(),
        snow_shot::presentation::LanguageManager::instance().currentLocale());
#endif

    QObject::connect(
        &applicationStorage.configuration(), &snow_shot::storage::ConfigurationStore::valueChanged,
        &owner, [this](const QString& key, const QJsonValue&) {
            if (key == QStringLiteral("api_configuration/custom_models") &&
                m_tableRecognition != nullptr) {
                const auto conversion = snow_shot::storage::ScreenshotImageConversionSettings();
                const QString visionId = conversion.visionModel();
                if (visionId.startsWith(QStringLiteral("custom:")) &&
                    std::none_of(m_tableRecognition->cachedChatModels().cbegin(),
                                 m_tableRecognition->cachedChatModels().cend(),
                                 [&visionId](const auto& model) {
                                     return model.id == visionId && model.supportsVision;
                                 })) {
                    conversion.setVisionModel(m_tableRecognition->fallbackModel(true));
                }
            }
        });
#endif

    m_ocrController = std::make_unique<ScreenshotOcrController>(
        ScreenshotOcrControllerContext{
            m_captureState,
            m_interaction,
            m_selection,
            m_displaySession,
            m_geometry,
            *m_overlayCoordinator,
            *m_ocrRecognition,
            [this](ScreenshotActiveTool tool) { commitRecognitionTool(tool); },
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
            m_qrRecognition.get(),
#else
            nullptr,
#endif
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION || SNOW_SHOT_ENABLE_LATEX_RECOGNITION ||                    \
    SNOW_SHOT_ENABLE_IMAGE_CONVERSION || SNOW_SHOT_ENABLE_TEXT_TRANSLATION
            m_tableRecognition.data(),
#else
            nullptr,
#endif
            [this]() { hideColorPicker(); },
            [this]() { cancelCapture(); },
            [this](const QPointF& canvasPosition) {
                return m_overlayInputHandler != nullptr
                           ? m_overlayInputHandler->selectionResizeDragModeAtCanvasPosition(
                                 canvasPosition)
                           : ScreenshotSelectionDragMode::None;
            },
            [this](const QPointF& canvasPosition) {
                return m_overlayInputHandler != nullptr &&
                       m_overlayInputHandler->beginSelectionResizeAtCanvasPosition(canvasPosition);
            },
            [this](const QPointF& canvasPosition) {
                if (m_overlayInputHandler != nullptr) {
                    m_overlayInputHandler->updateSelectionResizeAtCanvasPosition(canvasPosition);
                }
            },
            [this](const QPointF& canvasPosition) {
                if (m_overlayInputHandler != nullptr) {
                    m_overlayInputHandler->finishSelectionResizeAtCanvasPosition(canvasPosition);
                }
            },
            m_windowShortcutManager.get(),
            [this] { return requestCancelCaptureViaShortcut(); },
            [this] { return copyRecognitionInBackground(CaptureAction::Copy).handled(); },
        },
        &owner);
    QObject::connect(m_ocrController.get(), &ScreenshotOcrController::textResultChanged, &owner,
                     [this](bool available) { handleAutomaticTextRecognitionAction(available); });
    return true;
}

bool ScreenshotController::Impl::ensureScrollingFeature() {
    if (m_scrollingCaptureController != nullptr) {
        return true;
    }
    if (m_constructingScrollingFeature || m_overlayCoordinator == nullptr) {
        return false;
    }
    const QScopedValueRollback<bool> constructingGuard(m_constructingScrollingFeature, true);
    m_scrollingCaptureController = std::make_unique<ScreenshotScrollingCaptureController>(
        ScreenshotScrollingCaptureControllerContext{
            m_displaySession,
            m_geometry,
            *m_overlayCoordinator,
            [this]() { return m_captureState.restoreOriginalScreenColors; },
            []() {
                return snow_shot::storage::ScreenshotSettings().captureUiInScrollingScreenshot();
            },
            [] { return snow_shot::storage::ScreenshotSettings().preciseScrollingCrop(); },
            [this](const snow_shot::CaptureFailure& failure) {
                if (m_shuttingDown || !m_interaction.scrollingCapture())
                    return;
                setMoveTool();
                if (failure.silent())
                    return;
                if (failure.kind == snow_shot::CaptureFailure::Kind::OutputTooLarge) {
                    m_messages->warning(
                        QStringLiteral("scrolling-output-too-large"),
                        QCoreApplication::translate("ScreenshotController",
                                                    "Image too large. Processing stopped"));
                } else {
                    m_messages->warning(
                        QStringLiteral("scrolling-capture-failed"),
                        QCoreApplication::translate(
                            "ScreenshotController",
                            "Scrolling capture stopped. Check screen permissions and display "
                            "settings, then try again"));
                }
            },
            [this] { return m_captureState.presentationSuppressed; },
        },
        &owner);
    m_scrollingCaptureController->setAutoScrollIntervalMs(
        snow_shot::storage::ScreenshotSettings().scrollingAutoScrollIntervalMs());
    QObject::connect(m_scrollingCaptureController.get(),
                     &ScreenshotScrollingCaptureController::viewportMoved, &owner, [this] {
                         if (m_shuttingDown)
                             return;
                         const auto* toolbar = m_overlayCoordinator->toolbar();
                         const auto previousId = toolbar ? toolbar->internalWinId() : 0;
                         m_presentationServices->updateOverlayState();
                         placeScrollingToolbar(previousId);
                     });
    QObject::connect(m_scrollingCaptureController.get(),
                     &ScreenshotScrollingCaptureController::stateChanged, &owner, [this] {
                         if (m_shuttingDown)
                             return;
                         if (auto* toolbar = m_overlayCoordinator->toolbar();
                             toolbar && toolbar->palette())
                             toolbar->palette()->setImageAvailability(imageAvailability());
                     });
    return m_scrollingCaptureController != nullptr;
}

bool ScreenshotController::Impl::ensureRecordingFeature() {
    if (m_screenRecordingController != nullptr) {
        return true;
    }
    if (m_constructingRecordingFeature) {
        return false;
    }
    const QScopedValueRollback<bool> constructingGuard(m_constructingRecordingFeature, true);
    m_screenRecordingController = std::make_unique<ScreenRecordingController>(&owner);
    QObject::connect(m_screenRecordingController.get(),
                     &ScreenRecordingController::newRecordingRequested, &owner,
                     [this] { owner.requestInteractiveCapture(InteractiveCapture::Recording); });
    QObject::connect(m_screenRecordingController.get(),
                     &ScreenRecordingController::exportNotificationRequested, &owner,
                     &ScreenshotController::recordingExportNotificationRequested);
    QObject::connect(m_screenRecordingController.get(),
                     &ScreenRecordingController::captureActivityChanged, &owner,
                     [this](bool active) {
                         if (!active)
                             scheduleIdleCheck();
                         emit owner.captureActivityChanged(QStringLiteral("recording"), active);
                     });
    m_screenRecordingController->setPermissionCheck(m_recordingPermissionCheck);
#ifdef Q_OS_MACOS
    if (m_recordingPreviewPermissions)
        m_screenRecordingController->setPreviewPermissionSnapshot(*m_recordingPreviewPermissions);
#endif
    return m_screenRecordingController != nullptr;
}

bool ScreenshotController::Impl::ensureCanvasSamplingUi() {
    if (m_canvasColorSampling != nullptr) {
        return true;
    }
    if (m_constructingCanvasSamplingUi) {
        return false;
    }
    const QScopedValueRollback<bool> constructingGuard(m_constructingCanvasSamplingUi, true);
    m_canvasColorSampling = std::make_unique<ScreenshotCanvasColorSamplingSession>(owner);
    return m_canvasColorSampling != nullptr;
}

// Check that no other tool activation or capture took over during a Qt callback.
auto ScreenshotController::Impl::toolActivationGuard() const {
    return [this, lifetime = QPointer(&owner), session = m_captureState.sessionId,
            generation = m_toolActivationGeneration] {
        return lifetime && generation == m_toolActivationGeneration &&
               session == m_captureState.sessionId && !m_interaction.inactive();
    };
}

auto ScreenshotController::Impl::beginToolActivation() {
    ++m_toolActivationGeneration;
    return toolActivationGuard();
}

auto ScreenshotController::Impl::deactivateRecognition(ScreenshotToolActivationReason reason) {
    const auto current = beginToolActivation();
    if (!m_ocrController)
        return current;
    const bool wasActive = m_ocrController->active();
    if (reason == ScreenshotToolActivationReason::SelectionResize) {
        m_ocrController->deactivateForSelectionResize();
    } else {
        m_ocrController->deactivate();
    }
    if (wasActive && current())
        restoreKeyboardOwnerQueued(nullptr);
    return current;
}

void ScreenshotController::Impl::invalidateRecognitionSession() {
    ++m_toolActivationGeneration;
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
    cancelScheduledAutomaticQrRecognition();
    if (m_qrController)
        m_qrController->invalidate();
#endif
    if (m_ocrController != nullptr) {
        m_ocrController->invalidateSession();
    }
}

void ScreenshotController::Impl::createSelectionWorkflows() {
    m_selectionResizeWorkflow =
        std::make_unique<ScreenshotSelectionResizeWorkflow>(*m_selectionSettings);
    m_selectionEditWorkflow =
        std::make_unique<ScreenshotSelectionEditWorkflow>(ScreenshotSelectionEditWorkflowContext{
            owner,
            m_captureState,
            m_displaySession,
            m_geometry,
            m_interaction,
            m_selection,
            ScreenshotSelectionEditUiActions{
                [this]() { m_presentationServices->updateOverlayState(); },
                [this]() { m_presentationServices->showSelectionToolbar(); },
                [this]() { m_presentationServices->moveToolbar(); },
                [this]() { m_presentationServices->repositionToolbarForContentChange(); },
                [this]() {
                    if (!m_captureWorkflow->suppressCaptureToolbar()) {
                        m_presentationServices->showToolbar();
                    }
                },
                [this](QObject* modalParent, const ScreenshotSelectionResizeRequest& request,
                       ScreenshotApplySelectionCallback applySelection) {
                    auto historyRequest = request;
                    if (m_historyService != nullptr) {
                        historyRequest.previousParams =
                            m_historyService->latestSelectionParams(selectionRestoreTarget());
                    }
                    return m_selectionResizeWorkflow->open(modalParent, historyRequest,
                                                           std::move(applySelection));
                },
                [this]() { hideColorPicker(); },
                [this](bool suppressed) {
                    m_presentationServices->setColorPickerSuppressed(suppressed);
                },
                [this]() { m_presentationServices->requestSelectionEffectPresentation(); },
            },
            [this](const ScreenshotSelectionParams& params) {
                m_selectionSettings->setSelectionEffects(params);
            },
            [this](ScreenshotSelectionAspectRatioPreset preset, bool locked) {
                m_selectionSettings->setAspectRatioPreference(preset, locked);
            },
        });
}

bool ScreenshotController::Impl::ensureExportFeature() {
    if (m_exportService != nullptr && m_selectionExportUiServices != nullptr) {
        return true;
    }
    if (m_constructingExportFeature || m_selectionSettings == nullptr) {
        return false;
    }

    const QScopedValueRollback<bool> constructingGuard(m_constructingExportFeature, true);
    auto exportService = std::make_unique<ScreenshotExportService>(ScreenshotExportServiceContext{
        m_displaySession,
        m_canvasRuntime,
        m_geometry,
    });
    auto exportUiServices = std::make_unique<ScreenshotSelectionExportUiServices>(
        m_ocrRecognition,
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
        m_qrRecognition.get(),
#else
        nullptr,
#endif
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION || SNOW_SHOT_ENABLE_LATEX_RECOGNITION ||                    \
    SNOW_SHOT_ENABLE_IMAGE_CONVERSION || SNOW_SHOT_ENABLE_TEXT_TRANSLATION
        m_tableRecognition.data(),
#else
        nullptr,
#endif
        [controller = QPointer<ScreenshotController>(&owner)]() {
            if (controller != nullptr) {
                emit controller->showMainWindowRequested();
            }
        },
        [controller = QPointer<ScreenshotController>(&owner)]() {
            ScreenshotPinnedRecognitionProviders providers;
            if (controller == nullptr || controller->m_impl == nullptr ||
                !controller->m_impl->ensureRecognitionFeature()) {
                return providers;
            }
            providers.recognition = controller->m_impl->m_ocrRecognition;
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
            providers.qrRecognition = controller->m_impl->m_qrRecognition.get();
#endif
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION || SNOW_SHOT_ENABLE_LATEX_RECOGNITION ||                    \
    SNOW_SHOT_ENABLE_IMAGE_CONVERSION || SNOW_SHOT_ENABLE_TEXT_TRANSLATION
            providers.tableRecognition = controller->m_impl->m_tableRecognition.data();
#endif
            return providers;
        },
        m_groupManager,
        [controller = QPointer<ScreenshotController>(&owner)](
            const QVector<ScreenshotPinnedImageSnapshot>& snapshots) {
            if (controller)
                emit controller->imageStitchingRequested(snapshots);
        },
        [controller = QPointer<ScreenshotController>(&owner)](
            const ScreenshotPinnedImageSnapshot& snapshot) {
            if (controller)
                emit controller->imageSplittingRequested(
                    {snapshot.source, snapshot.originalFileName, snapshot.createdUtc,
                     snapshot.error, snapshot.outputSize, std::nullopt, snapshot.renderingBytes});
        },
        [controller = QPointer<ScreenshotController>(&owner)](const QString& id) {
            if (controller)
                emit controller->pinnedImageEditingRequested(id);
        },
        [this] {
            m_deferredPresentation.requestRestore(
                ScreenshotDeferredPresentation::Restore::Automatic);
        });
    exportUiServices->setPresentationSuspended(m_captureWorkflow &&
                                               m_captureWorkflow->captureSuspended());
    exportUiServices->setImageCompressionHandler(
        [controller = QPointer<ScreenshotController>(&owner)](
            const ScreenshotPinnedImageSnapshot& snapshot) {
            if (controller)
                emit controller->imageCompressionRequested(snapshot);
        });
    exportUiServices->setImageEditingSourceHandler(
        [controller =
             QPointer<ScreenshotController>(&owner)](const ScreenshotExportSource& source) {
            if (controller)
                emit controller->imageEditingSourceRequested(source);
        });
    m_exportService = std::move(exportService);
    exportUiServices->setRestoreFailureHandler([this]() {
        m_messages->error(QStringLiteral("restore-pinned"),
                          owner.tr("The pinned window could not be restored"));
    });
    exportUiServices->setVisibilityFailureHandler([this]() {
        m_messages->error(QStringLiteral("hide-pinned"),
                          owner.tr("The pinned windows could not be hidden"));
    });
    m_selectionExportUiServices = std::move(exportUiServices);
    return true;
}

void ScreenshotController::Impl::createSelectorWorkflow() {
    m_selectorWorkflow =
        std::make_unique<ScreenshotSelectorWorkflow>(ScreenshotSelectorWorkflowContext{
            m_captureState,
            *m_selectorCoordinator,
            *m_overlayCoordinator,
            m_displaySession,
            m_geometry,
            m_interaction,
            m_selection,
            m_intelligentSelection,
            ScreenshotSelectorPresentationCallbacks{
                [this]() { m_presentationServices->updateOverlayState(); },
                [this]() { m_presentationServices->refreshCursorPresentation(); },
                [this]() { m_presentationServices->hideToolbar(); },
                [this]() { m_presentationServices->updateOverlayCursors(); },
                [this](quint64 sessionId) {
                    if (m_captureWorkflow != nullptr) {
                        m_captureWorkflow->handleInitialSmartSelectionResolved(sessionId);
                    }
                },
            },
        });
}

void ScreenshotController::Impl::createToolCommandWorkflow() {
    m_toolCommandWorkflow =
        std::make_unique<ScreenshotToolCommandWorkflow>(ScreenshotToolCommandWorkflowContext{
            m_captureState,
            ScreenshotToolCommandActions{
                [this]() {
                    return m_intelligentSelection.smartSelectionEnabled() &&
                           m_selectorCoordinator->ready();
                },
                [this]() { m_selectorWorkflow->startRefresh(); },
                [this](const QPoint& physicalPoint) {
                    static_cast<void>(m_selectorWorkflow->updateSelectionAt(physicalPoint));
                },
                [this]() { m_selectorWorkflow->clearSelection(); },
                [this](bool enabled) {
                    m_overlayCoordinator->setCanvasInteractionEnabled(m_displaySession, enabled);
                },
                [this](SnowCanvasTool tool) {
                    m_overlayCoordinator->setCanvasTool(m_displaySession, tool);
                },
                [this](SnowCanvasShapeStyle* outStyle) {
                    return m_overlayCoordinator->tryCurrentRectangleStyle(m_displaySession,
                                                                          outStyle);
                },
                [this](const SnowCanvasShapeStyle& style, quint32 properties,
                       SnowCanvasShapeKind kind) {
                    m_overlayCoordinator->setShapeStylePatch(m_displaySession, style, properties,
                                                             kind);
                },
                [this](const SnowCanvasFilterStyle& style, quint32 properties) {
                    m_overlayCoordinator->setFilterStyle(m_displaySession, style, properties);
                },
                [this](const SnowCanvasWatermarkConfig& config) {
                    m_overlayCoordinator->setWatermarkConfig(m_displaySession, config);
                },
                [this](const SnowCanvasSpotlightConfig& config) {
                    m_overlayCoordinator->setSpotlightConfig(m_displaySession, config);
                },
                [this](const SnowCanvasTextStyle& style, quint32 properties) {
                    m_overlayCoordinator->setTextStyle(m_displaySession, style, properties);
                },
                [this](const SnowCanvasSerialNumberStyle& style,
                       std::optional<quint32> properties) {
                    m_overlayCoordinator->setSequenceNumberStyle(m_displaySession, style,
                                                                 properties);
                },
                [this](qint64 delta) {
                    m_overlayCoordinator->adjustSelectedSequenceNumbers(m_displaySession, delta);
                },
                [this]() {
                    m_overlayCoordinator->createTextForSelectedSequenceNumber(m_displaySession);
                },
                [this](int direction) {
                    return m_overlayCoordinator->stepToolbarStrokeWidth(direction);
                },
                [this]() { m_presentationServices->updateOverlayState(); },
                [this]() { m_presentationServices->updateOverlayCursors(); },
                [this]() { m_presentationServices->raiseToolbarForCanvasInteraction(); },
            },
            m_displaySession,
            m_geometry,
            m_interaction,
            m_selection,
            m_intelligentSelection,
        });
}

void ScreenshotController::Impl::createCaptureRuntimeAdapter() {
    m_captureRuntime =
        std::make_unique<ScreenshotCaptureRuntimeAdapter>(ScreenshotCaptureRuntimeAdapterContext{
            *m_selectorCoordinator,
            *m_selectorWorkflow,
            *m_overlayCoordinator,
            m_canvasRuntime,
        });
}

void ScreenshotController::Impl::createCaptureWorkflow() {
    m_captureWorkflow =
        std::make_unique<ScreenshotCaptureWorkflow>(ScreenshotCaptureWorkflowContext{
            m_captureState,
            *m_captureRuntime,
            m_geometry,
            m_displaySession,
            m_interaction,
            m_selection,
            m_intelligentSelection,
            ScreenshotCapturePresentationCallbacks{
                [this]() { m_presentationServices->updateOverlayState(); },
                [this]() { m_presentationServices->refreshCursorPresentation(); },
                [this]() { handleCapturePresented(); },
                [this]() { prepareGlobalMouseSelection(); },
                [this]() { m_presentationServices->resetPresentation(); },
                [this]() {
                    cancelPendingScrollingStart(false);
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
                    cancelScheduledAutomaticQrRecognition();
#endif
                    // A recapture may be hiding the same windows that this session is retiring.
                    // Release the native exclusion without restoring those windows.
                    if (m_recaptureBusy) {
                        m_recaptureHiddenWindows.clear();
#ifdef Q_OS_MACOS
                        m_recaptureKeyboardOwner.clear();
#endif
                        if (!m_captureWorkflow->recaptureInProgress()) {
                            finishRecapture(false, false);
                        }
                    }
                    cancelNativeImageDialog();
                    clearCanvasColorSampling();
                    if (m_selectionResizeWorkflow != nullptr) {
                        m_selectionResizeWorkflow->cancel();
                    }
                },
            },
            [this](ScreenshotCaptureEndReason reason) { terminateCapture(reason); },
            [this]() { return smartSelectionModeForCurrentRequest(); },
            [this]() {
                if (m_overlayCoordinator != nullptr) {
                    m_overlayCoordinator->refreshCanvasCreationStyles(
                        m_displaySession,
                        snow_shot::presentation::screenshotCanvasToolStyleDefaults());
                }
            },
            [this]() { restoreSelectionPreferences(); },
            []() { return snow_shot::storage::ScreenshotSettings().restoreOriginalScreenColors(); },
            []() {
                return snow_shot::storage::ScreenshotSettings().showCursor(
                    snow_shot::storage::ScreenshotType::Normal);
            },
            [this](bool succeeded, const QString& errorMessage) {
                finishRecapture(succeeded, !succeeded && !errorMessage.isEmpty());
            },
            []() { return QCursor::pos(); },
            [this]() {
                if (m_historyService != nullptr) {
                    m_historyService->resetCaptureNavigation();
                }
            },
            [this]() { return shouldPlayShutterSound(ShutterSoundTiming::CaptureStart); },
            [this]() { m_playShutterSound(); },
#ifdef Q_OS_MACOS
            [this](bool visible) { m_sessionFocus->begin(visible); },
            [this](ScreenshotCaptureFocusDisposition focus) {
                m_sessionFocus->beforeHide(focus ==
                                           ScreenshotCaptureFocusDisposition::RestorePrevious);
            },
            [this]() { m_sessionFocus->afterHide(); },
#else
            [](bool) {},
            [](ScreenshotCaptureFocusDisposition) {},
            [] {},
#endif
            [this](ScreenshotCaptureFailureReason reason) {
                // Acquisition can fail before a screenshot overlay exists to show feedback.
                if (!m_mcpOptions.isEmpty())
                    return;
                const bool displayChange = reason == ScreenshotCaptureFailureReason::DisplayChange;
                if (displayChange &&
                    m_pendingCaptureCommand.invocation.feedback != ActionFeedback::Desktop &&
                    !m_pendingCaptureCommand.copiesRecognizedText())
                    return;
                const auto error =
                    displayChange ? QCoreApplication::translate(
                                        "ScreenshotController",
                                        "The display configuration changed during capture")
                                  : QCoreApplication::translate("ScreenshotController",
                                                                "The screen could not be captured");
                QTimer::singleShot(0, &owner, [error] { showSilentResult(false, error); });
            },
        });
}

void ScreenshotController::Impl::handleCapturePresented() {
    if (auto* toolbar = m_overlayCoordinator->toolbar())
        toolbar->synchronizeCursorState();
    if (m_pendingMcpDocument) {
        const auto entry = std::exchange(m_pendingMcpDocument, {});
        const bool ok = m_historyService && m_historyService->presentTransientEntry(*entry);
        if (ok) {
            if (!entry->documentSession.isEmpty())
                static_cast<void>(m_canvasRuntime.restoreDocumentSession(entry->documentSession));
            if ((!entry->recognitionResults.isEmpty() || !entry->originalContent.isEmpty()) &&
                ensureRecognitionFeature())
                m_ocrController->seedImportedResults(entry->recognitionResults,
                                                     entry->originalContent);
            if (!entry->tool.isEmpty()) {
                QString toolError;
                static_cast<void>(owner.mcpSetTool(entry->tool, &toolError));
            }
            m_captureState.sessionState = ScreenshotSessionState::Editing;
            m_presentationServices->updateOverlayState();
            m_presentationServices->showToolbar();
            m_presentationServices->showSelectionToolbar();
            emit owner.mcpCapturePresented();
            emit owner.mcpCanvasChanged();
        }
        if (auto done = std::exchange(m_pendingMcpDocumentCompletion, {}))
            done(ok);
        return;
    }
    if (!m_mcpOptions.isEmpty()) {
        QRectF rect = m_geometry.canvasBounds();
        const auto target = m_mcpOptions.value(QStringLiteral("target")).toString();
        if (target == QStringLiteral("monitor") || target == QStringLiteral("current_monitor")) {
            rect = {};
            m_displaySession.forEachActiveDisplay(
                [&](qsizetype, const CapturedDisplayModel& display) {
                    if ((target == QStringLiteral("monitor") &&
                         display.stableId ==
                             m_mcpOptions.value(QStringLiteral("monitor_id")).toString()) ||
                        (target == QStringLiteral("current_monitor") && m_displaySession.startup &&
                         display.stableId == m_displaySession.startup->displayId))
                        rect = display.canvasRect;
                });
        } else if (target == QStringLiteral("focused_window")) {
#ifdef Q_OS_MACOS
            const auto* display =
                m_geometry.displayForLogicalPoint(m_displaySession, m_mcpFocusedBounds.center());
            if (display) {
                const qreal scale = ScreenshotGeometryMapper::canvasToLogicalScale(*display);
                rect = QRectF(display->canvasRect.topLeft() +
                                  (m_mcpFocusedBounds.topLeft() - display->logicalRect.topLeft()) /
                                      scale,
                              m_mcpFocusedBounds.size() / scale);
            } else {
                rect = {};
            }
#else
            rect = m_geometry.canvasRectForPhysicalRect(m_displaySession, m_mcpFocusedBounds);
#endif
        }
        rect = rect.intersected(m_geometry.canvasBounds());
        if (rect.isEmpty()) {
            cancelCapture();
            return;
        }
        m_selection.clearSelection();
        m_selection.setRegionType(ScreenshotRegionType::Rectangle);
        m_selection.setSelectionRect(rect);
        m_selection.clearAspectRatioPresetForReplacement();
        m_overlayInputHandler->confirmSelection();
        emit owner.mcpCapturePresented();
    }

    if (m_globalMouseDrag.active()) {
        finishGlobalMouseDragIfReleased(true);
        return;
    }
    if (ensureExportFeature() && m_selectionExportUiServices != nullptr) {
        const auto* invocationDisplay = m_displaySession.startupDisplay();
        QScreen* screen = invocationDisplay ? invocationDisplay->screen.data() : nullptr;
        if (screen == nullptr) {
            screen = QGuiApplication::primaryScreen();
        }
        m_selectionExportUiServices->prewarmPinnedWindow(screen);
    }
    if (!m_pendingHistoryEditRecordId.isEmpty()) {
        const QString recordId = std::exchange(m_pendingHistoryEditRecordId, QString());
        if (m_historyService != nullptr) {
            static_cast<void>(m_historyService->navigateToRecord(recordId));
        }
        return;
    }
}

void ScreenshotController::Impl::createDisplayConfigurationObserver() {
    m_displayConfigurationObserver = std::make_unique<ScreenshotDisplayConfigurationObserver>(
        [this](ScreenshotDisplayConfigurationObserver::Change change) {
            if (change == ScreenshotDisplayConfigurationObserver::Change::Recovery) {
                if (m_captureWorkflow)
                    m_captureWorkflow->handleDisplayRecovery();
                return;
            }
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
            cancelScheduledAutomaticQrRecognition();
            if (m_qrController)
                m_qrController->invalidate();
#endif
            if (auto cancel = std::exchange(m_cancelSaveDialog, {}))
                cancel();
            cancelPendingScrollingStart(true);
            if (activeScrollingViewport()) {
                setMoveTool();
                m_messages->warning(
                    QStringLiteral("scrolling-display-changed"),
                    QCoreApplication::translate("ScreenshotController",
                                                "Scrolling capture stopped because the display "
                                                "configuration changed. Select the region again"));
            }
            if (m_captureWorkflow != nullptr) {
                m_captureWorkflow->handleDisplayConfigurationChanged();
            }
        },
        &owner);
    m_displayConfigurationObserver->connectApplicationSignals(qApp);
    m_displayConfigurationObserver->observeCurrentScreens();
}

void ScreenshotController::Impl::createOverlayInputPipeline() {
    m_shortcutExitConfirmation =
        std::make_unique<snow_shot::presentation::ScreenshotShortcutExitConfirmation>(
            *m_windowShortcutManager,
            [this] { invoke(&ScreenshotToolbarCommandSink::cancelCapture); },
            [this](QWidget* overlay) {
                restoreKeyboardOwnerQueued(static_cast<ScreenshotOverlayWindow*>(overlay));
            },
            &owner);
    const auto localShortcutInputAllowed = [this](const QKeyEvent* recognitionCopy) {
        using ShortcutManager = snow_shot::presentation::WindowShortcutManager;
        QWidget* focus = QApplication::focusWidget();
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
        if (m_qrController && m_qrController->ownsInput(focus))
            return false;
#endif
        if (ShortcutManager::focusAcceptsTextInput(focus) &&
            !(recognitionCopy && m_ocrController && m_ocrController->ownsTextEditorInput(focus) &&
              ShortcutManager::shortcutPreservesTextEditing(*recognitionCopy)))
            return false;
        bool allowed = true;
        m_displaySession.forEachOverlay([&allowed](qsizetype, ScreenshotOverlayWindow* overlay) {
            if (overlay && overlay->canvas() && overlay->canvas()->hasActiveTextEditing())
                allowed = false;
        });
        return allowed;
    };
    ScreenshotOverlayInputActions actions{
        [this](const QPoint& physicalPoint) {
            return m_selectorWorkflow->returnToSelection(physicalPoint);
        },
        [this](const QPoint& physicalPoint) {
            static_cast<void>(m_selectorWorkflow->requestHitTest(physicalPoint));
        },
        [this]() { m_selectorCoordinator->resetHitTestState(); },
        [this](ScreenshotOverlayWindow* overlay, ScreenshotSelectionDragMode dragMode) {
            m_overlayCoordinator->setOverlayCursor(overlay, dragMode);
        },
        [this]() { m_presentationServices->hideMainToolbar(); },
        [this]() { m_presentationServices->updateOverlayState(); },
        [this]() {
            if (!m_captureWorkflow->suppressCaptureToolbar()) {
                m_presentationServices->showToolbar();
            }
        },
        [this]() { m_presentationServices->showSelectionToolbar(); },
        [this]() { cancelCapture(); },
        [this](int delta) { return m_toolCommandWorkflow->stepStrokeWidth(delta); },
        [this](int delta) { return m_overlayCoordinator->stepToolbarSelectionOpacity(delta); },
        [this](int delta) { return m_overlayCoordinator->stepToolbarSpotlightOpacity(delta); },
        [this](int delta) { return m_overlayCoordinator->stepToolbarFilterIntensity(delta); },
        [this](int delta) {
            return m_overlayCoordinator->stepToolbarBrushFilterStrokeWidth(delta);
        },
        [this](int delta) { return m_overlayCoordinator->stepToolbarWatermarkFontSize(delta); },
        [this]() { copySelectionToClipboard(); },
        [localShortcutInputAllowed] { return localShortcutInputAllowed(nullptr); },
        [this](const QString& actionId) { return activateScreenshotShortcut(actionId); },
        [this](const QString& toolId) {
            ScreenshotToolbarWindow* toolbar =
                m_overlayCoordinator != nullptr ? m_overlayCoordinator->ensureToolbar() : nullptr;
            return toolbar != nullptr && toolbar->activateDrawingShortcut(toolId);
        },
        [this]() { return m_historyService != nullptr && m_historyService->navigatePrevious(); },
        [this]() { return m_historyService != nullptr && m_historyService->navigateNext(); },
        [this]() {
            if (!m_historyService || !m_historyService->viewingHistoricalScreenshot())
                return false;
            m_selectorCoordinator->resetHitTestState();
            m_selectorWorkflow->returnToManualSelection();
            return true;
        },
        [this](ScreenshotOverlayWindow* overlay, const QPointF& localPosition) {
            m_presentationServices->requestColorPickerPresentation(overlay, localPosition);
        },
        [this](ScreenshotOverlayWindow* overlay, const QPointF& localPosition) {
            m_presentationServices->updatePointerPresentation(overlay, localPosition);
        },
        [this](const QPointF& virtualPosition) {
            if (!m_globalMouseDrag.released())
                m_presentationServices->requestSelectionDragColorPickerPresentation(
                    virtualPosition);
        },
        [this]() {
            m_presentationServices->flushColorPickerPresentation();
            return m_colorPickerController->copyColorToClipboard(
                m_presentationServices->colorPickerContext());
        },
        [this]() {
            m_presentationServices->flushColorPickerPresentation();
            return m_colorPickerController->cycleFormat(
                m_presentationServices->colorPickerContext());
        },
        [this]() {
            m_presentationServices->flushColorPickerPresentation();
            return m_colorPickerController->toggleCoordinateMode(
                m_presentationServices->colorPickerContext());
        },
        [this](const QPoint& direction) { return moveCursorOnePixel(direction); },
        [this]() { handleSelectionConfirmed(); },
        [this]() { return selectPreviousSelection(); },
        [this](ScreenshotActiveTool tool, ScreenshotToolActivationReason reason) {
            return activateTool(tool, reason);
        },
        [this]() {
            if (m_canvasColorSampling)
                m_canvasColorSampling->end();
            m_canvasColorSampler.reset();
            setCanvasColorSamplingActive(false);
        },
        [this](ScreenshotOverlayWindow* overlay, const QPointF& localPosition) {
            const QImage preview = canvasColorPreviewAtPhysicalPoint(
                overlay, canvasColorPhysicalPositionAt(overlay, localPosition));
            return m_canvasColorSampling && m_canvasColorSampling->commit(preview, [this]() {
                m_canvasColorSampler.reset();
                setCanvasColorSamplingActive(false);
            });
        },
        [this]() {
            const ScreenshotToolbarWindow* toolbar =
                m_overlayCoordinator != nullptr ? m_overlayCoordinator->toolbar() : nullptr;
            return toolbar != nullptr && toolbar->isVisible();
        },
        [this](ScreenshotOverlayWindow* overlay, const QPointF& localPosition) {
            updateCanvasColorSamplingPreview(overlay, localPosition);
        },
        [this]() { return m_physicalCursor != nullptr && m_physicalCursor->isSupported(); },
        [this]() { return canRecapture(); },
        [this]() { return requestCancelCaptureViaShortcut(); },
        [this](const QPoint& point, quint32 displayId) {
            if (m_selectorWorkflow)
                static_cast<void>(m_selectorWorkflow->requestHitTest(point, displayId));
        },
        [this](const QString& actionId) {
            const auto* command = snow_shot::presentation::captureCommandForShortcut(actionId);
            return command && commandState(*command).enabled;
        },
        [this](const QString& toolId) { return canActivateDrawingShortcut(toolId); },
        [this](ScreenshotSelectionIntent intent) {
            if (intent == ScreenshotSelectionIntent::SupersedeWithCommand) {
                resetPendingCaptureRequest();
                m_captureWorkflow->enableCaptureToolbar();
            } else if (m_captureWorkflow->suppressCaptureToolbar()) {
                return;
            }
            if (auto* toolbar = m_overlayCoordinator->ensureToolbar()) {
                toolbar->suppressRememberedDrawingTool();
            }
        },
    };
    actions.toolOptionsShortcutContext = [this] {
        const auto* toolbar = m_overlayCoordinator->toolbar();
        return toolbar && toolbar->palette() && toolbar->palette()->toolOptionsShortcutContext();
    };
    actions.canNavigateHistoryPrevious = [this] {
        return m_historyService && m_historyService->canNavigatePrevious();
    };
    actions.currentLogicalCursorPosition = [this] {
        return m_displaySession.logicalCursorPosition();
    };
    actions.toggleGuidesForCurrentSession = [this] {
        return m_presentationServices->toggleGuideLines();
    };
    actions.cursorVisibilityAvailable = [this] { return screenshotCursorAvailable(); };
    actions.toggleCursorVisibility = [this] {
        return setScreenshotCursorVisible(!m_displaySession.cursorVisible);
    };
    actions.setEffectCursor = [](ScreenshotOverlayWindow* overlay,
                                 ScreenshotSelectionEffectHandle handle) {
        ScreenshotOverlayCanvasPresenter::setOverlayEffectCursor(overlay, handle);
    };
    actions.previewSelectionEffect = [this](ScreenshotSelectionEffectHandle handle, int value) {
        m_selectionEditWorkflow->previewSelectionEffect(handle, value);
    };
    actions.commitSelectionEffects = [this] { m_selectionEditWorkflow->commitSelectionEffects(); };
    actions.effectCanvas = [](const ScreenshotOverlayWindow* overlay) {
        return overlay != nullptr ? overlay->canvas() : nullptr;
    };
    actions.persistSelectionAspectRatioPreference =
        [this](ScreenshotSelectionAspectRatioPreset preset, bool locked) {
            m_selectionSettings->setAspectRatioPreference(preset, locked);
        };
    actions.requestSelectionDragPresentation = [this] {
        m_presentationServices->requestSelectionDragPresentation();
    };
    actions.adjustSelectionFromToolbar = [this](int minDx, int minDy, int maxDx, int maxDy) {
        m_selectionEditWorkflow->adjustSelectionFromToolbar(minDx, minDy, maxDx, maxDy);
    };
    actions.selectNextPreviousSelection = [this] { return selectPreviousSelection(false); };
    actions.regionOperationAvailable = [this] { return !m_recaptureBusy; };
    actions.recognitionCopyInputAllowed = [localShortcutInputAllowed](const QKeyEvent& event) {
        return localShortcutInputAllowed(&event);
    };
    m_overlayInputHandler =
        std::make_unique<ScreenshotOverlayInputHandler>(ScreenshotOverlayInputHandlerContext{
            m_captureState,
            m_interaction,
            m_selection,
            m_intelligentSelection,
            m_geometry,
            m_displaySession,
            actions,
        });
    m_overlayShortcutController = std::make_unique<ScreenshotOverlayShortcutController>(
        *m_windowShortcutManager, *m_overlayInputHandler, m_interaction, m_intelligentSelection,
        std::move(actions), &owner);
    m_overlayEventAdapter->setEventTargets(
        *m_overlayInputHandler,
        [this]() { m_presentationServices->raiseToolbarForCanvasInteraction(); },
        [this](ScreenshotOverlayWindow* overlay, const QPointF& position) {
            if (!m_globalMouseDrag.active())
                m_presentationServices->updateCanvasPointerPresentation(overlay, position);
        });
}

bool ScreenshotController::Impl::moveCursorOnePixel(const QPoint& direction) {
    const bool canvasColorSampling =
        m_overlayInputHandler != nullptr && m_overlayInputHandler->canvasColorSamplingActive();
    if (m_physicalCursor == nullptr || m_colorPickerController == nullptr ||
        m_presentationServices == nullptr ||
        (!canvasColorSampling && !m_interaction.cursorMovementEnabled())) {
        return false;
    }

    // Cursor movement also serves recognition and the dedicated canvas eyedropper.
    if (m_captureState.presentationSuppressed || m_captureState.captureInProgress ||
        m_interaction.inactive() || m_interaction.scrollingCapture()) {
        return false;
    }

    const auto result = m_physicalCursor->movePixels(direction, 1, [this, canvasColorSampling] {
        if (canvasColorSampling)
            return;
        if (auto* overlay = overlayForWidget(QWidget::mouseGrabber()))
            overlay->confirmPendingCanvasDrag();
    });
    if (!result.commandApplied()) {
        return false;
    }
    // A successful native warp supersedes queued hover samples, even if its
    // resulting position could not be read or canvas sampling owns the cursor.
    m_presentationServices->discardColorPickerPresentation();
    if (!result.position.has_value()) {
        return true;
    }

    if (canvasColorSampling) {
        const CapturedDisplayModel* display =
#ifdef Q_OS_MACOS
            m_geometry.displayForLogicalPoint(
                m_displaySession, m_physicalCursor->logicalPosition().value_or(QCursor::pos()));
#else
            m_geometry.displayForPhysicalPoint(m_displaySession, result.position.value());
#endif
        ScreenshotOverlayWindow* overlay = m_displaySession.overlayForDisplay(display);
        if (display != nullptr && overlay != nullptr) {
            updateCanvasColorSamplingPreviewAtPhysicalPoint(overlay, result.position.value());
        }
        return true;
    }
    // A silent native warp dispatches input synchronously and may change the selection.
    m_presentationServices->refreshCursorPresentation(result.position);
    return true;
}

bool ScreenshotController::Impl::canRecapture() const {
    if (m_recaptureBusy || m_captureWorkflow == nullptr ||
        m_captureWorkflow->recaptureInProgress() ||
        m_captureState.sessionState != ScreenshotSessionState::Editing ||
        m_captureState.captureInProgress || !m_interaction.moveToolActive() ||
        m_interaction.dragging() || m_interaction.scrollingCapture() ||
        m_selection.regionOperationActive()) {
        return false;
    }
    if (snow_shot::presentation::WindowShortcutManager::focusAcceptsTextInput(
            QApplication::focusWidget())) {
        return false;
    }
    bool textEditing = false;
    m_displaySession.forEachOverlay([&textEditing](qsizetype, ScreenshotOverlayWindow* overlay) {
        if (overlay != nullptr && overlay->canvas() != nullptr &&
            overlay->canvas()->hasActiveTextEditing()) {
            textEditing = true;
        }
    });
    return !textEditing;
}

void ScreenshotController::Impl::setSelectionDisplayUnit(ScreenshotSelectionDisplayUnit unit) {
    if (!snow_shot::storage::ScreenshotUiSettings().setSelectionDisplayUnit(
            screenshotSelectionDisplayUnitId(unit))) {
        reloadUiPreferences();
    }
}

void ScreenshotController::Impl::setSelectionToolbarHidden(bool hidden) {
    if (m_overlayCoordinator != nullptr) {
        m_overlayCoordinator->setSelectionToolbarHidden(hidden);
    }
    if (!hidden && m_presentationServices != nullptr) {
        m_presentationServices->showSelectionToolbar();
    }
}

void ScreenshotController::Impl::requestRecapture() {
    if (!canRecapture()) {
        return;
    }

    cancelLivePinInitialization();
    cancelCloudUpload();
    m_recaptureBusy = true;
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
    if (m_qrController)
        m_qrController->setSuspended(true);
#endif
    const quint64 generation = ++m_recaptureGeneration;
    if (ScreenshotToolbarWindow* toolbar = m_overlayCoordinator->toolbar()) {
        toolbar->setRecaptureBusy(true);
    }
#if defined(Q_OS_WIN) || defined(_WIN32)
    if (m_captureState.captureCursor) {
        m_recaptureCursorRefresh =
            std::make_unique<snow_shot::platform::windows::CursorRefresh>(&owner);
    }
#endif
    prepareRecaptureWindows(generation);
}

void ScreenshotController::Impl::prepareRecaptureWindows(quint64 generation) {
    if (!m_recaptureBusy || generation != m_recaptureGeneration) {
        return;
    }

    const QVector<QWidget*> visibleWindows =
        m_overlayCoordinator->visibleRecaptureWindows(m_displaySession);

#ifdef Q_OS_MACOS
    // ScreenCaptureKit filters explicit window IDs while the editing UI stays visible.
    // NSWindow sharingType alone does not exclude windows from ScreenCaptureKit.
    QVector<std::uint32_t> excludedWindowIds;
    excludedWindowIds.reserve(visibleWindows.size());
    for (QWidget* window : std::as_const(visibleWindows)) {
        const auto windowId = snow_shot::platform::captureWindowId(window);
        if (!windowId) {
            finishRecapture(false, true);
            return;
        }
        excludedWindowIds.push_back(*windowId);
    }
    m_recaptureKeyboardOwner = keyboardOwnerOverlay();
    if (m_captureState.captureCursor) {
        m_recaptureFocus = snow_shot::platform::macos::createRecaptureFocus(visibleWindows);
        m_recaptureFocus->prepare([this, generation, excludedWindowIds](bool ready) {
            if (!m_recaptureBusy || generation != m_recaptureGeneration)
                return;
            if (!ready) {
                finishRecapture(false, true);
                return;
            }
            beginRecaptureCapture(generation, excludedWindowIds);
        });
    } else {
        beginRecaptureCapture(generation, excludedWindowIds);
    }
#else

#if defined(Q_OS_WIN) || defined(_WIN32)
    if (snow_shot::platform::supportsWindowCaptureExclusion()) {
        m_recaptureExclusion = std::make_unique<snow_shot::presentation::WindowCaptureExclusion>(
            snow_shot::platform::windows::setWindowExcludedFromCapture);
        m_recaptureInputTransparency =
            std::make_unique<snow_shot::presentation::WindowInputTransparency>(
                snow_shot::platform::windows::setWindowInputTransparent);
        bool excludedAll = true;
        for (QWidget* window : std::as_const(visibleWindows)) {
            if (!m_recaptureExclusion->exclude(window) ||
                !m_recaptureInputTransparency->enable(window)) {
                excludedAll = false;
                break;
            }
        }
        if (excludedAll) {
            beginRecaptureCapture(generation);
            return;
        }
        m_recaptureExclusion->restore();
        m_recaptureExclusion.reset();
        m_recaptureInputTransparency.reset();
    }
#endif

    m_recaptureHiddenWindows.clear();
    m_recaptureHiddenWindows.reserve(visibleWindows.size());
    for (QWidget* window : std::as_const(visibleWindows)) {
        m_recaptureHiddenWindows.push_back(window);
        window->hide();
    }
    m_recaptureHideTimer.start();
    QTimer::singleShot(0, &owner,
                       [this, generation]() { waitForRecaptureWindowsHidden(generation); });
#endif
}

void ScreenshotController::Impl::waitForRecaptureWindowsHidden(quint64 generation) {
    if (!m_recaptureBusy || generation != m_recaptureGeneration) {
        return;
    }

    bool hidden = true;
    for (const QPointer<QWidget>& window : std::as_const(m_recaptureHiddenWindows)) {
        if (window.isNull()) {
            continue;
        }
        bool nativeVisible = false;
#if defined(Q_OS_WIN) || defined(_WIN32)
        nativeVisible = snow_shot::platform::windows::isNativeWindowVisible(window.data());
#endif
        if (window->isVisible() || nativeVisible) {
            hidden = false;
            break;
        }
    }

    if (hidden) {
#if defined(Q_OS_WIN) || defined(_WIN32)
        if (!snow_shot::platform::windows::flushWindowComposition()) {
            finishRecapture(false, true);
            return;
        }
#endif
        beginRecaptureCapture(generation);
        return;
    }
    if (m_recaptureHideTimer.hasExpired(kRecaptureHideTimeoutMs)) {
        finishRecapture(false, true);
        return;
    }
    QTimer::singleShot(kRecaptureHidePollIntervalMs, &owner,
                       [this, generation]() { waitForRecaptureWindowsHidden(generation); });
}

void ScreenshotController::Impl::beginRecaptureCapture(
    quint64 generation, const QVector<std::uint32_t>& excludedWindowIds) {
    if (!m_recaptureBusy || generation != m_recaptureGeneration || m_captureWorkflow == nullptr) {
        finishRecapture(false, false);
        return;
    }
#if defined(Q_OS_WIN) || defined(_WIN32)
    if (m_recaptureCursorRefresh != nullptr) {
        m_recaptureCursorRefresh->refresh([this, generation](bool ready) {
            if (!m_recaptureBusy || generation != m_recaptureGeneration) {
                return;
            }
            if (!ready || !m_captureWorkflow->startRecapture()) {
                finishRecapture(false, true);
            }
        });
        return;
    }
#endif
    if (!m_captureWorkflow->startRecapture(excludedWindowIds)) {
        finishRecapture(false, false);
    }
}

void ScreenshotController::Impl::restoreRecaptureWindows() {
#ifdef Q_OS_MACOS
    m_recaptureFocus.reset();
    const QPointer<ScreenshotOverlayWindow> keyboardOwner = m_recaptureKeyboardOwner;
    m_recaptureKeyboardOwner.clear();
    if (keyboardOwner && keyboardOwner->isVisible() &&
        m_captureState.sessionState == ScreenshotSessionState::Editing) {
        snow_shot::platform::macos::activateWindow(keyboardOwner);
        restoreKeyboardOwnerQueued(keyboardOwner);
    }
#endif
#if defined(Q_OS_WIN) || defined(_WIN32)
    m_recaptureCursorRefresh.reset();
    const bool inputSurfacesChanged =
        m_recaptureInputTransparency != nullptr || !m_recaptureHiddenWindows.isEmpty();
#endif
    m_recaptureInputTransparency.reset();
    if (m_recaptureExclusion != nullptr) {
        m_recaptureExclusion->restore();
        m_recaptureExclusion.reset();
    }
    for (const QPointer<QWidget>& window : std::as_const(m_recaptureHiddenWindows)) {
        if (!window.isNull()) {
            window->show();
        }
    }
    m_recaptureHiddenWindows.clear();
#if defined(Q_OS_WIN) || defined(_WIN32)
    if (inputSurfacesChanged && !snow_shot::platform::windows::refreshCursorUnderPointer()) {
        qWarning("Could not refresh the cursor after restoring recapture windows");
    }
#endif
}

void ScreenshotController::Impl::finishRecapture(bool succeeded, bool reportFailure) {
    if (!m_recaptureBusy) {
        return;
    }
    ++m_recaptureGeneration;
    restoreRecaptureWindows();
    m_recaptureBusy = false;
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
    if (m_qrController)
        m_qrController->setSuspended(false);
#endif
    if (ScreenshotToolbarWindow* toolbar =
            m_overlayCoordinator != nullptr ? m_overlayCoordinator->toolbar() : nullptr) {
        toolbar->setRecaptureBusy(false);
        toolbar->synchronizeCursorState();
    }

    if (succeeded) {
        ++m_captureEpoch;
        emit owner.mcpCanvasChanged();
        invalidateRecognitionSession();
        startAutomaticQrRecognition();
        if (m_autoFilterController != nullptr) {
            m_autoFilterController->resetSession();
        }
        if (m_historyService != nullptr) {
            m_historyService->resetCaptureNavigation();
        }
        return;
    }
    emit owner.mcpCanvasChanged();
    if (reportFailure && m_messages != nullptr &&
        m_captureState.sessionState == ScreenshotSessionState::Editing) {
        m_messages->error(
            QStringLiteral("recapture"),
            QCoreApplication::translate("ScreenshotController", "Could not recapture the screen"));
    }
}

bool ScreenshotController::Impl::screenshotCursorAvailable() const {
    return m_displaySession.cursorAvailable && !m_captureState.captureInProgress &&
           !m_recaptureBusy && !m_interaction.scrollingCapture() &&
           (m_captureState.sessionState == ScreenshotSessionState::Editing ||
            m_captureState.sessionState == ScreenshotSessionState::OverlayVisible) &&
           (!m_historyService || !m_historyService->navigationInProgress());
}

bool ScreenshotController::Impl::setScreenshotCursorVisible(bool visible) {
    if (!screenshotCursorAvailable())
        return false;
    if (visible == m_displaySession.cursorVisible)
        return true;
    m_displaySession.cursorVisible = visible;
    QRectF damage;
    m_displaySession.forEachImageSource([&](qsizetype, const CapturedDisplayModel& display) {
        const QRectF cursor = screenshotCursorCanvasRect(display);
        if (!cursor.isEmpty())
            damage = damage.isEmpty() ? cursor : damage.united(cursor);
    });
    const bool hasImageSources = m_displaySession.hasImageSources();
    const ScreenshotImageSource imageSource = screenshotDisplaySessionImageSource(m_displaySession);
    m_displaySession.forEachActiveOverlay(
        [&](qsizetype, const CapturedDisplayModel& display, ScreenshotOverlayWindow* overlay) {
            if (hasImageSources)
                overlay->setScreenshotImageSource(imageSource, damage, imageSource);
            else
                overlay->setScreenshotImageSource(screenshotDisplayImageSource(display, visible),
                                                  damage, imageSource);
        });
    const QPointer<ScreenshotController> lifetime(&owner);
    invalidateRecognitionSession();
    if (!lifetime)
        return true;
    // The source pixels changed. Leave recognition through the normal tool transition
    // unless a callback has already activated another tool or recognition session.
    if (isScreenshotRecognitionTool(m_interaction.activeTool()) &&
        (!m_ocrController || !m_ocrController->active()))
        setMoveTool();
    if (!lifetime)
        return true;
    if (m_autoFilterController)
        m_autoFilterController->resetSession();
    if (auto* toolbar = m_overlayCoordinator->toolbar())
        toolbar->synchronizeCursorState();
    m_presentationServices->updateOverlayState();
    m_presentationServices->refreshCursorPresentation();
    emit owner.mcpCanvasChanged();
    return true;
}

void ScreenshotController::Impl::createToolbarCommands() {
    m_overlayCoordinator->setToolbarCommandSinks(*this, *this);
}

void ScreenshotController::Impl::undoCanvasEdit() {
    if (m_ocrController != nullptr && m_ocrController->tableModeActive()) {
        m_ocrController->undoTableEdit();
        return;
    }
    if (m_ocrController != nullptr && m_ocrController->latexModeActive()) {
        m_ocrController->undoTextEdit();
        return;
    }
    if (m_ocrController != nullptr && m_ocrController->qrModeActive()) {
        return;
    }
    if (m_ocrController != nullptr && m_ocrController->editing()) {
        m_ocrController->undoTextEdit();
        return;
    }
    m_overlayCoordinator->undoCanvasEdit();
}

void ScreenshotController::Impl::redoCanvasEdit() {
    if (m_ocrController != nullptr && m_ocrController->tableModeActive()) {
        m_ocrController->redoTableEdit();
        return;
    }
    if (m_ocrController != nullptr && m_ocrController->latexModeActive()) {
        m_ocrController->redoTextEdit();
        return;
    }
    if (m_ocrController != nullptr && m_ocrController->qrModeActive()) {
        return;
    }
    if (m_ocrController != nullptr && m_ocrController->editing()) {
        m_ocrController->redoTextEdit();
        return;
    }
    m_overlayCoordinator->redoCanvasEdit();
}

void ScreenshotController::Impl::connectSelectorSignals() {
    QObject::connect(m_selectorCoordinator,
                     &ScreenshotSelectorCoordinator::accessibilityPermissionRequired, &owner,
                     [this] {
                         if (!m_interaction.inactive())
                             m_messages->warning(
                                 QStringLiteral("smart-selection-permission"),
                                 QCoreApplication::translate(
                                     "ScreenshotController",
                                     "Smart selection is using window mode. Enable Accessibility "
                                     "access in screenshot settings to select window elements"));
                     });
    QObject::connect(m_selectorCoordinator, &ScreenshotSelectorCoordinator::refreshFinished, &owner,
                     [this](bool ok) {
                         if (!m_globalMouseDrag.active())
                             m_selectorWorkflow->handleRefreshFinished(ok);
                     });
    QObject::connect(m_selectorCoordinator, &ScreenshotSelectorCoordinator::initialResultReady,
                     &owner, [this](bool ok, const QVector<QRectF>& hitRects, quint32 displayId) {
                         if (!m_globalMouseDrag.active())
                             m_selectorWorkflow->handleInitialResult(ok, hitRects, displayId);
                     });
    QObject::connect(m_selectorCoordinator, &ScreenshotSelectorCoordinator::refinementReady, &owner,
                     [this](const QVector<QRectF>& rects, quint32 displayId, bool replacePath) {
                         if (!m_globalMouseDrag.active())
                             m_selectorWorkflow->handleRefinement(rects, displayId, replacePath);
                     });
    QObject::connect(m_selectorCoordinator, &ScreenshotSelectorCoordinator::targetChanged, &owner,
                     [this]() { m_selectorWorkflow->handleTargetChanged(); });
}

void ScreenshotController::Impl::syncActiveTool() {
    // Scrolling has its own toolbar presentation even though its interaction tool is Move.
    if (m_interaction.inactive() || m_interaction.scrollingCapture())
        return;
    if (auto* toolbar = m_overlayCoordinator->toolbar())
        toolbar->setActiveTool(
            snow_shot::presentation::paletteToolForActiveTool(m_interaction.activeTool()));
}

void ScreenshotController::Impl::commitRecognitionTool(ScreenshotActiveTool tool) {
    if (m_interaction.inactive())
        return;
    const bool wasFiltering = m_interaction.activeTool() == ScreenshotActiveTool::AutoFilter;
    if (tool == ScreenshotActiveTool::Move)
        m_interaction.setMoveTool(m_selection.hasPixelSelection(), false);
    else
        m_interaction.setCanvasTool(tool);
    // Auto Filter draws a separate overlay even when recognition hides canvas content.
    // Switch it off only on commit, and restore it if a later recognition switch fails.
    const bool filtering = tool == ScreenshotActiveTool::AutoFilter;
    if (wasFiltering != filtering) {
        const auto current = toolActivationGuard();
        const auto canvasTool = filtering ? SnowCanvasTool::AutoFilter : SnowCanvasTool::Select;
        m_overlayCoordinator->setCanvasTool(m_displaySession, canvasTool);
        if (!current())
            return;
    }
    syncActiveTool();
}

void ScreenshotController::Impl::setCanvasTool(SnowCanvasTool tool) {
    activateEditingTool(tool, ScreenshotToolActivationReason::Command);
}

void ScreenshotController::Impl::setMoveTool() {
    activateEditingTool(std::nullopt, ScreenshotToolActivationReason::Command);
}

void ScreenshotController::Impl::activateEditingTool(std::optional<SnowCanvasTool> canvasTool,
                                                     ScreenshotToolActivationReason reason) {
    if (m_interaction.inactive())
        return;
    const auto current = deactivateRecognition(reason);
    if (!current())
        return;
    const bool stopped = stopScrollingCapture(true);
    if (!current())
        return;
    if (!canvasTool)
        static_cast<void>(resetCanvasEditingState());
    else if (*canvasTool == SnowCanvasTool::AutoFilter)
        prepareAutoFilter();
    if (!current())
        return;

    if (canvasTool)
        m_toolCommandWorkflow->setCanvasTool(*canvasTool);
    else
        m_toolCommandWorkflow->setMoveTool();
    if (!current())
        return;
    syncActiveTool();
    if (current() && canvasTool == SnowCanvasTool::AutoFilter)
        m_autoFilterController->validate();
    if (current() && stopped)
        restoreToolUiAfterScrollingCapture();
}

bool ScreenshotController::Impl::activateTool(ScreenshotActiveTool tool,
                                              ScreenshotToolActivationReason reason) {
    if (m_interaction.inactive())
        return false;
    if (isScreenshotRecognitionTool(tool) && reason == ScreenshotToolActivationReason::Command) {
        // A queued request replaces older requests, but must let an in-flight switch
        // to Move finish before checking the selection on the next event loop turn.
        const auto current = toolActivationGuard();
        const auto request = ++m_queuedRecognitionRequestId;
        const auto revision = m_interaction.selectionModeRevision();
        QTimer::singleShot(0, &owner, [this, tool, current, request, revision] {
            if (current() && request == m_queuedRecognitionRequestId &&
                m_interaction.selectionModeRevision() == revision)
                activateRecognitionToolForSelection(tool);
        });
        return true;
    }

    const QPointer<ScreenshotController> lifetime(&owner);
    if (isScreenshotRecognitionTool(tool)) {
        // Resize and reselection restore synchronously before presenting the region.
        activateRecognitionToolForSelection(tool);
    } else {
        const auto canvasTool = snow_shot::presentation::canvasToolForActiveTool(tool);
        if (!canvasTool && tool != ScreenshotActiveTool::Move)
            return false;
        activateEditingTool(canvasTool, reason);
    }
    return lifetime && !m_interaction.inactive() && m_interaction.activeTool() == tool;
}

void ScreenshotController::Impl::activateRecognitionToolForSelection(ScreenshotActiveTool tool) {
    if (!m_interaction.moveToolActive() || m_interaction.dragging() ||
        !m_selection.hasPixelSelection()) {
        return;
    }

    activateRecognitionTool(tool, RecognitionIntent::Restore);
}

void ScreenshotController::Impl::setOcrTool() {
    invoke(&ScreenshotToolbarCommandSink::setOcrTool);
}

void ScreenshotController::Impl::recognizeTextAndCopy() {
    invoke(&ScreenshotToolbarCommandSink::recognizeTextAndCopy);
}

void ScreenshotController::Impl::enableCopyAfterRecognitionFromToolbar() {
    using adqt::widgets::AdModal;
    using snow_shot::storage::ScreenshotSettings;
    if (m_copyAfterRecognitionPrompt || m_interaction.inactive() ||
        m_interaction.activeTool() != ScreenshotActiveTool::Ocr)
        return;

    const auto current = toolActivationGuard();
    const auto enable = [this, current] {
        if (!ScreenshotSettings().setAutoExecuteAfterTextRecognition(
                QStringLiteral("copy_text_and_end_screenshot")))
            qWarning("Could not save copy after recognition setting");
        if (current())
            recognizeTextAndCopy();
    };
    if (ScreenshotSettings().copyAfterRecognitionPromptShown()) {
        enable();
        return;
    }

    rememberKeyboardOwner(QApplication::focusWidget());
    const QPointer<ScreenshotOverlayWindow> keyboardOwner(keyboardOwnerOverlay());
    auto* dialogOwner = screenshotSelectionDialogOwner(m_displaySession, m_geometry,
                                                       dialogSelectionBounds(), keyboardOwner);
    adqt::widgets::AdModalService::Request options;
    options.preferredWidth = 540;
    options.windowModality = Qt::ApplicationModal;
    auto* modal = snow_shot::presentation::modal_window::createConfirmation(&owner, dialogOwner,
                                                                            std::move(options));
    m_copyAfterRecognitionPrompt = modal;
    modal->setObjectName(QStringLiteral("screenshotCopyAfterRecognitionPrompt"));
    const auto translate = [modal] {
        modal->setWindowTitle(QCoreApplication::translate(
            "ScreenshotController", "Copy recognized text and end screenshot"));
        modal->setText(QCoreApplication::translate(
            "ScreenshotController",
            "With this option enabled, starting text recognition in the screenshot window will "
            "immediately end the current screenshot session. Once recognition is complete, the "
            "recognized text will be copied to the clipboard. You can change this behavior later "
            "under “Auto execute after text recognition” in the screenshot settings"));
        modal->setRejectText(QCoreApplication::translate("ScreenshotController", "Cancel"));
        modal->setAcceptText(
            QCoreApplication::translate("ScreenshotController", "Copy and end screenshot"));
    };
    translate();
    QObject::connect(&snow_shot::presentation::LanguageManager::instance(),
                     &snow_shot::presentation::LanguageManager::languageChanged, modal, translate);
    const auto suspension = m_windowShortcutManager->suspendInput();
    QObject::connect(modal, &AdModal::finished, &owner,
                     [this, suspension, current, keyboardOwner, enable](AdModal::DialogCode code) {
                         m_copyAfterRecognitionPrompt.clear();
                         m_windowShortcutManager->resumeInput(suspension);
                         if (!current())
                             return;
                         if (code == AdModal::DialogCode::Accepted)
                             enable();
                         else
                             restoreKeyboardOwnerQueued(keyboardOwner);
                     });
    QObject::connect(modal, &AdModal::openChanged, modal, [](bool open) {
        if (open && !ScreenshotSettings().markCopyAfterRecognitionPromptShown())
            qWarning("Could not save copy after recognition prompt history");
    });
    modal->open();
}

CaptureActionStart ScreenshotController::Impl::activateRecognitionTool(
    ScreenshotActiveTool tool, RecognitionIntent intent, CaptureCommandInvocation invocation) {
    if (m_interaction.inactive())
        return {};

    const auto current = beginToolActivation();
    if (!ensureRecognitionFeature() || !current())
        return {};
    const bool stopped = stopScrollingCapture(true);
    if (!current())
        return {};
    // The stopped capture cannot be restored if recognition fails to open.
    if (stopped && m_interaction.scrollingCapture())
        m_interaction.setMoveTool(m_selection.hasPixelSelection(), false);

    const bool translation = tool == ScreenshotActiveTool::TextTranslation;
    if (translation ||
        (tool == ScreenshotActiveTool::Ocr && intent != RecognitionIntent::Restore)) {
        ++m_ocrActivationId;
        m_ocrFromQuickOcrAction = invocation.quickOcr;
        m_ocrTranslateAfterRecognition = translation;
        if (invocation.directExport) {
            m_ocrAutoActionHandledActivationId = m_ocrActivationId;
            return copyRecognitionInBackground(CaptureAction::RecognizeText);
        }
        static_cast<void>(resetCanvasEditingState(/*preserveTool=*/true));
        if (!current())
            return {};
    }
    m_ocrController->activate(tool);
    if (!current())
        return {};
    m_presentationServices->updateOverlayState();
    if (current() && stopped)
        restoreToolUiAfterScrollingCapture();
    return {CaptureActionStart::Started};
}

void ScreenshotController::Impl::handleAutomaticTextRecognitionAction(bool available) {
    if (!available || m_ocrController == nullptr || !m_ocrController->active() ||
        m_ocrController->mode() != ScreenshotOcrController::Mode::Text ||
        !m_ocrController->hasTextResult()) {
        return;
    }
    if (m_ocrTranslateAfterRecognition &&
        m_interaction.activeTool() == ScreenshotActiveTool::TextTranslation) {
        m_ocrTranslateAfterRecognition = false;
        m_ocrAutoActionHandledActivationId = m_ocrActivationId;
        m_ocrController->beginTextTranslation();
        return;
    }
    if (m_ocrAutoActionHandledActivationId == m_ocrActivationId) {
        return;
    }

    m_ocrAutoActionHandledActivationId = m_ocrActivationId;

    const QString action =
        snow_shot::storage::ScreenshotSettings().autoExecuteAfterTextRecognition();
    if (action == QStringLiteral("copy_text") ||
        (m_ocrFromQuickOcrAction && action == QStringLiteral("quick_copy_text"))) {
        static_cast<void>(
            m_ocrController->copyRecognitionToClipboard(ScreenshotRecognitionCopy::SourceText));
    } else if (action == QStringLiteral("enable_edit_mode")) {
        m_ocrController->beginTextEditing();
    }
}

void ScreenshotController::Impl::setTextTranslationTool() {
    activateRecognitionTool(ScreenshotActiveTool::TextTranslation);
}

void ScreenshotController::Impl::setDocumentTool() {
    activateRecognitionTool(ScreenshotActiveTool::Document);
}

void ScreenshotController::Impl::setTableTool() {
    activateRecognitionTool(ScreenshotActiveTool::Table);
}

void ScreenshotController::Impl::setQrTool() {
    activateRecognitionTool(ScreenshotActiveTool::Qr);
}

void ScreenshotController::Impl::setMarkdownTool() {
    activateRecognitionTool(ScreenshotActiveTool::Markdown);
}

void ScreenshotController::Impl::setLatexTool() {
    activateRecognitionTool(ScreenshotActiveTool::Latex);
}

void ScreenshotController::Impl::setHtmlTool() {
    activateRecognitionTool(ScreenshotActiveTool::Html);
}

void ScreenshotController::Impl::setRecognitionModel(const QString& selection) {
    if (m_ocrController)
        m_ocrController->setRecognitionModel(selection);
}

void ScreenshotController::Impl::mergeTableSelection() {
    if (m_ocrController != nullptr) {
        m_ocrController->mergeTableSelection();
    }
}

void ScreenshotController::Impl::splitTableSelection() {
    if (m_ocrController != nullptr) {
        m_ocrController->splitTableSelection();
    }
}

void ScreenshotController::Impl::resetTable() {
    if (m_ocrController != nullptr) {
        m_ocrController->resetTable();
    }
}

void ScreenshotController::Impl::openDocumentFile() {
    const QPointer<ScreenshotController> lifetime(&owner);
    if (m_ocrController)
        static_cast<void>(m_ocrController->openDocumentFile([this, lifetime] {
            if (lifetime)
                detachCaptureForExport();
        }));
}

void ScreenshotController::Impl::openSpreadsheetFile() {
    const QPointer<ScreenshotController> lifetime(&owner);
    if (m_ocrController && m_ocrController->openSpreadsheetFile() && lifetime)
        detachCaptureForExport();
}

void ScreenshotController::Impl::setShowOriginalImage(bool show) {
    if (m_ocrController != nullptr) {
        m_ocrController->setShowOriginalImage(show);
    }
}

void ScreenshotController::Impl::toggleTextEditing() {
    if (m_ocrController != nullptr)
        m_ocrController->toggleTextEditing();
}

void ScreenshotController::Impl::toggleTextTranslation() {
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    if (m_ocrController == nullptr) {
        return;
    }
    if (m_ocrController->translating()) {
        m_ocrController->endTextTranslation();
    } else {
        m_ocrController->beginTextTranslation();
    }
#endif
}

void ScreenshotController::Impl::jumpToTranslationPage() {
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    const snow_shot::storage::ExtendedFeaturesSettings settings;
    if (m_ocrController == nullptr || !m_ocrController->hasTextResult() ||
        !settings.translationPageEnabled() || !settings.jumpToTranslationPage()) {
        return;
    }

    const QString text = m_ocrController->sourceTextDraft();
    cancelCaptureWithFocus(ScreenshotCaptureFocusDisposition::KeepCurrent);
    emit owner.translationPageRequested(text);
#endif
}

void ScreenshotController::Impl::resetTextEditing() {
    if (m_ocrController != nullptr) {
        m_ocrController->resetTextEditing();
    }
}

void ScreenshotController::Impl::openTextTranslationSettings() {
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    if (ensureRecognitionFeature()) {
        m_ocrController->openTranslationSettings();
    }
#endif
}

void ScreenshotController::Impl::convertTextCase(snow_shot::OcrCaseConversion conversion) {
    if (m_ocrController)
        m_ocrController->convertTextCase(conversion);
}

void ScreenshotController::Impl::applyTextFormatting(const QString& value) {
    if (m_ocrController != nullptr) {
        m_ocrController->applyTextFormatting(value);
    }
}

void ScreenshotController::Impl::applyTextTargetLanguage(const QString& language) {
    if (m_ocrController != nullptr)
        m_ocrController->applyTextTargetLanguage(language);
}

void ScreenshotController::Impl::requestTextTranslationServices() {
    if (m_ocrController != nullptr)
        m_ocrController->requestTextTranslationServices();
}

void ScreenshotController::Impl::applyTextTranslationService(const QString& service) {
    if (m_ocrController != nullptr)
        m_ocrController->applyTextTranslationService(service);
}

void ScreenshotController::Impl::applyTextPunctuation(const QString& value) {
    if (m_ocrController != nullptr) {
        m_ocrController->applyTextPunctuation(value);
    }
}

void ScreenshotController::Impl::applyTextRecognitionModel(const QString& value, bool translate) {
    const QPointer<ScreenshotController> lifetime(&owner);
    const auto activation = m_ocrActivationId;
    if (m_ocrController && m_ocrController->applyTextRecognitionModel(value, translate) &&
        lifetime && activation == m_ocrActivationId) {
        m_ocrAutoActionHandledActivationId = activation;
        m_ocrTranslateAfterRecognition = false;
    }
}

std::optional<QRect> ScreenshotController::Impl::activeScrollingViewport() const {
    if (m_scrollingCaptureController && m_scrollingCaptureController->active())
        return m_scrollingCaptureController->canvasSelection();
    return std::nullopt;
}

QRect ScreenshotController::Impl::captureBounds() const {
    if (const auto viewport = activeScrollingViewport())
        return *viewport;
    return m_selection.pixelSelection();
}

QRectF ScreenshotController::Impl::dialogSelectionBounds() const {
    if (const auto viewport = activeScrollingViewport())
        return *viewport;
    return m_selection.normalizedSelection();
}

bool ScreenshotController::Impl::stopScrollingCapture(bool restoreScreenshotPresentation) {
    cancelPendingScrollingStart(restoreScreenshotPresentation);
    // A failed stream stops itself before asking the editor to switch tools.
    const bool active = activeScrollingViewport().has_value();
    if (!active && !m_interaction.scrollingCapture())
        return false;
    if (active)
        m_scrollingCaptureController->stop(restoreScreenshotPresentation);
    if (restoreScreenshotPresentation)
        m_presentationServices->setSelectionMovementActive(false);
    if (m_overlayCoordinator) {
        if (auto* toolbar = m_overlayCoordinator->toolbar())
            toolbar->setScrollingScreenshotMode(false);
    }
    return true;
}

std::optional<quint64> ScreenshotController::Impl::beginImageExport() {
    const quint64 generation = ++m_imageExportGeneration;
    m_activeImageExports.insert(generation);
    m_imageExportCaptureEpochs.insert(generation, m_captureEpoch);
    return generation;
}

bool ScreenshotController::Impl::shouldPlayShutterSound(ShutterSoundTiming timing) const {
    const snow_shot::storage::ScreenshotSettings settings;
    return settings.shutterSoundEnabled(snow_shot::storage::ScreenshotType::Normal) &&
           settings.playShutterSoundOnExport() == (timing == ShutterSoundTiming::ExportStart);
}

void ScreenshotController::Impl::playExportShutterSound(bool userInitiated) {
    if (userInitiated && shouldPlayShutterSound(ShutterSoundTiming::ExportStart))
        m_playShutterSound();
}

bool ScreenshotController::Impl::finishImageExport(quint64 generation) {
    if (!m_activeImageExports.remove(generation)) {
        return false;
    }
    m_imageExportCaptureEpochs.remove(generation);
    return true;
}

bool ScreenshotController::Impl::hasPendingExports() const {
    // A native chooser can still publish history after its PNG export worker has finished.
    return !m_activeImageExports.isEmpty() || !m_pendingOpenWith.expired() ||
           !m_backgroundCopies.isEmpty() || !m_recognitionSaveJobs.isEmpty() ||
           m_clipboardScope.pendingCount() > 0 || static_cast<bool>(m_cancelSaveDialog);
}

bool ScreenshotController::Impl::imageExportCurrent(quint64 generation) const {
    return m_activeImageExports.contains(generation);
}

bool ScreenshotController::Impl::imageExportNotificationCurrent(quint64 generation) const {
    const auto epoch = m_imageExportCaptureEpochs.constFind(generation);
    return epoch != m_imageExportCaptureEpochs.cend() && epoch.value() == m_captureEpoch;
}

void ScreenshotController::Impl::detachCaptureForExport(ScreenshotCaptureFocusDisposition focus,
                                                        std::optional<quint64> deferredGeneration) {
    SNOW_SHOT_PIN_PERF_SCOPE("controller.detach_capture");
    SNOW_SHOT_PIN_PERF_MILESTONE("controller.detach_capture.enter");
    // Presentation may complete synchronously, even before the workflow sees this export.
    if (deferredGeneration && !imageExportCurrent(*deferredGeneration))
        deferredGeneration.reset();
    m_captureWorkflow->finishCaptureForExport(focus, deferredGeneration);
    SNOW_SHOT_PIN_PERF_MILESTONE("controller.detach_capture.exit");
}

void ScreenshotController::Impl::scheduleDeferredExportCleanup(quint64 generation) {
    SNOW_SHOT_PIN_PERF_MILESTONE("cleanup.schedule_deferred");
    const QPointer<ScreenshotController> receiver(&owner);
    QTimer::singleShot(0, &owner, [receiver, generation]() {
        if (!receiver.isNull() && receiver->m_impl != nullptr &&
            receiver->m_impl->m_captureWorkflow != nullptr) {
            SNOW_SHOT_PIN_PERF_MILESTONE("cleanup.deferred_started");
            receiver->m_impl->m_captureWorkflow->completeDeferredExportCleanup(generation);
            SNOW_SHOT_PIN_PERF_MILESTONE("cleanup.deferred_finished");
        }
    });
}

void ScreenshotController::Impl::completeScrollingResultExport(quint64 generation) {
    if (!finishImageExport(generation)) {
        return;
    }
    m_exportJob = {};
}

void ScreenshotController::Impl::restoreToolUiAfterScrollingCapture() {
    m_presentationServices->showToolbar();
    m_presentationServices->showSelectionToolbar();
}

void ScreenshotController::Impl::startScrollingScreenshot() {
    static_cast<void>(requestScrollingScreenshot(ScreenshotScrollingRecognitionMode::Vertical));
}

bool ScreenshotController::Impl::canStartScrollingScreenshot() const {
    return !m_pendingScrollingStart && !m_interaction.inactive() && !activeScrollingViewport() &&
           m_selection.hasPixelSelection() && !m_overlayInputHandler->selectionTransactionActive();
}

bool ScreenshotController::Impl::requestScrollingScreenshot(ScreenshotScrollingRecognitionMode mode,
                                                            bool fromMcp) {
    if (!canStartScrollingScreenshot() || !ensureScrollingFeature()) {
        return false;
    }

    if (!m_captureState.presentationSuppressed) {
        if (auto* toolbar = m_overlayCoordinator->ensureToolbar()) {
            toolbar->setScrollingScreenshotMode(true);
            toolbar->palette()->setScrollingRecognitionMode(mode);
            if (!toolbar->isVisible())
                m_presentationServices->showToolbar();
        }
        m_toolbarPresenter->hideSelectionToolbar();
        const snow_shot::storage::ScreenshotSettings settings;
        if (snow_shot::platform::supportsWindowCaptureExclusion() &&
            settings.captureUiInScrollingScreenshot() && !m_scrollingInterfaceAcknowledged &&
            !settings.scrollingInterfacePromptAcknowledged() &&
            m_scrollingCaptureController->initialUiOverlapsSelection(m_selection.pixelSelection(),
                                                                     mode)) {
            auto* dialogOwner = screenshotSelectionDialogOwner(m_displaySession, m_geometry,
                                                               m_selection.normalizedSelection(),
                                                               keyboardOwnerOverlay());
            if (dialogOwner && dialogOwner->isVisible()) {
                showScrollingInterfacePrompt(dialogOwner, mode, fromMcp);
                return true;
            }
        }
    }

    if (beginScrollingScreenshot(mode, false))
        return true;
    restoreScrollingStartPresentation();
    return false;
}

bool ScreenshotController::Impl::beginScrollingScreenshot(ScreenshotScrollingRecognitionMode mode,
                                                          bool presentationJustHidden) {
    if (!canStartScrollingScreenshot())
        return false;
    const auto current = deactivateRecognition();
    if (!current())
        return false;
    hideColorPicker();
    if (!current())
        return false;
    if (!m_scrollingCaptureController->start(m_selection.pixelSelection(), mode,
                                             presentationJustHidden)) {
        // A retired recognition surface can no longer be restored as the active tool.
        if (current() && isScreenshotRecognitionTool(m_interaction.activeTool()))
            m_toolCommandWorkflow->setMoveTool();
        return false;
    }
    if (!current())
        return false;
    static_cast<void>(resetCanvasEditingState());
    if (!current())
        return false;
    m_interaction.enterScrollingCapture();
    m_captureState.sessionState = ScreenshotSessionState::Editing;
    m_presentationServices->updateOverlayState();
    m_toolbarPresenter->hideSelectionToolbar();
    return true;
}

void ScreenshotController::Impl::showScrollingInterfacePrompt(
    ScreenshotOverlayWindow* dialogOwner, ScreenshotScrollingRecognitionMode mode, bool fromMcp) {
    using adqt::widgets::AdModal;
    adqt::widgets::AdModalService::Request options;
    options.closeButtonVisible = false;
    options.closeOnEscape = false;
    options.preferredWidth = 540;
    options.windowModality = Qt::ApplicationModal;
    auto* modal = snow_shot::presentation::modal_window::createConfirmation(&owner, dialogOwner,
                                                                            std::move(options));
    modal->setObjectName(QStringLiteral("screenshotScrollingInterfacePrompt"));
    modal->setClosePolicy(AdModal::ClosePolicy::Manual);
    const auto translate = [modal] {
        modal->setWindowTitle(QCoreApplication::translate(
            "ScreenshotController", "Capture UI during scrolling screenshots"));
        modal->setText(QCoreApplication::translate(
            "ScreenshotController",
            "The current selection may capture the screenshot toolbar or the scrolling screenshot "
            "thumbnail preview. Exclude these elements from the scrolling screenshot? If you’re "
            "using Remote Desktop, excluding them may make them disappear from your view and "
            "prevent you from using them"));
        modal->setAcceptText(QCoreApplication::translate("ScreenshotController", "Hide interface"));
        modal->setRejectText(
            QCoreApplication::translate("ScreenshotController", "I’m using Remote Desktop"));
    };
    translate();
    QObject::connect(&snow_shot::presentation::LanguageManager::instance(),
                     &snow_shot::presentation::LanguageManager::languageChanged, modal, translate);
    rememberKeyboardOwner(QApplication::focusWidget());
    m_pendingScrollingStart = PendingScrollingStart{modal,
                                                    keyboardOwnerOverlay(),
                                                    m_captureState.sessionId,
                                                    m_selection.changeRevision(),
                                                    m_windowShortcutManager->suspendInput(),
                                                    fromMcp};
    QObject::connect(
        modal, &AdModal::closeRequested, &owner, [this, modal](AdModal::CloseReason reason) {
            if (!m_pendingScrollingStart || m_pendingScrollingStart->modal != modal ||
                (reason != AdModal::CloseReason::OkAction &&
                 reason != AdModal::CloseReason::CancelAction)) {
                return;
            }
            const auto& pending = *m_pendingScrollingStart;
            if (pending.sessionId != m_captureState.sessionId ||
                pending.selectionRevision != m_selection.changeRevision()) {
                cancelPendingScrollingStart(true);
                return;
            }
            const bool captureInterface = reason == AdModal::CloseReason::CancelAction;
            const snow_shot::storage::ScreenshotSettings settings;
            if (settings.captureUiInScrollingScreenshot() != captureInterface &&
                !settings.setCaptureUiInScrollingScreenshot(captureInterface)) {
                m_messages->error(
                    QStringLiteral("scrolling-interface-settings"),
                    QCoreApplication::translate("ScreenshotController",
                                                "Unable to save scrolling screenshot settings"));
                return;
            }
            if (!m_pendingScrollingStart || m_pendingScrollingStart->modal != modal)
                return;
            m_scrollingInterfaceAcknowledged = true;
            if (!settings.acknowledgeScrollingInterfacePrompt())
                qWarning("Could not persist the scrolling interface prompt acknowledgment");
            // done() hides the one-shot dialog and emits closed synchronously. A native
            // fade can otherwise outlive that signal and appear in the first captured frame.
            if (auto* button = modal->acceptButton()) {
                auto* surface = button->window();
                if (!snow_shot::platform::disableWindowTransitionsForCapture(surface))
                    surface->setWindowOpacity(0.0);
            }
            modal->done(captureInterface ? AdModal::DialogCode::Rejected
                                         : AdModal::DialogCode::Accepted);
        });
    QObject::connect(
        modal, &AdModal::closed, &owner, [this, modal, mode](AdModal::CloseReason reason) {
            if (!m_pendingScrollingStart || m_pendingScrollingStart->modal != modal)
                return;
            const auto pending = *std::exchange(m_pendingScrollingStart, std::nullopt);
#ifdef Q_OS_MACOS
            if (auto* button = modal->acceptButton())
                snow_shot::platform::flushScreenshotPresentationTransactions(*button->window());
#endif
            m_windowShortcutManager->resumeInput(pending.suspension);
            if (pending.sessionId != m_captureState.sessionId || m_interaction.inactive())
                return;
            const bool chose = reason == AdModal::CloseReason::OkAction ||
                               reason == AdModal::CloseReason::CancelAction;
            if (!chose || pending.selectionRevision != m_selection.changeRevision() ||
                !beginScrollingScreenshot(mode, true))
                restoreScrollingStartPresentation();
            restoreKeyboardOwnerQueued(pending.keyboardOwner);
            emit owner.mcpCanvasChanged();
        });
    modal->open();
}

void ScreenshotController::Impl::cancelPendingScrollingStart(bool restorePresentation) {
    const auto pending = std::exchange(m_pendingScrollingStart, std::nullopt);
    if (!pending)
        return;
    if (pending->modal)
        pending->modal->reject();
    m_windowShortcutManager->resumeInput(pending->suspension);
    if (restorePresentation && pending->sessionId == m_captureState.sessionId &&
        !m_interaction.inactive()) {
        restoreScrollingStartPresentation();
        restoreKeyboardOwnerQueued(pending->keyboardOwner);
    }
    emit owner.mcpCanvasChanged();
}

void ScreenshotController::Impl::restoreScrollingStartPresentation() {
    if (m_interaction.inactive() || m_interaction.scrollingCapture())
        return;
    if (auto* toolbar = m_overlayCoordinator->toolbar()) {
        toolbar->setScrollingScreenshotMode(false);
        syncActiveTool();
    }
    m_presentationServices->showSelectionToolbar();
}

void ScreenshotController::Impl::splitScrollingScreenshot() {
    if (!activeScrollingViewport() ||
        imageAvailability() != ScreenshotImageAvailability::Interactive)
        return;
    const std::optional<quint64> exportGeneration = beginImageExport();
    if (!exportGeneration)
        return;
    const QPointer<ScreenshotController> receiver(&owner);
    const QDateTime createdUtc = QDateTime::currentDateTimeUtc();
    const auto initialDirection = m_scrollingCaptureController->recognitionMode() ==
                                          ScreenshotScrollingRecognitionMode::Vertical
                                      ? snow_shot::presentation::ImageSplitDirection::Horizontal
                                      : snow_shot::presentation::ImageSplitDirection::Vertical;
    const auto ready = [receiver, createdUtc, initialDirection,
                        generation = *exportGeneration](ScreenshotSelectionImageOutput output) {
        if (!receiver || !receiver->m_impl || !receiver->m_impl->finishImageExport(generation))
            return;
        const QSize size = output.outputSize();
        emit receiver->imageSplittingRequested(
            {std::move(output).scaledSource(), {}, createdUtc, {}, size, initialDirection});
    };
    if (requestScrollingImageOutput(
            ready, detachedExportFailure(*exportGeneration, scrollingImagePreparationError())))
        detachCaptureForExport();
    else if (finishImageExport(*exportGeneration))
        m_messages->error(QStringLiteral("scrolling-image-splitting"),
                          scrollingImagePreparationError());
}

void ScreenshotController::Impl::cancelLivePinInitialization() {
    if (auto source = std::exchange(m_livePinInitializing, {}))
        source->shutdown();
}

void ScreenshotController::Impl::pinWindowSelectionToScreen() {
    using namespace snow_shot::presentation;
    if (!ensureExportFeature() || m_captureState.sessionState != ScreenshotSessionState::Editing)
        return;
    cancelLivePinInitialization();
    const auto excludedHandles = m_overlayCoordinator->excludedHwnds(m_displaySession);
    QVector<quintptr> excluded;
    excluded.reserve(excludedHandles.size());
    for (const auto handle : excludedHandles)
        excluded.push_back(static_cast<quintptr>(handle));
    const QRect selection = captureBounds();
    const auto request = screenshotLiveWindowRequest(selection, m_displaySession, m_geometry,
                                                     excluded, liveWindowTargetAtPoint);
    if (!request || request->screen.isNull()) {
        m_messages->error(
            QStringLiteral("screenshot-pin-window"),
            QCoreApplication::translate("ScreenshotController",
                                        "No capturable window was found in the selection"));
        return;
    }
    auto source = createLiveWindowSource(request->target, request->nativeSelection);
    if (!source) {
        m_messages->error(
            QStringLiteral("screenshot-pin-window"),
            QCoreApplication::translate("ScreenshotController",
                                        "Live window display could not be initialized"));
        return;
    }
    m_livePinInitializing = source;
    const QPointer<ScreenshotController> receiver(&owner);
    const auto current = [selection = captureSelectionRevision()](const Impl& impl) {
        return impl.captureSelectionRevision() == selection &&
               impl.m_captureState.sessionState == ScreenshotSessionState::Editing;
    };
    const std::weak_ptr<LiveWindowSource> weakSource(source);
    source->initialize([receiver, weakSource, current, screen = request->screen](
                           bool initialized, const snow_shot::CaptureFailure& error) {
        const auto source = weakSource.lock();
        if (!source)
            return;
        if (!receiver || !receiver->m_impl || receiver->m_impl->m_livePinInitializing != source) {
            source->shutdown();
            return;
        }
        auto& impl = *receiver->m_impl;
        if (!current(impl)) {
            impl.cancelLivePinInitialization();
            return;
        }
        if (!initialized || screen.isNull() || source->initialDesktopRegion().isEmpty()) {
            impl.cancelLivePinInitialization();
            if (!initialized && error.silent())
                return;
            impl.m_messages->error(
                QStringLiteral("screenshot-pin-window"),
                error.detail.isEmpty()
                    ? QCoreApplication::translate("ScreenshotController",
                                                  "Live window display could not be initialized")
                    : error.detail);
            return;
        }
        const auto completed = std::make_shared<bool>(false);
        const auto complete = [receiver, source, current, completed](bool presented, QImage) {
            if (std::exchange(*completed, true))
                return;
            if (!receiver || !receiver->m_impl) {
                source->shutdown();
                return;
            }
            auto& impl = *receiver->m_impl;
            if (impl.m_livePinInitializing != source || !current(impl)) {
                if (impl.m_livePinInitializing == source)
                    impl.m_livePinInitializing.reset();
                source->shutdown();
                return;
            }
            impl.m_livePinInitializing.reset();
            if (presented) {
                impl.detachCaptureForExport();
            } else {
                source->shutdown();
                impl.m_messages->error(
                    QStringLiteral("screenshot-pin-window"),
                    QCoreApplication::translate("ScreenshotController",
                                                "Live window display could not be initialized"));
            }
        };
        const QRect nativeRegion = source->initialDesktopRegion();
        if (!impl.m_selectionExportUiServices->presentLiveWindow(source, screen, nativeRegion,
                                                                 nativeRegion.size(), complete))
            complete(false, {});
    });
}

ScreenshotExportSource::ImagePinPlacement
ScreenshotController::Impl::scrollingPinPlacement(const QRect& viewport) const {
    const auto* display = m_geometry.displayForCanvasRect(m_displaySession, viewport);
    const QSize size = m_scrollingCaptureController->trimmedSize();
    if (!display || !display->screen || size.isEmpty())
        return {};

    const qreal scale = snow_shot::presentation::kPinnedGeometryUnits ==
                                snow_shot::presentation::PinnedGeometryUnits::LogicalPixels
                            ? m_scrollingCaptureController->sourceScale()
                            : 1.;
    const QSize windowSize(std::max(1, qRound(size.width() / scale)),
                           std::max(1, qRound(size.height() / scale)));
    return {display->screen, snow_shot::presentation::fitPinnedImageOnScreen(
                                 *display->screen, windowSize,
                                 snow_shot::storage::PinToScreenSettings().autoResizeWindow())};
}

CaptureActionStart ScreenshotController::Impl::pinSelection(bool userInitiated,
                                                            ActionFeedback feedback) {
    const bool desktop = feedback == ActionFeedback::Desktop;
    const auto focus = desktop ? ScreenshotCaptureFocusDisposition::RestorePrevious
                               : ScreenshotCaptureFocusDisposition::KeepCurrent;
    if (imageAvailability() != ScreenshotImageAvailability::Interactive || !ensureExportFeature()) {
        return {};
    }
    ScreenshotImageOutputOptions output{userInitiated ? tasksFor(ExportTrigger::ScreenshotPin)
                                                      : ScreenshotExportTasks{},
                                        imageExportScale(),
                                        {},
                                        feedback};
    if (const auto viewport = activeScrollingViewport()) {
        const auto [targetScreen, fit] = scrollingPinPlacement(*viewport);
        if (!targetScreen)
            return {};
        [[maybe_unused]] const QSize sourceSize = m_scrollingCaptureController->trimmedSize();
        SNOW_SHOT_PIN_PERF_BEGIN("scrolling-selection", sourceSize.width(), sourceSize.height());
        SNOW_SHOT_PIN_PERF_MILESTONE("controller.enter");
        const QPointer<ScreenshotController> receiver(&owner);
        const bool historyEligible = !isScreenshotRecognitionTool(m_interaction.activeTool());
        const bool shouldSnapshotHistory =
            historyEligible && m_historyService != nullptr && resetCanvasEditingState();
        auto historyCandidate = std::make_shared<std::optional<ScreenshotHistoryEntry>>();
        if (shouldSnapshotHistory && !prepareHistoryCandidate(historyCandidate.get())) {
            return {};
        }
        const std::optional<quint64> exportGeneration = beginImageExport();
        if (!exportGeneration.has_value()) {
            SNOW_SHOT_PIN_PERF_FINISH(false);
            return {};
        }
        SNOW_SHOT_PIN_PERF_MILESTONE("controller.export_scheduled");
        if (!fit.valid || targetScreen == nullptr || m_selectionExportUiServices == nullptr) {
            SNOW_SHOT_PIN_PERF_FINISH(false);
            if (!desktop && imageExportNotificationCurrent(*exportGeneration)) {
                m_messages->error(
                    QString::fromLatin1(kCopyMessageKey),
                    QCoreApplication::translate("ScreenshotController",
                                                "The scrolling screenshot could not be pinned"));
            }
            completeScrollingResultExport(*exportGeneration);
            return {};
        }
        const bool scheduled = m_scrollingCaptureController->requestTrimmedSnapshot(
            [receiver, targetScreen, fit, historyCandidate, output,
             generation = *exportGeneration](ScreenshotScrollingSnapshot snapshot) mutable {
                if (receiver.isNull() || receiver->m_impl == nullptr ||
                    !receiver->m_impl->imageExportCurrent(generation)) {
                    return;
                }
                if (!snapshot.isValid() || targetScreen == nullptr) {
                    SNOW_SHOT_PIN_PERF_FINISH(false);
                    auto error = scrollingImagePreparationError();
                    if (output.feedback == ActionFeedback::Desktop)
                        receiver->m_impl->showDesktopActionResult(
                            CaptureAction::Pin, {ActionOutcome::Failed, std::move(error)});
                    else if (receiver->m_impl->imageExportNotificationCurrent(generation))
                        receiver->m_impl->m_messages->error(QString::fromLatin1(kCopyMessageKey),
                                                            error);
                    receiver->m_impl->completeScrollingResultExport(generation);
                    receiver->m_impl->scheduleDeferredExportCleanup(generation);
                    return;
                }
                SNOW_SHOT_PIN_PERF_MILESTONE("controller.snapshot_ready");
                auto artifact = std::make_shared<ScreenshotExportArtifact>(
                    ScreenshotExportSource::fromScrollingSnapshot(std::move(snapshot)));
                const bool presented =
                    receiver->m_impl->m_selectionExportUiServices != nullptr &&
                    receiver->m_impl->m_selectionExportUiServices->presentPinnedImageArtifact(
                        artifact, targetScreen, fit.nativeGeometry, fit.initialWindowSize,
                        [receiver, artifact, historyCandidate, generation, output](bool success,
                                                                                   QImage) mutable {
                            SNOW_SHOT_PIN_PERF_MILESTONE("controller.presentation_complete");
                            SNOW_SHOT_PIN_PERF_FINISH(success);
                            if (receiver.isNull() || receiver->m_impl == nullptr ||
                                !receiver->m_impl->imageExportCurrent(generation)) {
                                return;
                            }
                            if (output.feedback == ActionFeedback::Desktop)
                                receiver->m_impl->showDesktopActionResult(
                                    CaptureAction::Pin,
                                    {success ? ActionOutcome::Succeeded : ActionOutcome::Failed});
                            else if (!success &&
                                     receiver->m_impl->imageExportNotificationCurrent(generation)) {
                                receiver->m_impl->m_messages->error(
                                    QString::fromLatin1(kCopyMessageKey),
                                    QCoreApplication::translate(
                                        "ScreenshotController",
                                        "The scrolling screenshot could not be pinned"));
                            }
                            receiver->m_impl->completePinExport(success, generation, artifact,
                                                                std::move(historyCandidate),
                                                                std::move(output), true);
                        });
                SNOW_SHOT_PIN_PERF_MILESTONE("controller.presented");
                if (!presented) {
                    artifact->cancel();
                    SNOW_SHOT_PIN_PERF_FINISH(false);
                    if (output.feedback == ActionFeedback::Desktop)
                        receiver->m_impl->showDesktopActionResult(CaptureAction::Pin,
                                                                  {ActionOutcome::Failed});
                    else if (receiver->m_impl->imageExportNotificationCurrent(generation)) {
                        receiver->m_impl->m_messages->error(
                            QString::fromLatin1(kCopyMessageKey),
                            QCoreApplication::translate(
                                "ScreenshotController",
                                "The scrolling screenshot could not be pinned"));
                    }
                    receiver->m_impl->completeScrollingResultExport(generation);
                    receiver->m_impl->scheduleDeferredExportCleanup(generation);
                }
            });
        if (!scheduled) {
            SNOW_SHOT_PIN_PERF_FINISH(false);
            auto error = scrollingImagePreparationError();
            if (!desktop)
                m_messages->error(QString::fromLatin1(kCopyMessageKey), error);
            completeScrollingResultExport(*exportGeneration);
            return {CaptureActionStart::Rejected, std::move(error)};
        }
        SNOW_SHOT_PIN_PERF_MILESTONE("controller.snapshot_requested");
        playExportShutterSound(userInitiated);
        detachCaptureForExport(focus, *exportGeneration);
        return {CaptureActionStart::Started};
    }
    [[maybe_unused]] const QRect perfSelection = m_selection.pixelSelection();
    SNOW_SHOT_PIN_PERF_BEGIN("normal-selection", perfSelection.width(), perfSelection.height());
    SNOW_SHOT_PIN_PERF_MILESTONE("controller.enter");
    SNOW_SHOT_PIN_PERF_SCOPE("controller.pin_selection");
    const bool keepEditable =
        snow_shot::storage::ScreenshotSettings().keepAnnotationsEditableAfterPinningToScreen();
    const ScreenshotLayoutCompaction compaction =
        keepEditable ? ScreenshotLayoutCompaction{} : m_selection.exportLayoutCompaction();
    const bool historyEligible = !isScreenshotRecognitionTool(m_interaction.activeTool());
    // Recognition sees the entire rectangle. Never carry text from excluded pixels
    // into the pin, even when the user switched back to Move before pinning.
    const ScreenshotRecognitionResults recognitionResults =
        m_ocrController && m_selection.cornerRadius() == 0 && m_selection.rectangular()
            ? m_ocrController->recognitionResultsSnapshot()
            : ScreenshotRecognitionResults{};
    const bool recognitionVisible =
        m_ocrController && recognitionResults.text.has_value() && m_ocrController->active() &&
        m_ocrController->mode() == ScreenshotOcrController::Mode::Text &&
        !m_ocrController->editing();
    const bool translationVisible = recognitionVisible && m_ocrController->translating();
    deactivateRecognition();
    SNOW_SHOT_PIN_PERF_MILESTONE("controller.ocr_deactivated");
    const std::optional<quint64> exportGeneration = beginImageExport();
    if (!exportGeneration.has_value()) {
        SNOW_SHOT_PIN_PERF_FINISH(false);
        return {};
    }
    const bool editingReady = (keepEditable || (historyEligible && m_historyService != nullptr)) &&
                              resetCanvasEditingState();
    if (keepEditable && !editingReady) {
        SNOW_SHOT_PIN_PERF_FINISH(false);
        static_cast<void>(finishImageExport(*exportGeneration));
        return {};
    }
    const bool shouldSnapshotHistory =
        historyEligible && m_historyService != nullptr && editingReady;
    auto historyCandidate = std::make_shared<std::optional<ScreenshotHistoryEntry>>();
    if (shouldSnapshotHistory && !prepareHistoryCandidate(historyCandidate.get())) {
        static_cast<void>(finishImageExport(*exportGeneration));
        if (!desktop)
            m_captureWorkflow->cancelCapture(ScreenshotCaptureFocusDisposition::KeepCurrent);
        return {};
    }

    const ScreenshotResultStyle style = m_selection.resultStyle();
    std::optional<ScreenshotPinnedSelectionRequest> request =
        keepEditable
            ? m_exportService->prepareEditablePinnedSelection(m_selection.pixelSelection(), style)
            : m_exportService->preparePinnedSelection(m_selection.pixelSelection(), style,
                                                      compaction);
    if (!request.has_value()) {
        SNOW_SHOT_PIN_PERF_FINISH(false);
        static_cast<void>(finishImageExport(*exportGeneration));
        if (!desktop)
            m_captureWorkflow->cancelCapture(ScreenshotCaptureFocusDisposition::KeepCurrent);
        return {CaptureActionStart::Rejected,
                QCoreApplication::translate("ScreenshotOcrController",
                                            "Unable to read the selected screenshot")};
    }
    request->recognitionResults = recognitionResults;
    request->recognitionVisible = recognitionVisible;
    request->translationVisible = translationVisible;
    ScreenshotPinnedSelectionResultHandle resultHandle;
    const bool renderScheduled = m_exportService->schedulePinnedSelection(
        *request, &owner,
        [&resultHandle, &request](ScreenshotPinnedSelectionRequest prepared,
                                  ScreenshotPinnedSelectionResultHandle result) {
            request = std::move(prepared);
            resultHandle = std::move(result);
        });
    if (!renderScheduled || !resultHandle.isValid()) {
        SNOW_SHOT_PIN_PERF_FINISH(false);
        static_cast<void>(finishImageExport(*exportGeneration));
        qWarning("Failed to schedule screenshot pin rendering");
        if (!desktop)
            m_captureWorkflow->cancelCapture(ScreenshotCaptureFocusDisposition::KeepCurrent);
        return {};
    }

    // Editable pins retain the original canvas even with compaction enabled in the toolbar.
    if (*historyCandidate)
        historyCandidate->value().resultLayout.compaction = request->layoutCompaction;
    playExportShutterSound(userInitiated);
    auto artifact =
        std::make_shared<ScreenshotExportArtifact>(ScreenshotExportSource::fromImageLoader(
            [resultHandle](QObject* receiver, std::function<void(QImage)> callback) {
                return subscribePinnedImage(resultHandle, receiver, std::move(callback));
            },
            output.tasks.selected.testFlag(ExportTask::CopyImage)
                ? m_exportService->prepareClipboardPlacement(m_selection.pixelSelection(), style,
                                                             compaction)
                : std::nullopt,
            screenshotSelectionClipboardAppearance(screenshotSelectionBorderAppearance(*request))));
    const QPointer<ScreenshotController> receiver(&owner);
    std::function<void(bool)> firstFrame;
    if (desktop) {
        firstFrame = [receiver](bool success) {
            if (receiver)
                receiver->m_impl->showDesktopActionResult(
                    CaptureAction::Pin,
                    {success ? ActionOutcome::Succeeded : ActionOutcome::Failed});
        };
    }
    const bool presented = m_selectionExportUiServices->presentPinnedArtifact(
        *request, artifact,
        [receiver, historyCandidate, output, generation = *exportGeneration](
            bool success, std::shared_ptr<ScreenshotExportArtifact> pinnedArtifact) mutable {
            SNOW_SHOT_PIN_PERF_SCOPE("controller.pin_result_callback");
            SNOW_SHOT_PIN_PERF_FINISH(success);
            if (receiver.isNull() || receiver->m_impl == nullptr ||
                !receiver->m_impl->imageExportCurrent(generation)) {
                return;
            }
            if (!success) {
                qWarning("Screenshot pin export failed");
            }
            receiver->m_impl->completePinExport(success, generation, std::move(pinnedArtifact),
                                                std::move(historyCandidate), std::move(output),
                                                false);
        },
        std::move(firstFrame));
    if (!presented) {
        artifact->cancel();
        resultHandle.cancel();
        SNOW_SHOT_PIN_PERF_FINISH(false);
        static_cast<void>(finishImageExport(*exportGeneration));
        qWarning("Failed to present screenshot pin export");
        if (!desktop)
            m_captureWorkflow->cancelCapture(ScreenshotCaptureFocusDisposition::KeepCurrent);
        return {CaptureActionStart::Rejected,
                QCoreApplication::translate("ScreenshotController",
                                            "The pin window could not be opened")};
    }
    SNOW_SHOT_PIN_PERF_MILESTONE("controller.export_scheduled");
    detachCaptureForExport(focus, *exportGeneration);
    return {CaptureActionStart::Started};
}

void ScreenshotController::Impl::completePinExport(
    bool success, quint64 generation, std::shared_ptr<ScreenshotExportArtifact> artifact,
    std::shared_ptr<std::optional<ScreenshotHistoryEntry>> historyCandidate,
    ScreenshotImageOutputOptions output, bool scrolling) {
    if (!imageExportCurrent(generation))
        return;
    if (success && output.tasks.selected) {
        auto exported = output.imageScale == 1.0
                            ? artifact
                            : std::make_shared<ScreenshotExportArtifact>(
                                  ScreenshotExportSource::fromArtifact(artifact).withOutputScale(
                                      output.imageScale));
        const QPointer<ScreenshotController> receiver(&owner);
        output.tasks.run(receiver, std::move(exported));
        if (!receiver)
            return;
    }
    if (scrolling)
        completeScrollingResultExport(generation);
    else
        static_cast<void>(finishImageExport(generation));
    if (success) {
        // Subscribe history after copying so clipboard preparation can join PNG encoding.
        // Record the successful pin even if the optional clipboard operation fails later.
        publishHistoryResult(std::move(historyCandidate),
                             snow_shot::storage::CaptureHistorySource::PinnedToScreen,
                             std::move(artifact));
    }
    scheduleDeferredExportCleanup(generation);
}

void ScreenshotController::Impl::beginScrollingSelectionMove(
    ScreenshotScrollingRecognitionMode axis, QPointF position) {
    if (m_scrollingCaptureController &&
        m_scrollingCaptureController->beginSelectionMove(
            axis, m_geometry.canvasPositionForLogicalPoint(m_displaySession, position))) {
        const auto* toolbar = m_overlayCoordinator->toolbar();
        m_scrollingDragToolbarId = toolbar ? toolbar->internalWinId() : 0;
        m_scrollingToolbarMoved = false;
        m_presentationServices->setSelectionMovementActive(true);
    }
}

void ScreenshotController::Impl::updateScrollingSelectionMove(QPointF position) {
    if (!m_scrollingCaptureController || !m_scrollingCaptureController->movingSelection())
        return;
    if (m_scrollingCaptureController->updateSelectionMove(
            m_geometry.canvasPositionForLogicalPoint(m_displaySession, position)))
        m_scrollingToolbarMoved = true;
}

void ScreenshotController::Impl::placeScrollingToolbar(WId previousId) {
    const QPointer<ScreenshotToolbarWindow> toolbar(m_overlayCoordinator->toolbar());
    const auto* previousOwner = toolbar ? toolbar->parentWidget() : nullptr;
    m_presentationServices->moveToolbarForScrollingSelection();
    if (toolbar &&
        (toolbar->internalWinId() != previousId || toolbar->parentWidget() != previousOwner))
        m_scrollingCaptureController->refreshToolbarExclusion();
}

void ScreenshotController::Impl::endScrollingSelectionMove() {
    const bool toolbarMoved = std::exchange(m_scrollingToolbarMoved, false);
    m_presentationServices->setSelectionMovementActive(false);
    if (!m_scrollingCaptureController || !m_scrollingCaptureController->movingSelection())
        return;
    if (toolbarMoved)
        placeScrollingToolbar(m_scrollingDragToolbarId);
    m_scrollingCaptureController->endSelectionMove();
    m_presentationServices->updateOverlayState();
}

void ScreenshotController::Impl::setScrollingScreenshotAutoScrollReversed(bool reversed) {
    if (m_scrollingCaptureController) {
        m_scrollingCaptureController->setAutoScrollReversed(reversed);
    }
}

void ScreenshotController::Impl::setScrollingScreenshotAutoScrollIntervalMs(int milliseconds) {
    if (m_scrollingCaptureController != nullptr) {
        m_scrollingCaptureController->setAutoScrollIntervalMs(milliseconds);
    }
}

void ScreenshotController::Impl::setScrollingScreenshotAutoScroll(bool enabled) {
    if (enabled && !snow_shot::platform::screenshotScrollPermission()) {
        emit owner.accessibilityPermissionRequested();
        return;
    }
    if (m_scrollingCaptureController != nullptr) {
        m_scrollingCaptureController->setAutoScroll(enabled);
    }
}

void ScreenshotController::Impl::setScrollingScreenshotRecognitionMode(
    ScreenshotScrollingRecognitionMode mode) {
    if (m_scrollingCaptureController == nullptr || !m_scrollingCaptureController->active()) {
        return;
    }
    static_cast<void>(m_scrollingCaptureController->setRecognitionMode(mode));
}

bool ScreenshotController::Impl::clipboardPinPending() const {
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    if (m_clipboardFormulaRenderer.active())
        return true;
#endif
    return m_clipboardPinJob.isValid() || !m_clipboardPin.expired();
}

void ScreenshotController::Impl::cancelContentPin() {
    ++m_clipboardPinGeneration;
    if (auto pin = m_clipboardPin.lock())
        pin->cancel();
    m_clipboardPin.reset();
    m_filePinBatch.cancel();
    m_clipboardPinArtifact.reset();
    m_clipboardPinJob.cancel();
    m_clipboardPinJob = {};
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    m_clipboardFormulaRenderer.cancel();
#endif
}

void ScreenshotController::Impl::cancelHistoryPins() {
    ++m_historyPinEpoch;
    m_historyPinQueue.cancel();
}

void ScreenshotController::Impl::pinHistoryRecord(const QString& recordId) {
    const auto reportUnavailable = [this]() {
        if (m_messages == nullptr) {
            return;
        }
        m_messages->error(QString::fromLatin1(kPinHistoryMessageKey),
                          QCoreApplication::translate("ScreenshotController",
                                                      "This screenshot cannot be pinned"));
    };
    const auto reportFailed = [this]() {
        if (m_messages == nullptr) {
            return;
        }
        m_messages->error(QString::fromLatin1(kPinHistoryMessageKey),
                          QCoreApplication::translate("ScreenshotController",
                                                      "The screenshot could not be pinned"));
    };
    if (recordId.isEmpty()) {
        return;
    }
    if (!ensureExportFeature()) {
        reportFailed();
        return;
    }

    auto& applicationStorage = snow_shot::storage::ApplicationStorage::instance();
    if (!applicationStorage.isInitialized()) {
        qWarning("Screenshot history pin failed: storage is unavailable");
        reportUnavailable();
        return;
    }
    const QVector<snow_shot::storage::CaptureHistoryRecord> records =
        applicationStorage.captureHistory().records();
    const auto iterator =
        std::find_if(records.cbegin(), records.cend(),
                     [&recordId](const snow_shot::storage::CaptureHistoryRecord& record) {
                         return record.id == recordId;
                     });
    if (iterator == records.cend() || !iterator->result.has_value()) {
        qWarning("Screenshot history pin failed: record %s has no image", qPrintable(recordId));
        reportUnavailable();
        return;
    }

    const snow_shot::storage::CaptureHistoryRecord record = *iterator;
    QScreen* cursorScreen = QGuiApplication::screenAt(QCursor::pos());
    if (cursorScreen == nullptr) {
        cursorScreen = QGuiApplication::primaryScreen();
    }
    const auto selectionPlacement = snow_shot::presentation::historySelectionPinPlacement(record);
    const bool selectionPinned = selectionPlacement.isPrepared();
    QScreen* screen = selectionPinned ? selectionPlacement.screen.data() : cursorScreen;
    if (screen == nullptr) {
        qWarning("Screenshot history pin failed: no screen is available");
        reportUnavailable();
        return;
    }
    if (m_selectionExportUiServices != nullptr) {
        m_selectionExportUiServices->prewarmPinnedWindow(screen);
    }

    const bool autoResizeWindow = snow_shot::storage::PinToScreenSettings().autoResizeWindow();
    const QPointer<ScreenshotController> receiver(&owner);
    const QPointer<QScreen> guardedScreen(cursorScreen);
    const quint64 epoch = m_historyPinEpoch;
    // loadResultImage reads the encoded PNG and decodes into packed RGBA8/BGRA8. Account for
    // that input, the output and two output-sized scratch surfaces plus codec headroom, as in
    // the image library's decode estimate. This covers preparation, not the consumer's pin.
    const auto& resultRecord = *record.result;
    const qint64 pixels = qint64(resultRecord.imageSize.width()) * resultRecord.imageSize.height();
    constexpr qint64 headroom = 8 * 1024 * 1024;
    constexpr qint64 bytesPerPixel = 3 * 4;
    qint64 workingBytes = std::numeric_limits<qint64>::max();
    if (!resultRecord.imageSize.isEmpty() && resultRecord.encodedBytes >= 0 &&
        resultRecord.encodedBytes <= workingBytes - headroom &&
        pixels <= (workingBytes - headroom - resultRecord.encodedBytes) / bytesPerPixel)
        workingBytes = resultRecord.encodedBytes + pixels * bytesPerPixel + headroom;
    // Unknown/overflowing metadata remains admissible through the existing oversized-alone
    // rule, instead of silently bypassing byte admission or changing legacy read failures.
    const bool queued = m_historyPinQueue.enqueue(
        ScreenshotExportCoordinator::Priority::Foreground,
        [record](const ScreenshotExportCancellation& cancellation) {
            if (cancellation.isCancellationRequested()) {
                return ScreenshotExportTaskResult::failure(
                    ScreenshotExportFailureStage::Cancelled,
                    QStringLiteral("The screenshot pin was cancelled"));
            }
            auto& storage = snow_shot::storage::ApplicationStorage::instance();
            if (!storage.isInitialized()) {
                return ScreenshotExportTaskResult::failure(
                    ScreenshotExportFailureStage::Source,
                    QStringLiteral("Screenshot history is unavailable"));
            }
            std::optional<QImage> image = storage.captureHistory().loadResultImage(record);
            if (!image.has_value() || image->isNull()) {
                return ScreenshotExportTaskResult::failure(
                    ScreenshotExportFailureStage::Source,
                    QStringLiteral("The screenshot history image could not be read"));
            }
            ScreenshotExportTaskResult loaded;
            loaded.image = std::move(*image);
            return loaded;
        },
        [receiver, guardedScreen, autoResizeWindow, epoch,
         record](ScreenshotExportTaskResult result) {
            if (receiver.isNull() || receiver->m_impl == nullptr) {
                return;
            }
            auto& impl = *receiver->m_impl;
            if (epoch != impl.m_historyPinEpoch ||
                result.failureStage == ScreenshotExportFailureStage::Cancelled) {
                return;
            }
            // The desktop may have changed while the result image was being decoded.
            const auto selectionPlacement =
                snow_shot::presentation::historySelectionPinPlacement(record);
            const bool canPlaceSelection = selectionPlacement.isPrepared();
            QScreen* fallbackScreen = guardedScreen.data();
            if (fallbackScreen == nullptr) {
                fallbackScreen = QGuiApplication::primaryScreen();
            }
            if (!result.succeeded() || result.image.isNull() ||
                impl.m_selectionExportUiServices == nullptr ||
                (!canPlaceSelection && fallbackScreen == nullptr)) {
                qWarning("Screenshot history pin failed: %s", qPrintable(result.error));
                if (impl.m_messages != nullptr) {
                    impl.m_messages->error(
                        QString::fromLatin1(kPinHistoryMessageKey),
                        QCoreApplication::translate("ScreenshotController",
                                                    "The screenshot could not be pinned"));
                }
                return;
            }

            auto completion = [receiver, epoch](bool success, QImage) {
                if (success || receiver.isNull() || receiver->m_impl == nullptr ||
                    epoch != receiver->m_impl->m_historyPinEpoch ||
                    receiver->m_impl->m_messages == nullptr) {
                    return;
                }
                receiver->m_impl->m_messages->error(
                    QString::fromLatin1(kPinHistoryMessageKey),
                    QCoreApplication::translate("ScreenshotController",
                                                "The screenshot could not be pinned"));
            };
            bool presented = false;
            if (canPlaceSelection) {
                presented = impl.m_selectionExportUiServices->presentCompositedSelectionImage(
                    result.image, selectionPlacement, std::move(completion));
            } else {
                const auto appearance =
                    snow_shot::presentation::historySelectionBorderAppearance(record);
                const std::optional<bool> checkerboardEnabled =
                    record.contentKind != snow_shot::storage::CaptureHistoryContentKind::Image
                        ? std::optional<bool>(screenshotSelectionNeedsCheckerboard(appearance))
                        : std::nullopt;
                const auto fit = snow_shot::presentation::fitPinnedImageOnScreen(
                    *fallbackScreen,
                    snow_shot::presentation::pinnedImageWindowSize(
                        result.image, fallbackScreen->devicePixelRatio()),
                    autoResizeWindow);
                presented =
                    fit.valid &&
                    impl.m_selectionExportUiServices->presentPinnedImage(
                        result.image, fallbackScreen, fit.nativeGeometry, fit.initialWindowSize, {},
                        {}, 1.0, {}, {}, std::move(completion), appearance, checkerboardEnabled,
                        snow_shot::storage::PinnedWindowCreationSource::ScreenshotHistory);
            }
            if (!presented) {
                qWarning("Screenshot history pin could not be presented");
                if (impl.m_messages != nullptr) {
                    impl.m_messages->error(
                        QString::fromLatin1(kPinHistoryMessageKey),
                        QCoreApplication::translate("ScreenshotController",
                                                    "The screenshot could not be pinned"));
                }
            }
        },
        workingBytes);
    if (!queued) {
        qWarning("Screenshot history pin failed: the export queue is unavailable");
        reportFailed();
        return;
    }
}

ScreenshotFilePinBatch::Present ScreenshotController::Impl::filePinPresenter(
    QScreen* screen, snow_shot::storage::PinnedWindowCreationSource source,
    ScreenshotFilePinBatch::DuplicateFilter filter, bool initialAnnotationMode,
    ScreenshotSelectionExportUiServices::PinnedCompletion completion) {
    const QPointer<ScreenshotController> receiver(&owner);
    const QPointer<QScreen> guardedScreen(screen);
    const bool autoResizeWindow = snow_shot::storage::PinToScreenSettings().autoResizeWindow();
    return [receiver, guardedScreen, autoResizeWindow, source, initialAnnotationMode,
            filter = std::move(filter),
            completion = std::move(completion)](ScreenshotClipboardContent decoded) {
        if (!receiver || !receiver->m_impl || !guardedScreen ||
            !receiver->m_impl->m_selectionExportUiServices) {
            return false;
        }
        if (filter.consume && filter.consume(decoded.sourceIdentity))
            return true;
        return receiver->m_impl->m_selectionExportUiServices->presentDecodedContentOnScreen(
            std::move(decoded), guardedScreen, autoResizeWindow, source, initialAnnotationMode,
            completion);
    };
}

ScreenshotFilePinBatch::DuplicateFilter
ScreenshotController::Impl::filePinDuplicateFilter(const QString& action) {
    ScreenshotFilePinBatch::DuplicateFilter filter;
    if (!m_selectionExportUiServices || action == QStringLiteral("repeat_action"))
        return filter;
    filter.identities = m_selectionExportUiServices->duplicateSourceKeys();
    const QPointer<ScreenshotController> receiver(&owner);
    const auto restored = std::make_shared<bool>(false);
    filter.consume = [receiver, action, restored](const auto& identity) {
        return receiver && receiver->m_impl->m_selectionExportUiServices &&
               receiver->m_impl->m_selectionExportUiServices->handleDuplicatePin(identity, action,
                                                                                 *restored);
    };
    return filter;
}

void ScreenshotController::Impl::pinSelectedFilesToScreen(
    snow_shot::platform::SelectedFileTarget target) {
    cancelContentPin();
    QScreen* screen = QGuiApplication::screenAt(QCursor::pos());
    if (screen == nullptr) {
        screen = QGuiApplication::primaryScreen();
    }
    const auto backend = snow_shot::platform::createSelectedFileBackend();
    if (screen == nullptr || !ensureExportFeature()) {
        return;
    }
    const auto failure = [this](snow_shot::platform::SelectedFileError error) {
        using Error = snow_shot::platform::SelectedFileError;
        QString message;
        switch (error) {
        case Error::None:
            return;
        case Error::PermissionDenied:
            message = owner.tr("Allow Snow Shot to access Finder in System Settings > Privacy & "
                               "Security > Automation, then try again");
            break;
        case Error::Timeout:
            message =
                owner.tr("Finder took too long to return the selected files. Please try again");
            break;
        case Error::Unavailable:
            message = owner.tr("Finder is unavailable. Open Finder and try again");
            break;
        case Error::QueryFailed:
            message = owner.tr("Could not read the selected files from Finder. Please try again");
            break;
        }
        emit owner.selectedFilePinFailed(message);
    };
    if (!backend->isValidTarget(target)) {
#ifdef Q_OS_MACOS
        failure(snow_shot::platform::SelectedFileError::Unavailable);
#endif
        return;
    }
    auto filter =
        filePinDuplicateFilter(snow_shot::storage::PinToScreenSettings().duplicateContentAction());
    m_filePinBatch.startSelection(
        backend, target,
        filePinPresenter(screen, snow_shot::storage::PinnedWindowCreationSource::SelectedFiles,
                         filter),
        failure, filter);
    if (m_selectionExportUiServices != nullptr) {
        // Built after submitting so shell construction overlaps the batch's
        // worker-side snapshot and first decode instead of delaying the first
        // pin.
        m_selectionExportUiServices->prewarmPinnedWindow(screen);
    }
}

ScreenshotController::Impl::ClipboardPin
ScreenshotController::Impl::beginClipboardPin(QScreen* screen,
                                              snow_shot::storage::PinnedSourceIdentity identity) {
    auto pin = std::make_shared<ScreenshotClipboardPin>();
    pin->screen = screen;
    pin->target.sourceIdentity = std::move(identity);
    pin->group = m_groupManager ? m_groupManager->activeGroupId() : QStringLiteral("default");
    pin->autoResizeWindow = snow_shot::storage::PinToScreenSettings().autoResizeWindow();
    m_clipboardPin = pin;
    return pin;
}

ScreenshotController::Impl::ClipboardPresenter
ScreenshotController::Impl::clipboardPresenter(const ClipboardPin& pin) {
    return [receiver = QPointer(&owner), pin, generation = m_clipboardPinGeneration](
               std::optional<ScreenshotClipboardContent> ready) {
        if (!receiver || !receiver->m_impl || pin->cancelled() ||
            generation != receiver->m_impl->m_clipboardPinGeneration)
            return;
        auto& impl = *receiver->m_impl;
        const auto keepAlive = std::move(impl.m_clipboardPinArtifact);
        impl.m_clipboardPin.reset();
        if (!ready) {
            SNOW_SHOT_PIN_PERF_FINISH(false);
            pin->cancel();
            impl.m_messages->error(
                QString::fromLatin1(kPinClipboardMessageKey),
                QCoreApplication::translate("ScreenshotController",
                                            "The clipboard content could not be pinned"));
            return;
        }
        ScreenshotClipboardContent decoded = std::move(*ready);
        QScreen* fallback = pin->screen ? pin->screen.data() : QGuiApplication::primaryScreen();
        const qreal rasterScale = decoded.isFormattedText()
                                      ? decoded.formattedTextDevicePixelRatio
                                      : (fallback ? fallback->devicePixelRatio() : 1.0);
        const auto pinGeometry = screenshotClipboardPinGeometry(
            decoded.placement, decoded.image.size(),
            snow_shot::presentation::pinnedImageWindowSize(decoded.image, rasterScale), fallback,
            pin->autoResizeWindow);
        const auto fit = pinGeometry.fit;
        SNOW_SHOT_PIN_PERF_MILESTONE("clipboard.fit_computed");
        auto* services = impl.m_selectionExportUiServices.get();
        const auto complete = [receiver, generation, sourceIdentity = pin->target.sourceIdentity,
                               pendingPinId = pin->target.reservationId,
                               shake = pin->shake](bool success, QImage) {
            if (success && receiver && generation == receiver->m_impl->m_clipboardPinGeneration &&
                shake) {
                auto& ui = *receiver->m_impl->m_selectionExportUiServices;
                if (pendingPinId.isEmpty()) {
                    bool restored = false;
                    ui.handleDuplicatePin(sourceIdentity, QStringLiteral("shake_window"), restored);
                } else if (auto* window = ui.findDuplicatePin(sourceIdentity);
                           window && window->persistenceId() == pendingPinId) {
                    window->shakeForAttention();
                }
            }
            SNOW_SHOT_PIN_PERF_MILESTONE("controller.presentation_complete");
            SNOW_SHOT_PIN_PERF_FINISH(success);
        };
        if (!services || !services->presentDecodedContent(
                             std::move(decoded), pinGeometry.screen, fit,
                             snow_shot::storage::PinnedWindowCreationSource::Clipboard, complete,
                             pin->target, keepAlive)) {
            pin->cancel();
            SNOW_SHOT_PIN_PERF_FINISH(false);
            receiver->m_impl->m_messages->error(
                QString::fromLatin1(kPinClipboardMessageKey),
                QCoreApplication::translate("ScreenshotController",
                                            "The clipboard pin could not be presented"));
        } else {
            pin->transferReservation();
        }
    };
}

void ScreenshotController::Impl::pinCopiedArtifact(ScreenshotExportTasks::Artifact artifact,
                                                   const ClipboardPin& pin) {
    if (m_shuttingDown || pin->cancelled() || !artifact)
        return;
    // Keep the published pixels and their PNG cache available to pin persistence. Cancelling
    // the shortcut never cancels the artifact used by history and other export consumers.
    m_clipboardPinArtifact = artifact;
    auto present = clipboardPresenter(pin);
    const auto ready =
        [present, placement = artifact->clipboardPlacement()](ScreenshotExportImageResult result) {
            if (!result.succeeded())
                return present(std::nullopt);
            ScreenshotClipboardContent content;
            content.image = std::move(result.image);
            content.placement = placement;
            content.appearance = std::move(result.appearance);
            present(std::move(content));
        };
    if (!artifact->requestImage(&owner, ready))
        present(std::nullopt);
}

void ScreenshotController::Impl::pinClipboardContentToScreen() {
    // The overlay can close before rendering or clipboard retries finish. Do not act on the
    // previous clipboard identity, even for duplicate detection, while that copy owns the write.
    const QPointer<QScreen> target(QGuiApplication::screenAt(QCursor::pos()));
    if (const auto copy = m_copies->pending()) {
        if (copy->pinRequested() || !ensureExportFeature())
            return;
        cancelContentPin();
        const auto pin = beginClipboardPin(target);
        pin->present = [receiver = QPointer(&owner), weak = std::weak_ptr(pin)](auto artifact) {
            if (auto request = weak.lock(); request && receiver && receiver->m_impl)
                receiver->m_impl->pinCopiedArtifact(std::move(artifact), request);
        };
        copy->requestPin(pin);
        m_selectionExportUiServices->reservePendingImagePin(*pin);
        return;
    }
    const auto sourceIdentity = m_copies->clipboardIdentity();
    const QString action = snow_shot::storage::PinToScreenSettings().duplicateContentAction();
    bool restored = false;
    if (m_selectionExportUiServices &&
        m_selectionExportUiServices->handleDuplicatePin(sourceIdentity, action, restored))
        return;
    const QString group =
        m_groupManager ? m_groupManager->activeGroupId() : QStringLiteral("default");
    if (auto pin = m_clipboardPin.lock();
        pin && pin->pending() && action != QStringLiteral("repeat_action") &&
        pin->target.sourceIdentity == sourceIdentity && pin->group == group) {
        if (action == QStringLiteral("restore_last_closed_window"))
            m_selectionExportUiServices->restoreLastClosedWindow();
        else if (action == QStringLiteral("shake_window"))
            pin->shake = true;
        return;
    }
    cancelContentPin();
    QStringList paths;
    std::optional<ScreenshotClipboardPlacement> filePlacement;
    std::optional<ScreenshotClipboardAppearance> fileAppearance;
    for (int attempt = 0; attempt < 2; ++attempt) {
        const auto revision = screenshotClipboardRevision();
        const auto* mime = QApplication::clipboard()->mimeData();
        paths = ScreenshotClipboardContentReader::filePathsForImport(mime);
        filePlacement = snapshotScreenshotClipboardPlacement(QApplication::clipboard());
        fileAppearance = snapshotScreenshotClipboardAppearance(QApplication::clipboard());
        if (revision == screenshotClipboardRevision())
            break;
        paths.clear();
        filePlacement.reset();
        fileAppearance.reset();
    }
    if (!ensureExportFeature()) {
        return;
    }
    QScreen* screen = target ? target.data() : QGuiApplication::primaryScreen();
    if (screen == nullptr) {
        qWarning("No screen is available for clipboard pinning");
        return;
    }

    if (!paths.isEmpty()) {
        QScreen* prewarmScreen = screen;
        if (filePlacement) {
            const auto resolved = resolveScreenshotClipboardPlacement(
                *filePlacement, screenshotClipboardDisplays(),
                snow_shot::storage::PinToScreenSettings().autoResizeWindow());
            if (resolved.isValid())
                prewarmScreen = screenshotClipboardScreens()[resolved.displayIndex];
        }
        auto filter = filePinDuplicateFilter(action);
        auto presenter = filePinPresenter(
            screen, snow_shot::storage::PinnedWindowCreationSource::Clipboard, filter);
        const QPointer<ScreenshotController> receiver(&owner);
        const QPointer<QScreen> fallback(screen);
        const bool autoResize = snow_shot::storage::PinToScreenSettings().autoResizeWindow();
        m_filePinBatch.start(
            paths,
            [presenter, receiver, fallback, autoResize, filePlacement, fileAppearance,
             filter](ScreenshotClipboardContent decoded) {
                const QFileInfo info(decoded.originalContent.localFilePath);
                const auto matches = [&decoded, &info](const auto& metadata) {
                    return metadata && decoded.image.size() == metadata->rasterSize &&
                           metadata->matchesFile(info.absoluteFilePath(), info.size(),
                                                 info.lastModified().toUTC().toMSecsSinceEpoch());
                };
                const auto placement = matches(filePlacement) ? filePlacement : std::nullopt;
                const auto appearance = matches(fileAppearance) ? fileAppearance : std::nullopt;
                if ((!placement && !appearance) || !receiver)
                    return presenter(std::move(decoded));
                if (filter.consume && filter.consume(decoded.sourceIdentity))
                    return true;
                const auto geometry = screenshotClipboardPinGeometry(
                    placement, decoded.image.size(),
                    snow_shot::presentation::pinnedImageWindowSize(
                        decoded.image, fallback ? fallback->devicePixelRatio() : 1.0),
                    fallback, autoResize);
                decoded.appearance = appearance;
                return receiver->m_impl->m_selectionExportUiServices &&
                       receiver->m_impl->m_selectionExportUiServices->presentDecodedContent(
                           std::move(decoded), geometry.screen, geometry.fit,
                           snow_shot::storage::PinnedWindowCreationSource::Clipboard);
            },
            filter);
        if (m_selectionExportUiServices != nullptr) {
            // Same submit-then-prewarm overlap as the selected-files path;
            // later presents rely on the pool's automatic replenishment.
            m_selectionExportUiServices->prewarmPinnedWindow(prewarmScreen);
        }
        return;
    }

    pinClipboardSnapshot(beginClipboardPin(screen, sourceIdentity));
}

void ScreenshotController::Impl::pinClipboardSnapshot(const ClipboardPin& pin) {
    QScreen* screen = pin->screen ? pin->screen.data() : QGuiApplication::primaryScreen();
    if (!screen || !pin->pending())
        return;
    SNOW_SHOT_PIN_PERF_BEGIN("clipboard-input", 0, 0);
    SNOW_SHOT_PIN_PERF_MILESTONE("clipboard.input_started");
    const auto perfReaderStarted = std::chrono::steady_clock::now();
    SNOW_SHOT_PIN_PERF_MILESTONE("clipboard.snapshot_started");
    auto snapshot = ScreenshotClipboardContentReader::snapshot(QApplication::clipboard(),
                                                               screen->devicePixelRatio());
    const qint64 perfReaderNanoseconds = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                             std::chrono::steady_clock::now() - perfReaderStarted)
                                             .count();
    SNOW_SHOT_PIN_PERF_MILESTONE("clipboard.snapshot_finished");
    if (!snapshot.has_value()) {
        SNOW_SHOT_PIN_PERF_FINISH(false);
        qWarning("Clipboard content could not be pinned");
        m_messages->error(QString::fromLatin1(kPinClipboardMessageKey),
                          QCoreApplication::translate(
                              "ScreenshotController",
                              "The clipboard does not contain content that can be pinned"));
        return;
    }

    snapshot->textStyle = ScreenshotClipboardContentReader::capturePinnedTextStyle();
    snapshot->colorSwatchStyle = capturePinnedColorSwatchStyle();
    QScreen* prewarmScreen = screen;
    if (snapshot->placement && snapshot->placement->filePath.isEmpty()) {
        const auto resolved = resolveScreenshotClipboardPlacement(
            *snapshot->placement, screenshotClipboardDisplays(), pin->autoResizeWindow);
        if (resolved.isValid())
            prewarmScreen = screenshotClipboardScreens()[resolved.displayIndex];
    }
    if (m_selectionExportUiServices)
        m_selectionExportUiServices->prewarmPinnedWindow(prewarmScreen);
    SNOW_SHOT_PIN_PERF_MILESTONE("clipboard.prewarmed");

    const bool nativeOrDetachedImage =
        snapshot->encodedImages.isEmpty() && !snapshot->localImage.has_value() &&
        ((snapshot->nativeDib.has_value() && snapshot->nativeDib->isValid()) ||
         (!snapshot->detachedImage.isNull() && !snapshot->detachedImage.size().isEmpty()));
    const bool encodedImage = !snapshot->encodedImages.isEmpty() || !snapshot->nativeTiff.isEmpty();
    const char* perfScenario = encodedImage                       ? "clipboard-image-encoded"
                               : nativeOrDetachedImage            ? "clipboard-image-detached"
                               : snapshot->localImage.has_value() ? "clipboard-file-image"
                               : !snapshot->html.isEmpty()        ? "clipboard-html"
                                                                  : "clipboard-text";
    [[maybe_unused]] const QSize nativeSize = snapshot->nativeDib.has_value()
                                                  ? snapshot->nativeDib->size
                                                  : snapshot->detachedImage.size();
    SNOW_SHOT_PIN_PERF_DESCRIPTOR(perfScenario, nativeSize.width(), nativeSize.height());
    SNOW_SHOT_PIN_PERF_MILESTONE("controller.enter");
    SNOW_SHOT_PIN_PERF_COUNTER("clipboard.reader_snapshot_ns", perfReaderNanoseconds);

    const quint64 generation = m_clipboardPinGeneration;

#if !defined(Q_OS_WIN) && !defined(_WIN32)
    // QMimeData may already expose a detached image with its final dimensions. In
    // that case the shell can be placed immediately while the clipboard decode
    // runs asynchronously. Encoded, file-backed, and text payloads continue
    // through the decode-first path below because their size is not known yet.
    if (nativeOrDetachedImage) {
        const QSize windowSize = snapshot->nativeDib.has_value()
                                     ? nativeSize
                                     : snow_shot::presentation::pinnedImageWindowSize(
                                           snapshot->detachedImage, screen->devicePixelRatio());
        const auto pinGeometry = screenshotClipboardPinGeometry(
            snapshot->placement && snapshot->placement->filePath.isEmpty() ? snapshot->placement
                                                                           : std::nullopt,
            nativeSize, windowSize, screen, pin->autoResizeWindow);
        const auto fit = pinGeometry.fit;
        screen = pinGeometry.screen;
        SNOW_SHOT_PIN_PERF_MILESTONE("clipboard.fit_computed");
        const QPointer<ScreenshotController> receiver(&owner);
        const QPointer<QScreen> guardedScreen(screen);
        const bool nativeSnapshot = snapshot->nativeDib.has_value();
        const auto appearance = snapshot->appearance && snapshot->appearance->filePath.isEmpty() &&
                                        snapshot->appearance->rasterSize == nativeSize
                                    ? snapshot->appearance
                                    : std::nullopt;
        const ScreenshotImageLoader imageLoader =
            [receiver, guardedScreen, generation, snapshot = std::move(*snapshot)](
                QObject* windowReceiver, ScreenshotImageLoadCallback callback) mutable {
                const QPointer<QObject> guardedWindow(windowReceiver);
                auto content = std::make_shared<std::optional<ScreenshotClipboardContent>>();
                const ScreenshotExportJobHandle job = ScreenshotExportCoordinator::shared().submit(
                    windowReceiver, ScreenshotExportCoordinator::Priority::Foreground,
                    [snapshot = std::move(snapshot),
                     content](const ScreenshotExportCancellation& cancellation) mutable {
                        SNOW_SHOT_PIN_PERF_MILESTONE("clipboard.decode_started");
                        *content = ScreenshotClipboardContentReader::decode(
                            std::move(snapshot),
                            [&cancellation]() { return cancellation.isCancellationRequested(); });
                        if (content->has_value() && content->value().isValid()) {
                            SNOW_SHOT_PIN_PERF_MILESTONE("clipboard.decode_finished");
                        }
                        if (!content->has_value() || !content->value().isValid()) {
                            return ScreenshotExportTaskResult::failure(
                                cancellation.isCancellationRequested()
                                    ? ScreenshotExportFailureStage::Cancelled
                                    : ScreenshotExportFailureStage::Source,
                                cancellation.isCancellationRequested()
                                    ? QStringLiteral("The clipboard pin was cancelled")
                                    : QStringLiteral("The clipboard content could not be decoded"));
                        }
                        return ScreenshotExportTaskResult{};
                    },
                    [receiver, guardedScreen, guardedWindow, generation, content,
                     callback = std::move(callback)](ScreenshotExportTaskResult result) mutable {
                        if (guardedWindow.isNull()) {
                            return;
                        }
                        if (receiver.isNull() || receiver->m_impl == nullptr ||
                            generation != receiver->m_impl->m_clipboardPinGeneration ||
                            guardedScreen.isNull() || !result.succeeded() ||
                            !content->has_value() || !content->value().isValid()) {
                            callback({});
                            return;
                        }
                        receiver->m_impl->m_clipboardPinJob = {};
                        callback(std::move(content->value().image));
                    });
                if (receiver.isNull() || receiver->m_impl == nullptr ||
                    generation != receiver->m_impl->m_clipboardPinGeneration) {
                    callback({});
                    return;
                }
                receiver->m_impl->m_clipboardPinJob = job;
                if (!job.isValid()) {
                    receiver->m_impl->m_clipboardPinJob = {};
                    callback({});
                }
            };
        const bool presented =
            fit.valid && m_selectionExportUiServices != nullptr &&
            m_selectionExportUiServices->presentPinnedImage(
                nativeSnapshot ? QImage{} : snapshot->detachedImage, screen, fit.nativeGeometry,
                fit.initialWindowSize, {}, {}, 1.0, {}, imageLoader,
                [receiver, generation](bool success, QImage) {
                    SNOW_SHOT_PIN_PERF_MILESTONE("controller.presentation_complete");
                    SNOW_SHOT_PIN_PERF_FINISH(success);
                    if (success || receiver.isNull() || receiver->m_impl == nullptr ||
                        generation != receiver->m_impl->m_clipboardPinGeneration) {
                        return;
                    }
                    receiver->m_impl->m_clipboardPinJob.cancel();
                    receiver->m_impl->m_clipboardPinJob = {};
                    receiver->m_impl->m_messages->error(
                        QString::fromLatin1(kPinClipboardMessageKey),
                        QCoreApplication::translate("ScreenshotController",
                                                    "The clipboard content could not be pinned"));
                },
                appearance ? appearance->borderAppearance : std::nullopt,
                appearance ? std::optional(appearance->checkerboardEnabled) : std::nullopt,
                snow_shot::storage::PinnedWindowCreationSource::Clipboard,
                pin->target.sourceIdentity, appearance ? appearance->showBorder : std::nullopt,
                appearance ? appearance->showShadow : std::nullopt);
        SNOW_SHOT_PIN_PERF_MILESTONE("clipboard.presented");
        if (!presented) {
            SNOW_SHOT_PIN_PERF_FINISH(false);
            m_messages->error(
                QString::fromLatin1(kPinClipboardMessageKey),
                QCoreApplication::translate("ScreenshotController",
                                            "The clipboard pin could not be presented"));
        }
        return;
    }
#else
    if (nativeOrDetachedImage && m_selectionExportUiServices) {
        m_selectionExportUiServices->reservePendingImagePin(*pin);
    }
#endif

#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    auto content =
        std::make_shared<std::optional<ScreenshotClipboardFormulaRenderer::PreparedContent>>();
#else
    auto content = std::make_shared<std::optional<ScreenshotClipboardContent>>();
#endif
    const QPointer<ScreenshotController> receiver(&owner);
    m_clipboardPinJob = ScreenshotExportCoordinator::shared().submit(
        &owner, ScreenshotExportCoordinator::Priority::Foreground,
        [snapshot = std::move(*snapshot),
         content](const ScreenshotExportCancellation& cancellation) mutable {
            SNOW_SHOT_PIN_PERF_MILESTONE("clipboard.decode_started");
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
            *content =
                ScreenshotClipboardFormulaRenderer::prepare(std::move(snapshot), [&cancellation]() {
                    return cancellation.isCancellationRequested();
                });
#else
            *content =
                ScreenshotClipboardContentReader::decode(std::move(snapshot), [&cancellation]() {
                    return cancellation.isCancellationRequested();
                });
#endif
            if (!content->has_value()) {
                return ScreenshotExportTaskResult::failure(
                    cancellation.isCancellationRequested() ? ScreenshotExportFailureStage::Cancelled
                                                           : ScreenshotExportFailureStage::Source,
                    cancellation.isCancellationRequested()
                        ? QStringLiteral("The clipboard pin was cancelled")
                        : QStringLiteral("The clipboard content could not be decoded"));
            }
            return ScreenshotExportTaskResult{};
        },
        [receiver, generation, pin, content](ScreenshotExportTaskResult result) mutable {
            if (receiver.isNull() || receiver->m_impl == nullptr ||
                generation != receiver->m_impl->m_clipboardPinGeneration) {
                return;
            }
            receiver->m_impl->m_clipboardPinJob = {};
            if (!result.succeeded() || !content->has_value()) {
                SNOW_SHOT_PIN_PERF_FINISH(false);
                pin->cancel();
                if (result.failureStage != ScreenshotExportFailureStage::Cancelled) {
                    receiver->m_impl->m_messages->error(
                        QString::fromLatin1(kPinClipboardMessageKey),
                        QCoreApplication::translate("ScreenshotController",
                                                    "The clipboard content could not be pinned: %1")
                            .arg(result.error));
                }
                return;
            }

            SNOW_SHOT_PIN_PERF_MILESTONE("clipboard.decode_finished");
            auto present = receiver->m_impl->clipboardPresenter(pin);
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
            receiver->m_impl->m_clipboardFormulaRenderer.convert(
                std::move(content->value()), pin->screen ? pin->screen->devicePixelRatio() : 1.0,
                std::move(present));
#else
            present(std::move(content->value()));
#endif
        });
    SNOW_SHOT_PIN_PERF_MILESTONE("clipboard.decode_scheduled");
    if (!m_clipboardPinJob.isValid()) {
        pin->cancel();
        SNOW_SHOT_PIN_PERF_FINISH(false);
        m_messages->error(
            QString::fromLatin1(kPinClipboardMessageKey),
            QCoreApplication::translate("ScreenshotController", "The clipboard pin queue is full"));
    }
}

ScreenshotSelectionImageOutput
ScreenshotController::Impl::selectionImageOutput(ScreenshotExportTasks& tasks) {
    if (auto snapshot = m_ocrController ? m_ocrController->imageSnapshot() : std::nullopt) {
        prepareFollowUpPin(tasks, snapshot->canvasRect.toRect());
        return {ScreenshotExportSource::fromRecognitionImage(std::move(*snapshot))};
    }
    prepareFollowUpPin(tasks);
    const auto selection = m_selection.pixelSelection();
    const auto style = m_selection.resultStyle();
    const auto compaction = m_selection.exportLayoutCompaction();
    auto frozen = m_exportService->freezeSelectionResult(selection, style, compaction);
    if (!frozen.load)
        return {};
    return {ScreenshotExportSource::fromImageLoader(
                std::move(frozen.load), {},
                screenshotSelectionClipboardAppearance(std::move(frozen.frame))),
            imageExportScale()};
}

bool ScreenshotController::Impl::requestScrollingImageOutput(
    ScrollingImageReady ready, std::function<void()> failed,
    ScreenshotScrollingCaptureController::SnapshotCancellationCallback cancelled) {
    // Auto depends on the viewport and displays, which may be gone by snapshot delivery.
    return m_scrollingCaptureController->requestTrimmedSnapshot(
        [ready = std::move(ready), failed = std::move(failed),
         scale = imageExportScale()](ScreenshotScrollingSnapshot snapshot) {
            if (!snapshot.isValid())
                return failed();
            const QSize size = snapshot.pixelSize();
            ready(
                {ScreenshotExportSource::fromScrollingSnapshot(std::move(snapshot)), scale, size});
        },
        std::move(cancelled));
}

void ScreenshotController::Impl::requestScrollingImageInCapture(
    const QString& messageKey, ScrollingImageReady ready, std::function<bool()> releaseIfPending) {
    const auto report = [receiver = QPointer(&owner), epoch = m_captureEpoch, messageKey] {
        if (receiver && receiver->m_impl && receiver->m_impl->m_captureEpoch == epoch &&
            receiver->m_impl->activeScrollingViewport() && !receiver->m_impl->m_shuttingDown)
            receiver->m_impl->m_messages->error(messageKey, scrollingImagePreparationError());
    };
    // Cancellation only releases pending UI state. A failed snapshot also needs feedback,
    // unless the dialog or upload has already been superseded.
    const auto failed = [report, releaseIfPending] {
        if (!releaseIfPending || releaseIfPending())
            report();
    };
    if (!requestScrollingImageOutput(std::move(ready), failed, releaseIfPending)) {
        // The worker can reject after synchronously cancelling the request.
        if (releaseIfPending)
            releaseIfPending();
        report();
    }
}

std::function<void()> ScreenshotController::Impl::detachedExportFailure(
    quint64 generation, QString error, ActionFeedback feedback, ClipboardPublication publication) {
    // The overlay may already be closed when a snapshot or export fails.
    return
        [receiver = QPointer(&owner), generation, feedback, publication, error = std::move(error)] {
            if (!receiver || !receiver->m_impl)
                return;
            auto& impl = *receiver->m_impl;
            const bool notify = feedback == ActionFeedback::Desktop ||
                                impl.imageExportNotificationCurrent(generation);
            if (!impl.finishImageExport(generation))
                return;
            if (publication) {
                if (!ScreenshotClipboardService::publicationCurrent(publication))
                    return;
                ScreenshotClipboardService::cancelPublication(publication);
            }
            if (notify && receiver && !impl.m_shuttingDown)
                showSilentResult(false, error);
        };
}

std::shared_ptr<ScreenshotExportArtifact>
ScreenshotController::Impl::nativeImageOutputArtifact(ScreenshotExportTasks& tasks) {
    if (activeScrollingViewport()) {
        const qreal scale = imageExportScale();
        auto source = owner.mcpExportArtifact(1.0);
        if (scale == 1.0 || !source)
            return source;
        return ScreenshotSelectionImageOutput{
            ScreenshotExportSource::fromArtifact(std::move(source)), scale}
            .makeArtifact(tasks);
    }
    auto output = selectionImageOutput(tasks);
    return output.source.isValid() ? std::move(output).makeArtifact(tasks) : nullptr;
}

void ScreenshotController::Impl::cancelCloudUpload() {
    ++m_cloudUploadGeneration;
    m_cloudUploadPreparing = false;
    if (m_cloudUploadJob)
        m_cloudUploadJob->cancel();
    m_cloudUploadJob.clear();
    if (m_overlayCoordinator && m_overlayCoordinator->toolbar())
        m_overlayCoordinator->toolbar()->palette()->setCloudUploadBusy(false);
    if (m_messages)
        m_messages->destroy(QStringLiteral("cloud-upload"));
}

void ScreenshotController::Impl::uploadSelectionToCloud() {
    if (m_cloudUploadPreparing || m_cloudUploadJob || m_printPending ||
        owner.property("saveDialogOpen").toBool())
        return;
    const auto config = ScreenshotCloudUploadService::configuration();
    const bool scrolling = activeScrollingViewport().has_value();
    if (!config || (!scrolling && !m_selection.hasPixelSelection()) || !ensureExportFeature() ||
        !prepareCanvasForImageExport())
        return;
    const auto epoch = m_captureEpoch;
    const auto generation = m_cloudUploadGeneration;
    auto options = ScreenshotCloudUploadService::currentOptions();
    if (options.filenameFormat.contains(u"{SCREEN}"))
        options.sourceScreen = captureExportContext({}, QStringLiteral("{SCREEN}")).screen;
    m_cloudUploadPreparing = true;
    if (auto* toolbar = m_overlayCoordinator->toolbar())
        toolbar->palette()->setCloudUploadBusy(true);
    const QPointer<ScreenshotController> receiver(&owner);
    auto tasks = tasksFor(ExportTrigger::ScreenshotUpload);
    const auto start = [receiver, epoch, generation, config = *config,
                        options](std::shared_ptr<ScreenshotExportArtifact> artifact,
                                 ScreenshotExportTasks tasks) {
        if (!receiver || receiver->m_impl->m_captureEpoch != epoch ||
            receiver->m_impl->m_cloudUploadGeneration != generation)
            return;
        auto& impl = *receiver->m_impl;
        impl.m_cloudUploadPreparing = false;
        const auto pinSource = tasks.pin && !tasks.pinSource ? artifact : nullptr;
        impl.m_cloudUploadJob =
            ScreenshotCloudUploadService::upload(std::move(artifact), config, options, receiver);
        auto* job = impl.m_cloudUploadJob.data();
        impl.m_messages->loading(
            QStringLiteral("cloud-upload"),
            QCoreApplication::translate("ScreenshotController", "Preparing cloud upload..."));
        QObject::connect(job, &ScreenshotCloudUploadJob::progress, receiver,
                         [receiver, epoch, generation](int percent) {
                             if (receiver->m_impl->m_captureEpoch == epoch &&
                                 receiver->m_impl->m_cloudUploadGeneration == generation)
                                 receiver->m_impl->m_messages->loading(
                                     QStringLiteral("cloud-upload"),
                                     QCoreApplication::translate("ScreenshotController",
                                                                 "Uploading to cloud... %1%")
                                         .arg(percent));
                         });
        QObject::connect(
            job, &ScreenshotCloudUploadJob::finished, receiver,
            [receiver, epoch, generation, tasks = std::move(tasks),
             pinSource](const ScreenshotCloudUploadResult& result) {
                auto& impl = *receiver->m_impl;
                if (impl.m_captureEpoch != epoch || impl.m_cloudUploadGeneration != generation)
                    return;
                impl.m_cloudUploadJob.clear();
                impl.m_messages->destroy(QStringLiteral("cloud-upload"));
                if (auto* toolbar = impl.m_overlayCoordinator->toolbar())
                    toolbar->palette()->setCloudUploadBusy(false);
                if (result.status == ScreenshotCloudUploadResult::Status::Succeeded) {
                    static_cast<void>(ScreenshotClipboardService::reservePublication());
                    QApplication::clipboard()->setText(result.url.toString(QUrl::FullyEncoded));
                    if (receiver)
                        tasks.run(receiver, pinSource, result.file);
                    if (!receiver || receiver->m_impl->m_captureEpoch != epoch ||
                        receiver->m_impl->m_cloudUploadGeneration != generation)
                        return;
                    impl.cancelCapture();
                } else if (result.status == ScreenshotCloudUploadResult::Status::Failed) {
                    impl.m_messages->error(QStringLiteral("cloud-upload"), result.error);
                }
            });
    };
    if (scrolling) {
        requestScrollingImageInCapture(
            QStringLiteral("cloud-upload"),
            [start, tasks = std::move(tasks)](ScreenshotSelectionImageOutput output) mutable {
                auto artifact = std::move(output).makeArtifact(tasks);
                start(std::move(artifact), std::move(tasks));
            },
            [receiver, epoch, generation] {
                if (!receiver || !receiver->m_impl || receiver->m_impl->m_captureEpoch != epoch ||
                    receiver->m_impl->m_cloudUploadGeneration != generation)
                    return false;
                receiver->m_impl->cancelCloudUpload();
                return true;
            });
    } else if (auto artifact = nativeImageOutputArtifact(tasks)) {
        start(std::move(artifact), std::move(tasks));
    } else {
        cancelCloudUpload();
        m_messages->error(QStringLiteral("cloud-upload"), exportQueueFullMessage());
    }
}

CaptureActionStart ScreenshotController::Impl::quickSaveSelection(ActionFeedback feedback) {
    const snow_shot::storage::ScreenshotSettings namingSettings;
    const auto names = captureExportContext(namingSettings.imageSaveDirectory(),
                                            namingSettings.autoSaveFilenameFormat());
#if SNOW_SHOT_ENABLE_IMAGE_CONVERSION || SNOW_SHOT_ENABLE_LATEX_RECOGNITION ||                     \
    SNOW_SHOT_ENABLE_QR_RECOGNITION || SNOW_SHOT_ENABLE_TABLE_RECOGNITION
    const QPointer<ScreenshotController> snapshotLifetime(&owner);
    const quint64 sessionId = m_captureState.sessionId;
    auto fileSnapshot =
        m_ocrController != nullptr ? m_ocrController->fileExportSnapshot() : std::nullopt;
    if (!snapshotLifetime || sessionId != m_captureState.sessionId)
        return {CaptureActionStart::Consumed};
    if (fileSnapshot) {
        const bool desktop = feedback == ActionFeedback::Desktop;
        if (desktop ? !fileSnapshot->hasContent() : fileSnapshot->isMissingTableResult()) {
            const auto error = ScreenshotRecognitionFileExport::noResultMessage();
            if (!desktop)
                m_messages->error(QString::fromLatin1(kSaveMessageKey), error);
            return {CaptureActionStart::Rejected, error};
        }
        if (!m_selection.hasPixelSelection() || !ensureExportFeature() ||
            !prepareCanvasForImageExport())
            return {};
        const QDateTime timestamp = QDateTime::currentDateTime();
        const auto directory = snow_shot::storage::expandScreenshotExportDirectory(
            namingSettings.imageSaveDirectory(), timestamp, names);
        const auto baseName = ScreenshotImageFileService::suggestedBaseName(
            namingSettings.autoSaveFilenameFormat(), timestamp, names);
        if (desktop) {
            const auto id = ++m_nextRecognitionSaveId;
            auto job = saveRecognitionFile(
                &owner, std::move(*fileSnapshot), directory, std::optional{baseName},
                [snapshotLifetime, id](const ScreenshotExportTaskResult& result) {
                    if (!snapshotLifetime)
                        return;
                    auto& impl = *snapshotLifetime->m_impl;
                    impl.m_recognitionSaveJobs.remove(id);
                    impl.showDesktopActionResult(CaptureAction::QuickSave,
                                                 fileActionResult(result));
                });
            if (!job.isValid())
                return {CaptureActionStart::Rejected, exportQueueFullMessage()};
            m_recognitionSaveJobs.insert(id, std::move(job));
            detachCaptureForExport(ScreenshotCaptureFocusDisposition::RestorePrevious);
            return {CaptureActionStart::Started};
        }
#if SNOW_SHOT_ENABLE_DOCUMENT_RECOGNITION
        if (fileSnapshot->document)
            return saveRecognizedDocument(std::move(*fileSnapshot), directory, baseName);
#endif
        const auto result =
            ScreenshotRecognitionFileExport::quickSave(*fileSnapshot, directory, baseName);
        if (!result.succeeded()) {
            m_messages->error(
                QString::fromLatin1(kSaveMessageKey),
                QCoreApplication::translate("ScreenshotController",
                                            "The recognition result could not be saved: %1")
                    .arg(result.error));
            return {};
        }
        detachCaptureForExport(ScreenshotCaptureFocusDisposition::RestorePrevious);
        return {CaptureActionStart::Started};
    }
#endif
    if ((!activeScrollingViewport() && !m_selection.hasPixelSelection()) ||
        !ensureExportFeature() || !prepareCanvasForImageExport())
        return {};

    const QPointer<ScreenshotController> receiver(&owner);
    const auto save = [receiver, feedback](DetachedImageExport output) {
        const auto complete = [receiver, output, feedback](ScreenshotExportTaskResult result) {
            if (!receiver || !receiver->m_impl->imageExportCurrent(output.generation))
                return;
            if (feedback == ActionFeedback::Desktop)
                receiver->m_impl->showDesktopActionResult(CaptureAction::QuickSave,
                                                          fileActionResult(result));
            if (receiver && result.succeeded())
                output.tasks.run(
                    receiver, output.artifact,
                    ScreenshotEncodedExport::fromSave(
                        result, ScreenshotImageFileService::formatForPath(result.savedPath)
                                    .value_or(output.tasks.options.format)));
            if (receiver)
                receiver->m_impl->completeFileSave(
                    std::move(result), output.generation, output.history,
                    snow_shot::storage::CaptureHistorySource::SavedToFile, output.artifact, false,
                    feedback);
        };
        return output.artifact->requestQuickSave(receiver, complete, {},
                                                 output.tasks.cloud.has_value());
    };
    return startDetachedImageExport(names, tasksFor(ExportTrigger::ScreenshotSave), feedback,
                                    ScreenshotCaptureFocusDisposition::RestorePrevious, save);
}

CaptureActionStart ScreenshotController::Impl::startDetachedImageExport(
    const snow_shot::storage::ScreenshotExportContext& names, ScreenshotExportTasks tasks,
    ActionFeedback feedback, ScreenshotCaptureFocusDisposition focus,
    std::function<bool(DetachedImageExport)> submit) {
    const QPointer<ScreenshotController> receiver(&owner);
    const auto selection = captureSelectionRevision();
    auto history = std::make_shared<std::optional<ScreenshotHistoryEntry>>();
    if (!isScreenshotRecognitionTool(m_interaction.activeTool()) &&
        !prepareHistoryCandidate(history.get()))
        return {};
    if (!receiver || selection != captureSelectionRevision())
        return {};
    const auto generation = beginImageExport();
    if (!generation)
        return {};
    const auto send = [receiver, names, history, generation = *generation,
                       submit = std::move(submit)](ScreenshotSelectionImageOutput output,
                                                   ScreenshotExportTasks tasks) {
        if (!receiver || !receiver->m_impl->imageExportCurrent(generation) ||
            !output.source.isValid())
            return false;
        auto artifact = std::move(output).makeArtifact(tasks);
        artifact->setExportContext(names);
        auto& pending = receiver->m_impl->m_saveArtifacts;
        std::erase_if(pending, [](const auto& weak) { return weak.expired(); });
        pending.push_back(artifact);
        return submit({generation, std::move(artifact), history, std::move(tasks)});
    };
    const bool scrolling = selection.viewport.has_value();
    bool scheduled;
    if (scrolling) {
        scheduled = requestScrollingImageOutput(
            [send, failed = detachedExportFailure(*generation, exportQueueFullMessage(), feedback),
             tasks = std::move(tasks)](ScreenshotSelectionImageOutput output) mutable {
                if (!send(std::move(output), std::move(tasks)))
                    failed();
            },
            detachedExportFailure(*generation, scrollingImagePreparationError(), feedback));
    } else {
        auto output = selectionImageOutput(tasks);
        scheduled = send(std::move(output), std::move(tasks));
    }
    if (!scheduled) {
        auto error = scrolling ? scrollingImagePreparationError() : exportQueueFullMessage();
        // A synchronous desktop caller displays the returned error itself.
        if (receiver && feedback == ActionFeedback::Desktop)
            static_cast<void>(finishImageExport(*generation));
        else if (receiver)
            detachedExportFailure(*generation, error)();
        return {CaptureActionStart::Rejected, std::move(error)};
    }
    if (receiver)
        playExportShutterSound();
    if (receiver)
        detachCaptureForExport(focus);
    return {CaptureActionStart::Started};
}

void ScreenshotController::Impl::printSelection() {
    auto& service = m_printService ? *m_printService : ScreenshotPrintService::shared();
    if (m_printPending || !m_activeImageExports.isEmpty() ||
        owner.property("saveDialogOpen").toBool() || service.busy() ||
        !m_selection.hasPixelSelection())
        return;
    rememberKeyboardOwner(QApplication::focusWidget());
    const QPointer<ScreenshotOverlayWindow> keyboardOwner(keyboardOwnerOverlay());
    const QRectF dialogSelection = dialogSelectionBounds();
    const QPointer<ScreenshotOverlayWindow> dialogOwner(screenshotSelectionDialogOwner(
        m_displaySession, m_geometry, dialogSelection, keyboardOwner));
    if (!dialogOwner || adqt::widgets::detail::blockingModalWindow(dialogOwner->windowHandle()) ||
        !ensureExportFeature() || !prepareCanvasForImageExport())
        return;
    QList<QWidget*> printWindows;
    for (qsizetype i = 0; i < m_displaySession.size(); ++i)
        printWindows.append(m_displaySession.overlayAt(i));
    printWindows.append(m_overlayCoordinator->toolbar());
    const auto interactionGuard = std::make_shared<ScreenshotPrintInteractionGuard>(printWindows);
    const quint64 epoch = m_captureEpoch;
    snow_shot::diagnostics::logEvent(QStringLiteral("snow_shot.print"),
                                     QStringLiteral("print.snapshot_requested"),
                                     {{QStringLiteral("request_kind"), QStringLiteral("capture")},
                                      {QStringLiteral("operation"), QString::number(epoch)}});
    const auto suspension = m_windowShortcutManager ? m_windowShortcutManager->suspendInput() : 0;
    m_printPending = true;
    owner.setProperty("saveDialogOpen", true);
    const QPointer<ScreenshotController> receiver(&owner);
    const QPointer<ScreenshotPrintService> printer(&service);
    const auto completed = std::make_shared<bool>(false);
    auto tasks = tasksFor(ExportTrigger::ScreenshotPrint);
    m_printArtifact = nativeImageOutputArtifact(tasks);
    const auto finished = screenshotPrintCompletion(
        completed,
        [receiver, epoch, suspension, interactionGuard] {
            interactionGuard->release();
            if (!receiver || !receiver->m_impl)
                return false;
            auto& impl = *receiver->m_impl;
            const bool closingCapture = !impl.m_cancelNativeImageDialog;
            impl.m_cancelNativeImageDialog = {};
            impl.m_printPending = false;
            impl.m_printArtifact.reset();
            receiver->setProperty("saveDialogOpen", false);
            if (impl.m_windowShortcutManager && suspension)
                impl.m_windowShortcutManager->resumeInput(suspension);
            if (closingCapture || impl.m_captureEpoch != epoch)
                return false;
            if (impl.m_scrollingCaptureController)
                impl.m_scrollingCaptureController->setExportPaused(false);
            return true;
        },
        [receiver, source = m_printArtifact, tasks = std::move(tasks)](auto result) {
            tasks.run(receiver, source, {}, std::move(result.submittedImage));
            if (receiver)
                receiver->m_impl->cancelCaptureWithFocus(
                    ScreenshotCaptureFocusDisposition::KeepCurrent);
        },
        [receiver, keyboardOwner](ScreenshotPrintService::Result result) {
            if (result.status == ScreenshotPrintService::Status::Failed)
                snow_shot::diagnostics::logEvent(
                    QStringLiteral("snow_shot.print"), QStringLiteral("print.capture_failed"),
                    {{QStringLiteral("request_kind"), QStringLiteral("capture")}}, QtWarningMsg);
            auto& impl = *receiver->m_impl;
            impl.restoreKeyboardOwnerQueued(keyboardOwner);
            if (result.status == ScreenshotPrintService::Status::Failed)
                impl.m_messages->error(
                    QStringLiteral("screenshot-print"),
                    QCoreApplication::translate("ScreenshotPrintService",
                                                "The image could not be printed: %1")
                        .arg(result.error));
        });
    m_cancelNativeImageDialog = [receiver, printer, finished] {
        if (!receiver || !receiver->m_impl)
            return;
        if (const auto artifact = receiver->m_impl->m_printArtifact)
            artifact->cancel();
        if (!printer || !printer->cancel(receiver))
            finished({ScreenshotPrintService::Status::Cancelled, {}});
    };
    const auto ready = [receiver, dialogOwner, epoch, printer, completed,
                        finished](ScreenshotExportImageResult result) {
        if (*completed || !receiver || !receiver->m_impl)
            return;
        auto& impl = *receiver->m_impl;
        if (impl.m_captureEpoch != epoch || !dialogOwner) {
            finished({ScreenshotPrintService::Status::Cancelled, {}});
            return;
        }
        if (impl.activeScrollingViewport())
            impl.m_scrollingCaptureController->setExportPaused(true);
        const bool snapshotSucceeded = result.succeeded();
        if (!snapshotSucceeded || !printer ||
            !printer->printImage(receiver, dialogOwner, std::move(result.image), finished)) {
            snow_shot::diagnostics::logEvent(
                QStringLiteral("snow_shot.print"), QStringLiteral("print.snapshot_failed"),
                {{QStringLiteral("request_kind"), QStringLiteral("capture")},
                 {QStringLiteral("operation"), QString::number(epoch)},
                 {QStringLiteral("stage"), !snapshotSucceeded ? QStringLiteral("export_image")
                                           : !printer         ? QStringLiteral("service_destroyed")
                                                      : QStringLiteral("service_rejected")}},
                QtWarningMsg);
            finished({ScreenshotPrintService::Status::Failed,
                      result.error.isEmpty() ? QCoreApplication::translate(
                                                   "ScreenshotPrintService",
                                                   "The image could not be prepared for printing")
                                             : result.error});
        }
    };
    if (!m_printArtifact || !m_printArtifact->requestImage(&owner, ready)) {
        snow_shot::diagnostics::logEvent(
            QStringLiteral("snow_shot.print"), QStringLiteral("print.snapshot_failed"),
            {{QStringLiteral("request_kind"), QStringLiteral("capture")},
             {QStringLiteral("operation"), QString::number(epoch)},
             {QStringLiteral("stage"), QStringLiteral("request_image")}},
            QtWarningMsg);
        finished({ScreenshotPrintService::Status::Failed,
                  QCoreApplication::translate("ScreenshotPrintService",
                                              "The image could not be prepared for printing")});
    }
}

void ScreenshotController::setPrintService(ScreenshotPrintService* service) {
    m_impl->m_printService = service;
}

void ScreenshotController::setAirDropService(ScreenshotAirDropService* service) {
    m_impl->m_airDropService = service;
}

void ScreenshotController::setImageEditingPresenter(ImageEditingPresenter presenter) {
    m_impl->m_imageEditingPresenter = std::move(presenter);
}

void ScreenshotController::Impl::cancelNativeImageDialog() {
    if (auto cancel = std::exchange(m_cancelNativeImageDialog, {}))
        cancel();
}

void ScreenshotController::Impl::airDropSelection() {
    using Service = ScreenshotAirDropService;
    auto& service = m_airDropService ? *m_airDropService : Service::shared();
    if (m_airDropPending || !m_activeImageExports.isEmpty() ||
        owner.property("saveDialogOpen").toBool() || service.busy() ||
        !m_selection.hasPixelSelection())
        return;
    rememberKeyboardOwner(QApplication::focusWidget());
    const QPointer<ScreenshotOverlayWindow> keyboardOwner(keyboardOwnerOverlay());
    const QRectF selection = dialogSelectionBounds();
    const QPointer<ScreenshotOverlayWindow> dialogOwner(
        screenshotSelectionDialogOwner(m_displaySession, m_geometry, selection, keyboardOwner));
    if (!dialogOwner || adqt::widgets::detail::blockingModalWindow(dialogOwner->windowHandle()) ||
        !ensureExportFeature() || !prepareCanvasForImageExport())
        return;
    QList<QWidget*> windows;
    for (qsizetype i = 0; i < m_displaySession.size(); ++i)
        windows.append(m_displaySession.overlayAt(i));
    windows.append(m_overlayCoordinator->toolbar());
    const auto interaction = std::make_shared<ScreenshotPrintInteractionGuard>(windows);
    const auto suspension = m_windowShortcutManager ? m_windowShortcutManager->suspendInput() : 0;
    const quint64 epoch = m_captureEpoch;
    m_airDropPending = true;
    owner.setProperty("saveDialogOpen", true);
    const QPointer<ScreenshotController> receiver(&owner);
    const QPointer<Service> sharing(&service);
    const auto completed = std::make_shared<bool>(false);
    auto tasks = tasksFor(ExportTrigger::ScreenshotAirDrop);
    m_airDropArtifact = nativeImageOutputArtifact(tasks);
    const auto finished = screenshotAirDropCompletion(
        completed,
        [receiver, epoch, suspension, interaction] {
            interaction->release();
            if (!receiver || !receiver->m_impl)
                return false;
            auto& impl = *receiver->m_impl;
            const bool closingCapture = !impl.m_cancelNativeImageDialog;
            impl.m_cancelNativeImageDialog = {};
            impl.m_airDropPending = false;
            impl.m_airDropArtifact.reset();
            receiver->setProperty("saveDialogOpen", false);
            if (impl.m_windowShortcutManager && suspension)
                impl.m_windowShortcutManager->resumeInput(suspension);
            if (closingCapture || impl.m_captureEpoch != epoch)
                return false;
            if (impl.m_scrollingCaptureController)
                impl.m_scrollingCaptureController->setExportPaused(false);
            return true;
        },
        [receiver, source = m_airDropArtifact, tasks = std::move(tasks)](auto result) {
            tasks.run(
                receiver, source,
                {result.sharedPath, ScreenshotImageFileFormat::Png, {}, -1, result.fileLifetime});
            if (receiver)
                receiver->m_impl->cancelCaptureWithFocus(
                    ScreenshotCaptureFocusDisposition::KeepCurrent);
        },
        [receiver, keyboardOwner](Service::Result result) {
            auto& impl = *receiver->m_impl;
            impl.restoreKeyboardOwnerQueued(keyboardOwner);
            if (result.status == Service::Status::Failed ||
                result.status == Service::Status::Unavailable)
                impl.m_messages->error(
                    QStringLiteral("screenshot-airdrop"),
                    QCoreApplication::translate("ScreenshotAirDropService",
                                                "The image could not be shared with AirDrop: %1")
                        .arg(result.error));
        });
    m_cancelNativeImageDialog = [receiver, sharing, finished] {
        if (!receiver || !receiver->m_impl)
            return;
        if (const auto artifact = receiver->m_impl->m_airDropArtifact)
            artifact->cancel();
        if (!sharing || !sharing->cancel(receiver))
            finished({Service::Status::Cancelled, {}});
    };
    const auto ready = [receiver, dialogOwner, sharing, epoch, finished,
                        completed](ScreenshotExportImageResult result) {
        if (*completed || !receiver || !receiver->m_impl)
            return;
        auto& impl = *receiver->m_impl;
        if (impl.m_captureEpoch != epoch || !dialogOwner) {
            finished({Service::Status::Cancelled, {}});
            return;
        }
        if (impl.activeScrollingViewport())
            impl.m_scrollingCaptureController->setExportPaused(true);
        const auto format = snow_shot::storage::ScreenshotSettings().manualSaveFilenameFormat();
        snow_shot::storage::ScreenshotExportContext context;
        if (format.contains(u"{SCREEN}"))
            context.screen = impl.captureExportContext({}, QStringLiteral("{SCREEN}")).screen;
        const QString filename = ScreenshotImageFileService::suggestedBaseName(
                                     format, QDateTime::currentDateTime(), context) +
                                 QStringLiteral(".png");
        if (!result.succeeded() || !sharing ||
            !sharing->shareImage(receiver, dialogOwner, std::move(result.image), filename,
                                 finished))
            finished({Service::Status::Failed,
                      result.error.isEmpty() ? QCoreApplication::translate(
                                                   "ScreenshotAirDropService",
                                                   "The image could not be prepared for AirDrop")
                                             : result.error});
    };
    if (!m_airDropArtifact || !m_airDropArtifact->requestImage(&owner, ready))
        ready({});
}

qreal ScreenshotController::Impl::imageExportScale() const {
    const QString mode = snow_shot::storage::ScreenshotSettings().hiDpiImageScaling();
    if (mode != QStringLiteral("auto"))
        return screenshotHiDpiImageScale(mode, {}, {});
    QVector<ScreenshotHiDpiDisplay> displays;
    m_displaySession.forEachImageSource([&](qsizetype, const CapturedDisplayModel& display) {
        displays.append({QRectF(display.canvasRect), display.canvasUsesPoints
                                                         ? display.backingScale
                                                         : display.logicalToPhysicalScale});
    });
    const QRect selection = captureBounds();
    return screenshotHiDpiImageScale(mode, QRectF(selection), displays);
}

bool ScreenshotController::Impl::imageHandoffAllowed() const {
    return !m_interaction.inactive() && !m_recaptureBusy &&
           imageAvailability() == ScreenshotImageAvailability::Interactive &&
           !owner.property("saveDialogOpen").toBool() &&
           (!m_windowShortcutManager || !m_windowShortcutManager->inputSuspended());
}

void ScreenshotController::setOpenWithLauncher(snow_shot::platform::OpenWithLauncher launcher) {
    m_impl->m_openWith = std::move(launcher);
}

void ScreenshotController::Impl::openSelectionInAnotherApp() {
    const QPointer<ScreenshotController> receiver(&owner);
    const auto selection = captureSelectionRevision();
    if (!m_pendingOpenWith.expired() || !imageHandoffAllowed() ||
        (!selection.viewport && !m_selection.hasPixelSelection()))
        return;
    const auto request = std::make_shared<const ScreenshotOpenWith>(m_openWith);
    m_pendingOpenWith = request;
    if (!ensureExportFeature() || !receiver || !prepareCanvasForImageExport(true) || !receiver ||
        selection != captureSelectionRevision() || !imageHandoffAllowed())
        return;

    const auto send = [receiver, request,
                       epoch = selection.captureEpoch](DetachedImageExport output) {
        const auto prepared = [receiver, generation = output.generation, history = output.history](
                                  std::optional<snow_shot::storage::PreparedPngPayload> png) {
            if (!receiver || !receiver->m_impl->finishImageExport(generation))
                return false;
            if (*history)
                history->value().preparedResultImage = std::move(png);
            return true;
        };
        const auto complete = [receiver, request, history = output.history,
                               epoch](ScreenshotOpenWith::Result result) {
            if (!receiver || receiver->m_impl->m_pendingOpenWith.lock() != request)
                return;
            auto& impl = *receiver->m_impl;
            impl.m_pendingOpenWith.reset();
            if (result.status == ScreenshotOpenWith::Status::Accepted) {
                impl.publishHistoryResult(
                    history, snow_shot::storage::CaptureHistorySource::OpenedInAnotherApp, {});
            } else if (result.failed() && impl.m_captureEpoch == epoch) {
                showSilentResult(false, result.errorString());
            }
        };
        return request->start(receiver, std::move(output.artifact), complete, prepared);
    };
    startDetachedImageExport(captureExportContext({}, request->filenameFormat()), {},
                             ActionFeedback::Capture,
                             ScreenshotCaptureFocusDisposition::KeepCurrent, send);
}

void ScreenshotController::Impl::openSelectionInImageEditor() {
    if (imageAvailability() != ScreenshotImageAvailability::Interactive)
        return;
    const QPointer<ScreenshotController> receiver(&owner);
    const auto showError = [receiver] {
        if (receiver)
            receiver->m_impl->m_messages->error(
                QString::fromLatin1(kImageEditingMessageKey),
                QCoreApplication::translate("ScreenshotController",
                                            "The screenshot could not be opened in Image editing"));
    };
    const auto selection = captureSelectionRevision();
    const bool scrolling = selection.viewport.has_value();
    if (!scrolling && !m_selection.hasPixelSelection())
        return;
    if (!ensureExportFeature() || !prepareCanvasForImageExport(true)) {
        showError();
        return;
    }
    if (!receiver || captureSelectionRevision() != selection || !imageHandoffAllowed())
        return;

    auto history = std::make_shared<std::optional<ScreenshotHistoryEntry>>();
    if (!prepareHistoryCandidate(history.get()))
        return;
    ScreenshotExportTasks tasks;
    auto artifact = nativeImageOutputArtifact(tasks);
    if (!artifact || !artifact->isValid()) {
        showError();
        return;
    }
    const auto generation = beginImageExport();
    if (!generation)
        return;
    m_imageEditingExportGeneration = *generation;
    m_imageEditingArtifact = artifact;
    // Snapshot acquisition owns a shorter pause that ends before raster materialization.
    if (scrolling)
        m_scrollingCaptureController->setImageEditingPaused(true);
    rememberKeyboardOwner(QApplication::focusWidget());
    const QPointer<ScreenshotOverlayWindow> keyboardOwner(keyboardOwnerOverlay());
    const auto scrollingRevision =
        scrolling ? std::optional{m_scrollingCaptureController->contentRevision()} : std::nullopt;
    const QSize scrollingSize = scrolling ? m_scrollingCaptureController->trimmedSize() : QSize{};
    const auto current = [receiver, selection, document = m_canvasRuntime.documentRevision(),
                          cursorVisible = m_displaySession.cursorVisible, scrollingRevision,
                          scrollingSize] {
        if (!receiver)
            return false;
        const auto& impl = *receiver->m_impl;
        if (impl.captureSelectionRevision() != selection || !impl.imageHandoffAllowed() ||
            impl.m_canvasRuntime.documentRevision() != document ||
            impl.m_displaySession.cursorVisible != cursorVisible)
            return false;
        return !scrollingRevision ||
               (*scrollingRevision == impl.m_scrollingCaptureController->contentRevision() &&
                scrollingSize == impl.m_scrollingCaptureController->trimmedSize());
    };
    const auto finish = [receiver, current, generation = *generation, history, keyboardOwner,
                         showError](bool loaded) {
        if (!receiver || receiver->m_impl->m_imageEditingExportGeneration != generation)
            return;
        auto& impl = *receiver->m_impl;
        const bool captureCurrent = current();
        if (loaded && captureCurrent) {
            impl.detachCaptureForExport(ScreenshotCaptureFocusDisposition::KeepCurrent);
            if (receiver)
                impl.publishHistoryResult(
                    history, snow_shot::storage::CaptureHistorySource::OpenedInImageEditing, {});
            return;
        }
        impl.cancelImageEditingHandoff();
        if (captureCurrent) {
            showError();
            if (receiver)
                impl.restoreKeyboardOwnerQueued(keyboardOwner);
        }
    };
    const bool requested =
        artifact->requestImage(&owner, [receiver, current, generation = *generation, history,
                                        finish](ScreenshotExportImageResult result) {
            if (!receiver || receiver->m_impl->m_imageEditingExportGeneration != generation)
                return;
            if (!current() || !result.succeeded()) {
                finish(false);
                return;
            }
            if (history->has_value())
                history->value().resultImage = result.image;
            const auto present = receiver->m_impl->m_imageEditingPresenter;
            if (!present || !present(std::move(result), finish))
                finish(false);
        });
    if (!requested)
        finish(false);
}

void ScreenshotController::Impl::cancelImageEditingHandoff() {
    const auto generation = std::exchange(m_imageEditingExportGeneration, 0);
    if (!generation)
        return;
    static_cast<void>(finishImageExport(generation));
    m_imageEditingArtifact.reset();
    if (m_scrollingCaptureController)
        m_scrollingCaptureController->setImageEditingPaused(false);
}

void ScreenshotController::Impl::saveSelectionToFile() {
    if (owner.property("saveDialogOpen").toBool())
        return;
#if SNOW_SHOT_ENABLE_IMAGE_CONVERSION || SNOW_SHOT_ENABLE_LATEX_RECOGNITION ||                     \
    SNOW_SHOT_ENABLE_QR_RECOGNITION || SNOW_SHOT_ENABLE_TABLE_RECOGNITION
    const QPointer<ScreenshotController> snapshotLifetime(&owner);
    const auto fileSnapshot =
        m_ocrController != nullptr ? m_ocrController->fileExportSnapshot() : std::nullopt;
    if (!snapshotLifetime)
        return;
    if (fileSnapshot) {
        saveRecognitionResultWithSystemDialog(*fileSnapshot);
        return;
    }
#endif
    if (snow_shot::storage::ScreenshotSettings().saveAsFileDialog() ==
        QStringLiteral("snow_shot")) {
        saveSelectionWithSnowDialog();
        return;
    }
    const bool scrolling = activeScrollingViewport().has_value();
    if ((!scrolling && !m_selection.hasPixelSelection()) || !ensureExportFeature() ||
        !prepareCanvasForImageExport(/*preserveTool=*/true))
        return;
    const bool fileOnly = imageAvailability() == ScreenshotImageAvailability::FileOnly;
    auto history = std::make_shared<std::optional<ScreenshotHistoryEntry>>();
    const bool historyEligible = !isScreenshotRecognitionTool(m_interaction.activeTool());
    if (!fileOnly && historyEligible && m_historyService && !prepareHistoryCandidate(history.get()))
        return;
    auto tasks = fileOnly ? ScreenshotExportTasks{} : tasksFor(ExportTrigger::ScreenshotSave);
    if (!scrolling) {
        auto output = selectionImageOutput(tasks);
        saveSelectionWithSystemDialog(std::move(output), std::move(history), std::move(tasks));
        return;
    }
    const QPointer<ScreenshotController> receiver(&owner);
    const auto epoch = m_captureEpoch;
    requestScrollingImageInCapture(
        QString::fromLatin1(kSaveMessageKey),
        [receiver, epoch, history = std::move(history),
         tasks = std::move(tasks)](ScreenshotSelectionImageOutput output) mutable {
            if (!receiver || !receiver->m_impl || receiver->m_impl->m_captureEpoch != epoch ||
                !receiver->m_impl->activeScrollingViewport())
                return;
            receiver->m_impl->saveSelectionWithSystemDialog(std::move(output), std::move(history),
                                                            std::move(tasks));
        });
}

void ScreenshotController::Impl::saveSelectionWithSystemDialog(
    ScreenshotSelectionImageOutput output,
    std::shared_ptr<std::optional<ScreenshotHistoryEntry>> history, ScreenshotExportTasks tasks) {
    if (owner.property("saveDialogOpen").toBool())
        return;
    if (!output.source.isValid()) {
        m_messages->error(
            QString::fromLatin1(kSaveMessageKey),
            QCoreApplication::translate("ScreenshotController",
                                        "The screenshot could not be prepared for saving"));
        return;
    }
    const QPointer<ScreenshotController> receiver(&owner);
    const auto epoch = m_captureEpoch;
    const bool scrolling = activeScrollingViewport().has_value();
    if (scrolling)
        m_scrollingCaptureController->setExportPaused(true);
    rememberKeyboardOwner(QApplication::focusWidget());
    QPointer<ScreenshotOverlayWindow> dialogOwner(keyboardOwnerOverlay());
    const snow_shot::presentation::WindowShortcutManager::InputSuspensionHandle suspension =
        m_windowShortcutManager != nullptr ? m_windowShortcutManager->suspendInput() : 0;
    owner.setProperty("saveDialogOpen", true);
    [[maybe_unused]] const auto interactionGuard =
        makeScopeExit([this, receiver, dialogOwner, suspension, epoch, scrolling]() {
            if (!receiver)
                return;
            owner.setProperty("saveDialogOpen", false);
            if (m_windowShortcutManager != nullptr && suspension != 0) {
                m_windowShortcutManager->resumeInput(suspension);
            }
            if (scrolling && m_captureEpoch == epoch && m_scrollingCaptureController)
                m_scrollingCaptureController->setExportPaused(false);
            restoreKeyboardOwnerQueued(dialogOwner.data());
        });

    const snow_shot::storage::ScreenshotSettings outputSettings;
    const ScreenshotPdfOptions pdf{outputSettings.pdfPage()};
    const auto names = captureExportContext(outputSettings.imageSaveDirectory(),
                                            outputSettings.manualSaveFilenameFormat());
    const auto encoding = snow_shot::presentation::screenshotEncodingOptions(outputSettings);
    const QSize outputSize = output.outputSize();
    const auto supportsFormat = [&](ScreenshotImageFileFormat format) {
        return output.sourceSize.isEmpty() ||
               screenshot_save_export::preflight(
                   output.sourceSize,
                   {outputSize, format, encoding.quality, encoding.compressionLevel})
                   .has_value();
    };
    std::optional<ScreenshotImageFileFormat> formatOverride;
    if (!supportsFormat(
            ScreenshotImageFileService::formatForKey(outputSettings.lastManualSaveFormat()))) {
        formatOverride = ScreenshotImageFileFormat::Png;
    }
    const auto defaults =
        screenshotManualSaveDefaults(QDateTime::currentDateTime(), names, formatOverride);
    QString selectedFilter = defaults.selectedFilter;
    const QString selectedPath = [&] {
#ifdef SNOW_SHOT_CONTROLLER_LIFETIME_TESTS
        if (m_manualSaveDialogForTest)
            return m_manualSaveDialogForTest(defaults.initialPath, &selectedFilter);
#endif
        return QFileDialog::getSaveFileName(
            dialogOwner.data(),
            QCoreApplication::translate("ScreenshotController", "Save screenshot"),
            defaults.initialPath, ScreenshotImageFileService::saveDialogFilter(), &selectedFilter);
    }();
    if (!receiver || m_captureEpoch != epoch || selectedPath.isEmpty()) {
        return;
    }
    const ScreenshotImageFileFormat format =
        ScreenshotImageFileService::formatForDialogSelection(selectedPath, selectedFilter);
    if (!supportsFormat(format)) {
        m_messages->error(QString::fromLatin1(kSaveMessageKey),
                          ScreenshotImageFileService::unsupportedSizeError());
        return;
    }
    static_cast<void>(
        outputSettings.setLastManualSaveFormat(ScreenshotImageFileService::formatKey(format)));
    if (!receiver || m_captureEpoch != epoch)
        return;
    const QString outputPath = ScreenshotImageFileService::normalizedPath(selectedPath, format);
    const std::optional<quint64> exportGeneration = beginImageExport();
    if (!exportGeneration.has_value()) {
        return;
    }
    tasks.deferClipboardPublication();
    playExportShutterSound();
    saveSourceToFile(std::move(output), outputPath, format, pdf, encoding, *exportGeneration,
                     std::move(history), std::move(tasks));
    if (receiver && m_captureEpoch == epoch)
        detachCaptureForExport(ScreenshotCaptureFocusDisposition::RestorePrevious);
}

void ScreenshotController::Impl::saveRecognitionResultWithSystemDialog(
    const ScreenshotRecognitionFileSnapshot& snapshot) {
#if SNOW_SHOT_ENABLE_IMAGE_CONVERSION || SNOW_SHOT_ENABLE_LATEX_RECOGNITION ||                     \
    SNOW_SHOT_ENABLE_QR_RECOGNITION || SNOW_SHOT_ENABLE_TABLE_RECOGNITION
    if (owner.property("saveDialogOpen").toBool() || !m_selection.hasPixelSelection() ||
        !ensureExportFeature() || !prepareCanvasForImageExport())
        return;
#if SNOW_SHOT_ENABLE_DOCUMENT_RECOGNITION
    if (snapshot.document && m_documentSaveJob.isValid())
        return;
#endif
    if (!snapshot.hasContent()) {
        m_messages->error(QString::fromLatin1(kSaveMessageKey),
                          ScreenshotRecognitionFileExport::noResultMessage());
        return;
    }
    rememberKeyboardOwner(QApplication::focusWidget());
    QPointer<ScreenshotOverlayWindow> dialogOwner(keyboardOwnerOverlay());
    const QPointer<ScreenshotController> lifetime(&owner);
    const auto epoch = m_captureEpoch;
    const auto suspension =
        m_windowShortcutManager != nullptr ? m_windowShortcutManager->suspendInput() : 0;
    [[maybe_unused]] const auto interactionGuard =
        makeScopeExit([this, lifetime, dialogOwner, suspension]() {
            if (!lifetime)
                return;
            if (m_windowShortcutManager != nullptr && suspension != 0)
                m_windowShortcutManager->resumeInput(suspension);
            restoreKeyboardOwnerQueued(dialogOwner.data());
        });

    const snow_shot::storage::ScreenshotSettings settings;
    const auto names =
        captureExportContext(settings.imageSaveDirectory(), settings.manualSaveFilenameFormat());
    const QDateTime timestamp = QDateTime::currentDateTime();
    const QString directory = ScreenshotImageFileService::saveDialogDirectory(
        settings.lastManualSaveDirectory(), settings.imageSaveDirectory(), timestamp, names);
    static_cast<void>(QDir().mkpath(directory));
    const QString initialPath = QDir(directory).filePath(snow_shot::storage::composeExportFileName(
        ScreenshotImageFileService::suggestedBaseName(settings.manualSaveFilenameFormat(),
                                                      timestamp, names),
        QLatin1Char('.') + ScreenshotRecognitionFileExport::extension(snapshot.kind)));
    QString selectedFilter;
    QString selectedPath = QFileDialog::getSaveFileName(
        dialogOwner.data(),
        QCoreApplication::translate("ScreenshotController", "Save recognition result"), initialPath,
        ScreenshotRecognitionFileExport::dialogFilter(snapshot.kind), &selectedFilter,
        QFileDialog::DontConfirmOverwrite);
    if (!lifetime || epoch != m_captureEpoch || selectedPath.isEmpty())
        return;
    if (snapshot.document)
        selectedPath =
            ScreenshotRecognitionFileExport::pathForSelectedFilter(selectedPath, selectedFilter);
    const QString primaryPath =
        ScreenshotRecognitionFileExport::normalizedPath(selectedPath, snapshot.kind);
    if (!ScreenshotRecognitionFileExport::confirmOverwrite(
            dialogOwner.data(),
            ScreenshotRecognitionFileExport::outputPaths(primaryPath, snapshot)) ||
        !lifetime || epoch != m_captureEpoch)
        return;
#if SNOW_SHOT_ENABLE_DOCUMENT_RECOGNITION
    if (snapshot.document) {
        static_cast<void>(saveRecognizedDocument(snapshot, primaryPath));
        return;
    }
#endif
    const auto result = ScreenshotRecognitionFileExport::saveToPath(snapshot, primaryPath, true);
    if (!result.succeeded()) {
        m_messages->error(
            QString::fromLatin1(kSaveMessageKey),
            QCoreApplication::translate("ScreenshotController",
                                        "The recognition result could not be saved: %1")
                .arg(result.error));
        return;
    }
    static_cast<void>(settings.setLastManualSaveDirectory(QFileInfo(result.path).absolutePath()));
    detachCaptureForExport(ScreenshotCaptureFocusDisposition::RestorePrevious);
#else
    Q_UNUSED(snapshot)
#endif
}

#if SNOW_SHOT_ENABLE_DOCUMENT_RECOGNITION
CaptureActionStart
ScreenshotController::Impl::saveRecognizedDocument(ScreenshotRecognitionFileSnapshot snapshot,
                                                   QString path,
                                                   std::optional<QString> quickSaveBaseName) {
    if (m_documentSaveJob.isValid())
        return {CaptureActionStart::Consumed};
    const bool manualSave = !quickSaveBaseName;
    const QPointer<ScreenshotController> lifetime(&owner);
    const auto complete = [this, lifetime, epoch = m_captureEpoch,
                           revision = m_selection.changeRevision(),
                           manualSave](const ScreenshotExportTaskResult& result) {
        m_documentSaveJob = {};
        if (m_shuttingDown)
            return;
        if (result.succeeded() && manualSave)
            static_cast<void>(snow_shot::storage::ScreenshotSettings().setLastManualSaveDirectory(
                QFileInfo(result.savedPath).absolutePath()));
        if (!lifetime || epoch != m_captureEpoch || revision != m_selection.changeRevision() ||
            m_interaction.activeTool() != ScreenshotActiveTool::Document)
            return;
        if (result.succeeded()) {
            detachCaptureForExport(ScreenshotCaptureFocusDisposition::RestorePrevious);
        } else if (result.failureStage != ScreenshotExportFailureStage::Cancelled) {
            m_messages->error(
                QString::fromLatin1(kSaveMessageKey),
                QCoreApplication::translate("ScreenshotController",
                                            "The recognition result could not be saved: %1")
                    .arg(result.error));
        }
    };
    m_documentSaveJob = saveRecognitionFile(&owner, std::move(snapshot), std::move(path),
                                            std::move(quickSaveBaseName), complete);
    if (m_documentSaveJob.isValid())
        return {CaptureActionStart::Started};
    complete(ScreenshotExportTaskResult::failure(ScreenshotExportFailureStage::Queue,
                                                 exportQueueFullMessage()));
    return {CaptureActionStart::Consumed};
}
#endif

void ScreenshotController::Impl::saveSelectionWithSnowDialog() {
    const snow_shot::storage::ScreenshotSettings namingSettings;
    const auto names = captureExportContext(namingSettings.imageSaveDirectory(),
                                            namingSettings.manualSaveFilenameFormat());
    if (owner.property("saveDialogOpen").toBool() || !ensureExportFeature() ||
        !prepareCanvasForImageExport(/*preserveTool=*/true))
        return;
    rememberKeyboardOwner(QApplication::focusWidget());
    const QPointer<ScreenshotOverlayWindow> keyboardOwner(keyboardOwnerOverlay());
    const QRectF dialogSelection = dialogSelectionBounds();
    const QPointer<ScreenshotOverlayWindow> dialogOwner(screenshotSelectionDialogOwner(
        m_displaySession, m_geometry, dialogSelection, keyboardOwner));
    if (!dialogOwner)
        return;
    const bool fileOnly = imageAvailability() == ScreenshotImageAvailability::FileOnly;
    auto history = std::make_shared<std::optional<ScreenshotHistoryEntry>>();
    const bool historyEligible = !isScreenshotRecognitionTool(m_interaction.activeTool());
    if (!fileOnly && historyEligible && m_historyService && !prepareHistoryCandidate(history.get()))
        return;
    const auto generation = beginImageExport();
    if (!generation)
        return;
    const auto suspension = m_windowShortcutManager ? m_windowShortcutManager->suspendInput() : 0;
    owner.setProperty("saveDialogOpen", true);
    const QPointer<ScreenshotController> receiver(&owner);
    const auto epoch = m_captureEpoch;
    const auto completed = std::make_shared<bool>(false);
    auto finished = [receiver, keyboardOwner, suspension, completed,
                     generation = *generation](bool saved) {
        if (std::exchange(*completed, true))
            return;
        if (!receiver || !receiver->m_impl)
            return;
        auto& impl = *receiver->m_impl;
        impl.m_cancelSaveDialog = {};
        receiver->setProperty("saveDialogOpen", false);
        if (!saved && impl.m_scrollingCaptureController)
            impl.m_scrollingCaptureController->setExportPaused(false);
        if (!saved)
            static_cast<void>(impl.finishImageExport(generation));
        if (impl.m_windowShortcutManager && suspension)
            impl.m_windowShortcutManager->resumeInput(suspension);
        if (!saved)
            impl.restoreKeyboardOwnerQueued(keyboardOwner);
    };
    m_cancelSaveDialog = [receiver, finished] {
        if (!receiver)
            return;
        if (auto* modal = receiver->findChild<adqt::widgets::AdModal*>(
                QStringLiteral("screenshotSaveAsFileModal")))
            modal->reject();
        finished(false);
    };
    auto open = [receiver, dialogOwner, generation = *generation, epoch, history, finished,
                 completed, names, fileOnly](std::shared_ptr<ScreenshotExportArtifact> artifact,
                                             ScreenshotExportTasks tasks) {
        if (*completed)
            return;
        if (!receiver || !receiver->m_impl || !dialogOwner ||
            receiver->m_impl->m_captureEpoch != epoch) {
            finished(false);
            return;
        }
        artifact->setExportContext(names);
        const bool opened = ScreenshotSaveAsFileDialog::open(
            receiver, dialogOwner, artifact,
            [receiver, generation, epoch, history, artifact](const QString& path) {
                if (!receiver || !receiver->m_impl)
                    return;
                auto& impl = *receiver->m_impl;
                if (impl.m_captureEpoch != epoch || !impl.imageExportCurrent(generation)) {
                    static_cast<void>(impl.finishImageExport(generation));
                    return;
                }
                impl.detachCaptureForExport(ScreenshotCaptureFocusDisposition::RestorePrevious);
                ScreenshotExportTaskResult result;
                result.savedPath = path;
                impl.completeFileSave(std::move(result), generation, history,
                                      snow_shot::storage::CaptureHistorySource::SavedToFile,
                                      artifact);
            },
            finished, receiver->m_impl->m_overlayCoordinator->toolbar(), Qt::ApplicationModal,
            [receiver, tasks, artifact, generation] {
                if (receiver && receiver->m_impl &&
                    receiver->m_impl->imageExportNotificationCurrent(generation)) {
                    receiver->m_impl->playExportShutterSound();
                }
                auto writeTasks = tasks;
                writeTasks.deferClipboardPublication();
                return [receiver, tasks = std::move(writeTasks),
                        artifact](const ScreenshotImageFileSaveResult& saved,
                                  ScreenshotImageFileFormat format) {
                    if (receiver)
                        tasks.run(receiver, artifact,
                                  ScreenshotEncodedExport::fromSave(saved, format));
                };
            },
            tasks.cloud.has_value(),
            fileOnly ? ScreenshotSaveAsFileDialog::ResultActions::FileOnly
                     : ScreenshotSaveAsFileDialog::ResultActions::Standard);
        if (!opened)
            finished(false);
    };
    auto tasks = fileOnly ? ScreenshotExportTasks{} : tasksFor(ExportTrigger::ScreenshotSave);
    if (activeScrollingViewport()) {
        m_scrollingCaptureController->setExportPaused(true);
        requestScrollingImageInCapture(
            QString::fromLatin1(kSaveMessageKey),
            [open, tasks = std::move(tasks)](ScreenshotSelectionImageOutput output) mutable {
                auto artifact = std::move(output).makeArtifact(tasks);
                open(std::move(artifact), std::move(tasks));
            },
            [completed, finished] {
                if (*completed)
                    return false;
                finished(false);
                return true;
            });
    } else if (m_selection.hasPixelSelection()) {
        auto artifact = selectionImageOutput(tasks).makeArtifact(tasks);
        open(std::move(artifact), std::move(tasks));
    } else
        finished(false);
}

void ScreenshotController::Impl::saveSourceToFile(
    ScreenshotSelectionImageOutput output, const QString& outputPath,
    ScreenshotImageFileFormat format, ScreenshotPdfOptions pdf,
    ScreenshotImageEncodingOptions encoding, quint64 generation,
    std::shared_ptr<std::optional<ScreenshotHistoryEntry>> historyCandidate,
    ScreenshotExportTasks tasks) {
    auto artifact = std::move(output).makeArtifact(tasks);
    const QPointer<ScreenshotController> receiver(&owner);
    std::erase_if(m_saveArtifacts, [](const auto& weak) { return weak.expired(); });
    m_saveArtifacts.push_back(artifact);
    const auto complete = [receiver, generation, historyCandidate, artifact, tasks,
                           format](ScreenshotExportTaskResult result) {
        if (!receiver || !receiver->m_impl || !receiver->m_impl->imageExportCurrent(generation))
            return;
        if (result.succeeded())
            tasks.run(receiver, artifact, ScreenshotEncodedExport::fromSave(result, format));
        if (receiver)
            receiver->m_impl->completeFileSave(
                std::move(result), generation, historyCandidate,
                snow_shot::storage::CaptureHistorySource::SavedToFile, artifact);
    };
    if (!artifact->requestSaveToPath(&owner, outputPath, format, encoding, complete, pdf, {},
                                     tasks.cloud.has_value()))
        complete(ScreenshotExportTaskResult::failure(
            ScreenshotExportFailureStage::Queue,
            QCoreApplication::translate("ScreenshotController",
                                        "The screenshot export queue is full")));
}

void ScreenshotController::Impl::completeFileSave(
    ScreenshotExportTaskResult result, quint64 generation,
    std::shared_ptr<std::optional<ScreenshotHistoryEntry>> historyCandidate,
    snow_shot::storage::CaptureHistorySource historySource,
    std::shared_ptr<ScreenshotExportArtifact> artifact, bool manualSave, ActionFeedback feedback) {
    const bool notify = imageExportNotificationCurrent(generation);
    if (!finishImageExport(generation)) {
        return;
    }
    m_exportJob = {};
    if (!result.succeeded() && feedback == ActionFeedback::Capture && notify) {
        m_messages->error(QString::fromLatin1(kSaveMessageKey),
                          QCoreApplication::translate("ScreenshotController",
                                                      "The screenshot could not be saved: %1")
                              .arg(result.error));
        return;
    }
    if (result.succeeded() && historyCandidate != nullptr && historyCandidate->has_value() &&
        !result.image.isNull()) {
        historyCandidate->value().resultImage = std::move(result.image);
    }
    if (result.succeeded()) {
        const snow_shot::storage::ScreenshotSettings settings;
        const QString directory = QFileInfo(result.savedPath).absolutePath();
        if (manualSave && settings.lastManualSaveDirectory() != directory)
            static_cast<void>(settings.setLastManualSaveDirectory(directory));
        publishHistoryResult(std::move(historyCandidate), historySource, std::move(artifact));
    }
}

void ScreenshotController::Impl::publishHistoryResult(
    std::shared_ptr<std::optional<ScreenshotHistoryEntry>> historyCandidate,
    snow_shot::storage::CaptureHistorySource historySource,
    std::shared_ptr<ScreenshotExportArtifact> artifact) {
    if (historyCandidate == nullptr || !historyCandidate->has_value() ||
        m_historyService == nullptr) {
        return;
    }
    historyCandidate->value().source = historySource;
    using snow_shot::storage::CaptureHistoryRepository;
    if (historyCandidate->value().resultImage.has_value() ||
        historyCandidate->value().preparedResultImage.has_value()) {
        const auto& entry = historyCandidate->value();
        const auto size = entry.preparedResultImage ? entry.preparedResultImage->pixelSize()
                                                    : entry.resultImage->size();
        if (CaptureHistoryRepository::supportsImageSize(size))
            m_historyService->commit(std::move(historyCandidate->value()));
        return;
    }
    if (artifact == nullptr || !artifact->isValid()) {
        qWarning("Screenshot history commit skipped because the export artifact is unavailable");
        return;
    }
    const QPointer<ScreenshotController> receiver(&owner);
    auto encoded = [receiver, historyCandidate, artifact](ScreenshotExportEncodingResult result) {
        Q_UNUSED(artifact);
        if (!receiver || !receiver->m_impl || !receiver->m_impl->m_historyService)
            return;
        if (!result.succeeded()) {
            qWarning("Screenshot history PNG encoding failed: %s", qPrintable(result.error));
            return;
        }
        historyCandidate->value().preparedResultImage = std::move(result.image);
        receiver->m_impl->m_historyService->commit(std::move(historyCandidate->value()));
    };
    if (!artifact->requestRowSource(
            &owner, [receiver, artifact, encoded = std::move(encoded)](
                        ScreenshotImageRowSource rows, QString error) mutable {
                if (!receiver)
                    return;
                if (!rows.isValid()) {
                    qWarning("Screenshot history image was unavailable: %s", qPrintable(error));
                    return;
                }
                if (CaptureHistoryRepository::supportsImageSize(rows.size) &&
                    !artifact->requestCanonicalPng(receiver, std::move(encoded))) {
                    qWarning("Screenshot history PNG encoding could not be started");
                }
            })) {
        qWarning("Screenshot history image could not be requested");
    }
}

void ScreenshotController::Impl::cancelCapture() {
    cancelCaptureWithFocus(ScreenshotCaptureFocusDisposition::RestorePrevious);
}

void ScreenshotController::Impl::cancelCaptureWithFocus(ScreenshotCaptureFocusDisposition focus) {
    m_captureWorkflow->cancelCapture(focus);
}

void ScreenshotController::Impl::terminateCapture(ScreenshotCaptureEndReason reason) {
    // Detached exports keep their notification epoch and own their scrolling snapshot.
    if (reason == ScreenshotCaptureEndReason::Cancel)
        ++m_captureEpoch;
    ++m_toolActivationGeneration;
    if (reason == ScreenshotCaptureEndReason::Export && m_scrollingCaptureController)
        m_scrollingCaptureController->detachPendingResultRequest();
    if (m_scrollingCaptureController && m_scrollingCaptureController->active())
        m_scrollingCaptureController->stop(false);
    if (m_overlayInputHandler)
        m_overlayInputHandler->endCaptureSession();
    if (m_autoFilterController)
        m_autoFilterController->resetSession();

    if (reason != ScreenshotCaptureEndReason::Shutdown) {
        cancelLivePinInitialization();
        cancelImageEditingHandoff();
        cancelCloudUpload();
    }
    if (m_shortcutExitConfirmation)
        m_shortcutExitConfirmation->dismiss();
    if (m_copyAfterRecognitionPrompt)
        m_copyAfterRecognitionPrompt->reject();
    // An accepted save owns its completion until the dialog finishes.
    if (reason == ScreenshotCaptureEndReason::Cancel ||
        reason == ScreenshotCaptureEndReason::Restart) {
        if (auto cancel = std::exchange(m_cancelSaveDialog, {}))
            cancel();
    }

    resetPendingCaptureRequest();
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
    if (m_qrController)
        m_qrController->endSession();
#endif
    if (m_ocrController)
        m_ocrController->invalidateSession();

    m_pendingHistoryEditRecordId.clear();
    m_pendingMcpDocument.reset();
    m_mcpOptions = {};
    if (auto done = std::exchange(m_pendingMcpDocumentCompletion, {}))
        done(false);
    if (reason != ScreenshotCaptureEndReason::Shutdown) {
        emit owner.captureActivityChanged(QStringLiteral("selection"), false);
        emit owner.mcpCaptureTerminated();
        scheduleCaptureAvailabilityUpdate();
    }
}

void ScreenshotController::Impl::copySelectionToClipboard() {
    copySelection(true);
}

snow_shot::storage::ScreenshotExportContext
ScreenshotController::Impl::captureExportContext(const QString& directory,
                                                 const QString& filename) const {
    if (!directory.contains(u'{') && !filename.contains(u'{'))
        return {};
    const bool screen = directory.contains(u"{SCREEN}") || filename.contains(u"{SCREEN}");
    const auto fields = snow_shot::storage::screenshotWindowNameFields(directory, filename);
    if (!screen && !fields.any())
        return {};
    const QRect selection = captureBounds();
    snow_shot::storage::ScreenshotExportContext context;
    if (fields.any() && !m_displaySession.hasImageSources()) {
        const auto excluded = m_overlayCoordinator->excludedHwnds(m_displaySession);
        context = screenshotWindowNamesForExport(
            directory, filename, selection, m_displaySession, m_geometry,
            {excluded.constData(), static_cast<size_t>(excluded.size())},
            snow_shot::platform::screenshotWindowNamesAtPoint);
    }
    if (screen) {
        QList<QRect> bounds;
        const auto screens =
            m_displaySession.hasImageSources() ? QList<QScreen*>{} : QGuiApplication::screens();
        m_displaySession.forEachImageSource([&](qsizetype slot, const auto& source) {
            const auto index = screens.indexOf(source.screen);
            const auto number = index < 0 ? slot : index;
            if (number >= bounds.size())
                bounds.resize(number + 1);
            bounds[number] =
                ScreenshotGeometryMapper::displayImageSourceCanvasRect(source).toRect();
        });
        context.screen = screenshotScreenNameForRegion(selection, bounds);
    }
    return context;
}

ScreenshotExportTasks ScreenshotController::Impl::tasksFor(ExportTrigger trigger,
                                                           bool userInitiated) {
    const auto excluded = userInitiated ? snow_shot::storage::ExportTasks{}
                                        : snow_shot::storage::exportTaskRow(trigger).allowed;
    using snow_shot::storage::ScreenshotType;
    const auto viewport = activeScrollingViewport();
    auto tasks = ScreenshotExportTasks::capture(
        trigger, excluded, viewport ? ScreenshotType::Scrolling : ScreenshotType::Normal);
    if (!tasks.selected && !tasks.clipboardFile)
        return tasks;
    tasks.exportContext = captureExportContext(
        tasks.selected.testFlag(ExportTask::AutoSave) ? tasks.directory : QString{},
        tasks.options.filenameFormat);
    const QPointer<ScreenshotController> receiver(&owner);
    tasks.reportError = [receiver](QString error) {
        if (receiver && receiver->m_impl && !receiver->m_impl->m_shuttingDown)
            emit receiver->exportTaskFailed(error);
    };
    if (viewport && tasks.selected.testFlag(ExportTask::Pin)) {
        const auto [screen, fit] = scrollingPinPlacement(*viewport);
        if (screen && fit.valid) {
            tasks.pin = [receiver, screen, fit](auto artifact, const ScreenshotPinTarget& target) {
                return receiver && receiver->m_impl && !receiver->m_impl->m_shuttingDown &&
                       screen &&
                       receiver->m_impl->m_selectionExportUiServices->presentPinnedImageArtifact(
                           std::move(artifact), screen, fit.nativeGeometry, fit.initialWindowSize,
                           {}, target);
            };
        }
    }
    return tasks;
}

void ScreenshotController::Impl::prepareFollowUpPin(ScreenshotExportTasks& tasks,
                                                    std::optional<QRect> recognitionBounds) {
    if (!tasks.selected.testFlag(ExportTask::Pin))
        return;
    const QPointer<ScreenshotController> receiver(&owner);
    const bool editable =
        !recognitionBounds &&
        snow_shot::storage::ScreenshotSettings().keepAnnotationsEditableAfterPinningToScreen();
    std::optional<ScreenshotPinnedSelectionRequest> request;
    if (recognitionBounds) {
        // A recognition image already contains the displayed text and has no drawing layer.
        request = m_exportService->preparePinnedSelection(*recognitionBounds, {});
    } else if (editable && prepareCanvasForImageExport()) {
        request = m_exportService->prepareEditablePinnedSelection(m_selection.pixelSelection(),
                                                                  m_selection.resultStyle());
        if (request) {
            auto render = m_exportService->freezePinnedSelection(*request);
            if (render) {
                tasks.pinSource = std::make_shared<ScreenshotExportArtifact>(
                    ScreenshotExportSource::fromImageLoader(
                        [render = std::move(render)](QObject* target,
                                                     std::function<void(QImage)> ready) {
                            return subscribePinnedImage(render(), target, std::move(ready));
                        }));
            } else {
                request.reset();
            }
        }
    } else if (!editable) {
        request = m_exportService->preparePinnedSelection(m_selection.pixelSelection(),
                                                          m_selection.resultStyle(),
                                                          m_selection.exportLayoutCompaction());
    }
    if (!request)
        return;
    tasks.pin = [receiver, request = std::move(*request)](auto artifact,
                                                          const ScreenshotPinTarget& target) {
        return receiver && receiver->m_impl && !receiver->m_impl->m_shuttingDown &&
               request.screen &&
               receiver->m_impl->m_selectionExportUiServices->presentPinnedArtifact(
                   request, std::move(artifact), {}, {}, target);
    };
}

void ScreenshotController::Impl::publishRecognitionPayload(
    std::unique_ptr<QMimeData> mime, ScreenshotClipboardService::PublicationId publication,
    ScreenshotImageOutputOptions output, bool userInitiated) {
    if (m_shuttingDown || !ScreenshotClipboardService::publicationCurrent(publication))
        return;
    if (mime->hasImage()) {
        if (!output.copy)
            output.copy = m_copies->track(publication);
        if (!output.copy)
            return;
        if (const auto generation = beginImageExport()) {
            playExportShutterSound(userInitiated);
            saveImageForCopy(qvariant_cast<QImage>(mime->imageData()), *generation,
                             std::move(output),
                             snow_shot::storage::CaptureHistorySource::CopiedToClipboard, {});
        }
        return;
    }
    const QPointer<ScreenshotController> receiver(&owner);
    const auto handle = m_clipboardScope.commitMimeData(
        QApplication::clipboard(), &owner, mime.release(),
        [receiver, copy = std::move(output.copy), success = std::move(output.successMessage)](
            const ScreenshotClipboardCommitResult& commit) {
            if (!receiver)
                return;
            auto& impl = *receiver->m_impl;
            if (auto pin = impl.m_copies->finish(copy, commit.publishedRevision)) {
                // A selected translation is text even with image output enabled. Snapshot
                // the confirmed MIME data before feedback can change the clipboard.
                impl.pinClipboardSnapshot(pin);
                if (!receiver)
                    return;
            }
            // A failed native write can itself change the clipboard revision. The commit
            // result already distinguishes this from a superseding publication.
            auto result = ScreenshotActionResult::fromClipboard(commit);
            if (result.succeeded())
                result.detail = success;
            receiver->m_impl->showDesktopActionResult(CaptureAction::Copy, std::move(result));
        },
        publication);
    if (!handle.isValid() && receiver &&
        ScreenshotClipboardService::publicationCurrent(publication))
        showDesktopActionResult(
            CaptureAction::Copy,
            {ActionOutcome::Failed, ScreenshotClipboardCommitResult::writeFailureMessage()});
}

CaptureActionStart ScreenshotController::Impl::copySelection(bool userInitiated,
                                                             ActionFeedback feedback) {
    if (imageAvailability() != ScreenshotImageAvailability::Interactive)
        return {};
    constexpr auto historySource = snow_shot::storage::CaptureHistorySource::CopiedToClipboard;
    if (m_ocrController && m_ocrController->active())
        return copyRecognitionInBackground(CaptureAction::Copy, userInitiated);
    const QPointer<ScreenshotController> exportLifetime(&owner);
    if (!ensureExportFeature() || !m_canvasRuntime.prepareForImageExport() || !exportLifetime)
        return {};
    const bool scrolling = activeScrollingViewport().has_value();
    ScreenshotImageOutputOptions output{.tasks =
                                            tasksFor(ExportTrigger::ScreenshotCopy, userInitiated),
                                        .copy = m_copies->begin(),
                                        .feedback = feedback};
    if (!output.copy)
        return {};
    const bool historyEligible = !isScreenshotRecognitionTool(m_interaction.activeTool());
    if (scrolling) {
        const bool shouldSnapshotHistory =
            historyEligible && m_historyService != nullptr && resetCanvasEditingState();
        auto historyCandidate = std::make_shared<std::optional<ScreenshotHistoryEntry>>();
        if (shouldSnapshotHistory && !prepareHistoryCandidate(historyCandidate.get())) {
            return {};
        }
        const std::optional<quint64> exportGeneration = beginImageExport();
        if (!exportGeneration.has_value()) {
            return {};
        }
        const QPointer<ScreenshotController> receiver(&owner);
        const bool scheduled = requestScrollingImageOutput(
            [receiver, generation = *exportGeneration, output,
             historyCandidate](ScreenshotSelectionImageOutput image) mutable {
                if (receiver.isNull() || receiver->m_impl == nullptr ||
                    !receiver->m_impl->imageExportCurrent(generation)) {
                    return;
                }
                auto artifact = std::move(image).makeArtifact(output.tasks);
                receiver->m_impl->exportArtifact(std::move(artifact), generation, std::move(output),
                                                 historySource, historyCandidate);
            },
            detachedExportFailure(*exportGeneration, scrollingImagePreparationError(), feedback,
                                  output.copy->id));
        if (!scheduled) {
            auto error = scrollingImagePreparationError();
            if (feedback == ActionFeedback::Capture)
                m_messages->error(QString::fromLatin1(kCopyMessageKey), error);
            completeScrollingResultExport(*exportGeneration);
            ScreenshotClipboardService::cancelPublication(output.copy->id);
            return {CaptureActionStart::Rejected, std::move(error)};
        }
        playExportShutterSound(userInitiated);
        detachCaptureForExport(ScreenshotCaptureFocusDisposition::RestorePrevious);
        return {CaptureActionStart::Started};
    }
    output.imageScale = imageExportScale();
    prepareFollowUpPin(output.tasks);
    deactivateRecognition();
    const std::optional<quint64> exportGeneration = beginImageExport();
    if (!exportGeneration.has_value()) {
        return {};
    }
    const bool shouldSnapshotHistory =
        historyEligible && m_historyService != nullptr && resetCanvasEditingState();
    auto historyCandidate = std::make_shared<std::optional<ScreenshotHistoryEntry>>();
    const auto placement = m_exportService->prepareClipboardPlacement(
        m_selection.pixelSelection(), m_selection.resultStyle(),
        m_selection.exportLayoutCompaction());
    auto frozen = m_exportService->freezeSelectionResult(m_selection.pixelSelection(),
                                                         m_selection.resultStyle(),
                                                         m_selection.exportLayoutCompaction());
    const QPointer<ScreenshotController> receiver(&owner);
    const bool scheduled =
        frozen.load && frozen.load(&owner, [receiver, generation = *exportGeneration, output,
                                            historyCandidate, placement,
                                            appearance = screenshotSelectionClipboardAppearance(
                                                std::move(frozen.frame))](QImage image) mutable {
            if (receiver && receiver->m_impl && receiver->m_impl->imageExportCurrent(generation))
                receiver->m_impl->saveImageForCopy(std::move(image), generation, std::move(output),
                                                   historySource, historyCandidate, placement,
                                                   std::move(appearance));
        });
    if (!scheduled) {
        static_cast<void>(finishImageExport(*exportGeneration));
        qWarning("Failed to schedule screenshot clipboard export");
        ScreenshotClipboardService::cancelPublication(output.copy->id);
        if (feedback == ActionFeedback::Capture)
            m_captureWorkflow->cancelCapture();
        return {
            CaptureActionStart::Rejected,
            QCoreApplication::translate("ScreenshotController",
                                        "The screenshot clipboard operation could not be started")};
    }
    if (shouldSnapshotHistory && !prepareHistoryCandidate(historyCandidate.get())) {
        static_cast<void>(finishImageExport(*exportGeneration));
        ScreenshotClipboardService::cancelPublication(output.copy->id);
        if (feedback == ActionFeedback::Capture)
            m_captureWorkflow->cancelCapture();
        return {};
    }
    playExportShutterSound(userInitiated);
    detachCaptureForExport(ScreenshotCaptureFocusDisposition::RestorePrevious);
    return {CaptureActionStart::Started};
}

void ScreenshotController::Impl::saveImageForCopy(
    QImage image, quint64 generation, ScreenshotImageOutputOptions output,
    snow_shot::storage::CaptureHistorySource historySource,
    std::shared_ptr<std::optional<ScreenshotHistoryEntry>> historyCandidate,
    std::optional<ScreenshotClipboardPlacement> placement,
    std::optional<ScreenshotClipboardAppearance> appearance) {
    ScreenshotSelectionImageOutput imageOutput{
        ScreenshotExportSource::fromImage(std::move(image), std::move(placement),
                                          std::move(appearance)),
        output.imageScale};
    auto artifact = std::move(imageOutput).makeArtifact(output.tasks);
    exportArtifact(std::move(artifact), generation, std::move(output), historySource,
                   std::move(historyCandidate));
}

void ScreenshotController::Impl::exportArtifact(
    std::shared_ptr<ScreenshotExportArtifact> artifact, quint64 generation,
    ScreenshotImageOutputOptions output, snow_shot::storage::CaptureHistorySource historySource,
    std::shared_ptr<std::optional<ScreenshotHistoryEntry>> historyCandidate) {
    artifact->setExportContext(output.tasks.exportContext);
    const QPointer<ScreenshotController> receiver(&owner);
    std::erase_if(m_saveArtifacts, [](const auto& weak) { return weak.expired(); });
    m_saveArtifacts.push_back(artifact);
    const auto complete = [receiver, generation, historyCandidate, historySource, artifact,
                           copy = output.copy, tasks = output.tasks, feedback = output.feedback,
                           successMessage =
                               output.successMessage](ScreenshotCopyTracker::Result completed) {
        if (!receiver || !receiver->m_impl || !receiver->m_impl->imageExportCurrent(generation))
            return;
        auto& impl = *receiver->m_impl;
        auto manualPin = impl.m_copies->finish(copy, completed.publishedRevision);
        auto& result = completed.action;
        if (result.outcome == ActionOutcome::Failed && result.detail.isEmpty())
            result.detail = ScreenshotClipboardCommitResult::writeFailureMessage();
        const bool success = result.succeeded();
        const bool reportInCapture =
            feedback == ActionFeedback::Capture && impl.imageExportNotificationCurrent(generation);
        if (feedback == ActionFeedback::Desktop) {
            if (success && !successMessage.isEmpty())
                result.detail = successMessage;
            impl.showDesktopActionResult(CaptureAction::Copy, result);
        }
        if (!receiver)
            return;
        impl.completeCopyExport(success, generation, historySource, historyCandidate, artifact);
        if (!receiver)
            return;
        if (success)
            tasks.run(receiver, artifact, std::move(completed.file), {}, std::move(manualPin));
        else if (reportInCapture && result.outcome == ActionOutcome::Failed &&
                 !result.detail.isEmpty())
            impl.m_messages->error(QString::fromLatin1(kCopyMessageKey), result.detail);
    };
    if (!output.copy->publish(receiver, m_clipboardScope, artifact, output.tasks.copyOptions(),
                              output.tasks.requestedAt, complete))
        complete({{ActionOutcome::Failed,
                   QCoreApplication::translate(
                       "ScreenshotController",
                       "The screenshot clipboard operation could not be started")}});
}

void ScreenshotController::Impl::completeCopyExport(
    bool success, quint64 generation, snow_shot::storage::CaptureHistorySource historySource,
    std::shared_ptr<std::optional<ScreenshotHistoryEntry>> historyCandidate,
    std::shared_ptr<ScreenshotExportArtifact> artifact) {
    if (!finishImageExport(generation)) {
        return;
    }
    m_exportJob = {};
    if (success) {
        publishHistoryResult(std::move(historyCandidate), historySource, std::move(artifact));
    }
}

bool ScreenshotController::Impl::prepareCanvasForImageExport(bool preserveTool) {
    const QPointer<ScreenshotController> lifetime(&owner);
    return imageAvailability() != ScreenshotImageAvailability::Preparing &&
           m_canvasRuntime.prepareForImageExport() && lifetime &&
           resetCanvasEditingState(preserveTool);
}

bool ScreenshotController::Impl::resetCanvasEditingState(bool preserveTool) {
    SNOW_SHOT_PIN_PERF_SCOPE("controller.reset_canvas_editing_state");
    SNOW_SHOT_PIN_PERF_MILESTONE("controller.reset_canvas_editing_state.enter");
    const bool reset = m_overlayCoordinator != nullptr &&
                       m_overlayCoordinator->resetEditingState(m_displaySession, preserveTool);
    SNOW_SHOT_PIN_PERF_MILESTONE("controller.reset_canvas_editing_state.exit");
    return reset;
}

bool ScreenshotController::Impl::prepareHistoryCandidate(
    std::optional<ScreenshotHistoryEntry>* candidate) {
    SNOW_SHOT_PIN_PERF_SCOPE("controller.history_snapshot");
    SNOW_SHOT_PIN_PERF_MILESTONE("controller.history_snapshot.enter");
    if (candidate == nullptr) {
        SNOW_SHOT_PIN_PERF_MILESTONE("controller.history_snapshot.exit");
        return true;
    }
    candidate->reset();
    if (m_historyService == nullptr) {
        SNOW_SHOT_PIN_PERF_MILESTONE("controller.history_snapshot.exit");
        return true;
    }
    *candidate = m_historyService->snapshotCurrent(true, activeScrollingViewport());
    SNOW_SHOT_PIN_PERF_MILESTONE("controller.history_snapshot.exit");
    return true;
}

void ScreenshotController::Impl::startScreenRecording() {
    snow_shot::presentation::recording::startScreenshotRecording(
        captureBounds(), m_geometry.canvasOrigin(),
        {owner, [this]() { return ensureRecordingFeature(); },
         [this]() {
             const QPointer<ScreenshotController> lifetime(&owner);
             m_recordingTransition = true;
             emit owner.captureActivityChanged(QStringLiteral("recording-transition"), true);
             if (lifetime)
                 m_captureWorkflow->cancelCapture(ScreenshotCaptureFocusDisposition::KeepCurrent);
         },
         [this](const QRect& recordingRegion) {
             const QPointer<ScreenshotController> lifetime(&owner);
             m_screenRecordingController->open(recordingRegion);
             if (!lifetime)
                 return;
             m_recordingTransition = false;
             scheduleCaptureAvailabilityUpdate();
             emit owner.captureActivityChanged(QStringLiteral("recording-transition"), false);
         }});
}

void ScreenshotController::Impl::setShapeStyleFromToolbar(const SnowCanvasShapeStyle& style,
                                                          quint32 properties,
                                                          SnowCanvasShapeKind kind) {
    m_toolCommandWorkflow->setShapeStyleFromToolbar(style, properties, kind);
}

void ScreenshotController::Impl::setWatermarkConfigFromToolbar(
    const SnowCanvasWatermarkConfig& config) {
    m_toolCommandWorkflow->setWatermarkConfigFromToolbar(config);
}

void ScreenshotController::Impl::setSpotlightConfigFromToolbar(
    const SnowCanvasSpotlightConfig& config) {
    m_toolCommandWorkflow->setSpotlightConfigFromToolbar(config);
}

void ScreenshotController::Impl::previewSpotlightFromToolbar(
    const SnowCanvasSpotlightConfig& config) {
    m_overlayCoordinator->previewSpotlightConfig(m_displaySession, config);
}

void ScreenshotController::Impl::previewWatermarkFromToolbar(
    const SnowCanvasWatermarkConfig& config) {
    m_overlayCoordinator->previewWatermarkConfig(m_displaySession, config);
}

void ScreenshotController::Impl::setFilterStyleFromToolbar(const SnowCanvasFilterStyle& style,
                                                           quint32 properties) {
    m_toolCommandWorkflow->setFilterStyleFromToolbar(style, properties);
}

void ScreenshotController::Impl::setTextStyleFromToolbar(const SnowCanvasTextStyle& style,
                                                         quint32 properties) {
    m_toolCommandWorkflow->setTextStyleFromToolbar(style, properties);
}

void ScreenshotController::Impl::setSequenceNumberStyleFromToolbar(
    const SnowCanvasSerialNumberStyle& style) {
    m_toolCommandWorkflow->setSequenceNumberStyleFromToolbar(style);
}

void ScreenshotController::Impl::setSequenceNumberStyleFromToolbar(
    const SnowCanvasSerialNumberStyle& style, quint32 properties) {
    m_toolCommandWorkflow->setSequenceNumberStyleFromToolbar(style, properties);
}

void ScreenshotController::Impl::decrementSelectedSequenceNumbers() {
    m_toolCommandWorkflow->decrementSelectedSequenceNumbers();
}

void ScreenshotController::Impl::incrementSelectedSequenceNumbers() {
    m_toolCommandWorkflow->incrementSelectedSequenceNumbers();
}

void ScreenshotController::Impl::createTextForSelectedSequenceNumber() {
    m_toolCommandWorkflow->createTextForSelectedSequenceNumber();
}

void ScreenshotController::Impl::repositionToolbarForContentChange() {
    m_selectionEditWorkflow->repositionToolbarForContentChange();
}

void ScreenshotController::Impl::repositionToolbarForPresentationChange() {
    m_presentationServices->moveToolbar();
}

void ScreenshotController::Impl::toggleSelectionAspectRatioLockFromToolbar() {
    m_selectionEditWorkflow->toggleSelectionAspectRatioLockFromToolbar();
}

void ScreenshotController::Impl::setSelectionAspectRatioPresetFromToolbar(
    ScreenshotSelectionAspectRatioPreset preset) {
    m_selectionEditWorkflow->setSelectionAspectRatioPresetFromToolbar(preset);
}

ScreenshotSelectionToolbarQuickSets
ScreenshotController::Impl::selectionQuickSetsForToolbar() const {
    ScreenshotSelectionToolbarQuickSets quickSets;
    if (m_selectionSettings == nullptr) {
        return quickSets;
    }
    const QRect bounds =
        ScreenshotHalfOpenRect::fromRectF(m_geometry.canvasBounds()).toAlignedQRect();
    if (bounds.isEmpty()) {
        return quickSets;
    }
    if (m_historyService != nullptr) {
        quickSets.previous = m_historyService->latestSelectionParams(selectionRestoreTarget());
    }
    quickSets.presets = sanitizeScreenshotSelectionPresets(m_selectionSettings->presets(), bounds);
    return quickSets;
}

void ScreenshotController::Impl::applySelectionParamsFromToolbar(
    const ScreenshotSelectionParams& params) {
    m_selectionEditWorkflow->applySelectionParamsFromToolbar(params);
}

void ScreenshotController::Impl::setSelectionToolbarPopupVisible(bool visible) {
    if (m_windowShortcutManager == nullptr) {
        return;
    }
    if (visible) {
        if (m_selectionToolbarPopupInputSuspension == 0) {
            m_selectionToolbarPopupInputSuspension = m_windowShortcutManager->suspendInput();
        }
        return;
    }
    const auto suspension = std::exchange(m_selectionToolbarPopupInputSuspension, 0);
    if (suspension == 0) {
        return;
    }
    // Keep the closing key press inside the popup interaction. The shared popup
    // host closes tool windows before screenshot shortcuts see the same event.
    auto* manager = m_windowShortcutManager.get();
    QTimer::singleShot(0, manager, [manager, suspension]() { manager->resumeInput(suspension); });
}

void ScreenshotController::Impl::openSelectionResizeModalFromToolbar() {
    m_selectionEditWorkflow->openSelectionResizeModalFromToolbar();
}

void ScreenshotController::Impl::hideColorPickersForScreenshotUi() {
    m_selectionEditWorkflow->hideColorPickersForScreenshotUi();
}

void ScreenshotController::Impl::updateGuideLinesForScreenshotUi(const QPoint& globalPosition) {
    if (m_interaction.inactive()) {
        return;
    }
    auto* overlay = m_displaySession.overlayForDisplay(
        m_geometry.displayForLogicalPoint(m_displaySession, globalPosition));
    if (overlay)
        m_presentationServices->updatePointerPresentation(
            overlay, overlay->canvasLocalPosition(globalPosition));
}

QPoint
ScreenshotController::Impl::canvasColorPhysicalPositionAt(ScreenshotOverlayWindow* overlay,
                                                          const QPointF& localPosition) const {
    const QPointF canvasPosition =
        m_geometry.canvasPositionForOverlayLocalPoint(m_displaySession, overlay, localPosition);
    return m_geometry.physicalPositionForCanvasPoint(m_displaySession, canvasPosition);
}

QImage
ScreenshotController::Impl::canvasColorPreviewAtPhysicalPoint(ScreenshotOverlayWindow* overlay,
                                                              const QPoint& physicalPosition) {
    const CapturedDisplayModel* display = m_geometry.displayForOverlay(m_displaySession, overlay);
    SnowCanvasWidget* canvas = overlay != nullptr ? overlay->canvas() : nullptr;
    if (display == nullptr || canvas == nullptr ||
        !display->physicalRect.contains(physicalPosition) ||
        !m_canvasColorSampler.ensureContentSnapshot(*canvas, display->physicalRect)) {
        return {};
    }
    return m_canvasColorSampler.previewAtPhysicalPoint(physicalPosition);
}

void ScreenshotController::Impl::updateCanvasColorSamplingPreview(ScreenshotOverlayWindow* overlay,
                                                                  const QPointF& localPosition) {
    updateCanvasColorSamplingPreviewAtPhysicalPoint(
        overlay, canvasColorPhysicalPositionAt(overlay, localPosition));
}

void ScreenshotController::Impl::updateCanvasColorSamplingPreviewAtPhysicalPoint(
    ScreenshotOverlayWindow* overlay, const QPoint& physicalPosition) {
    if (m_canvasColorSampling == nullptr || !m_canvasColorSampling->active()) {
        return;
    }
    const CapturedDisplayModel* display = m_geometry.displayForOverlay(m_displaySession, overlay);
    const QImage preview = canvasColorPreviewAtPhysicalPoint(overlay, physicalPosition);
    if (preview.isNull()) {
        return;
    }
    const QPoint globalLogicalPosition =
        display != nullptr
            ? m_geometry.logicalPositionForPhysicalPoint(*display, physicalPosition).toPoint()
            : QCursor::pos();
    m_canvasColorSampling->updatePreview(preview, globalLogicalPosition);
}

void ScreenshotController::Impl::setCanvasColorSamplingActive(bool enabled) {
    if (m_presentationServices)
        m_presentationServices->setCanvasColorSamplingActive(enabled);
    setCanvasColorSamplingShortcutScope(enabled);
    if (enabled && !m_canvasColorSamplingCursorOverridden) {
        QApplication::setOverrideCursor(ScreenshotCanvasColorSamplerWindow::samplingCursor());
        m_canvasColorSamplingCursorOverridden = true;
        return;
    }
    if (!enabled && m_canvasColorSamplingCursorOverridden) {
        QApplication::restoreOverrideCursor();
        m_canvasColorSamplingCursorOverridden = false;
    }
    if (!enabled && m_presentationServices != nullptr) {
        m_presentationServices->updateOverlayCursors();
    }
}

void ScreenshotController::Impl::setCanvasColorSamplingShortcutScope(bool enabled) {
    if (m_windowShortcutManager == nullptr || m_overlayCoordinator == nullptr) {
        return;
    }
    ScreenshotToolbarWindow* toolbar = m_overlayCoordinator->toolbar();
    if (toolbar == nullptr) {
        return;
    }
    if (enabled) {
        m_windowShortcutManager->addScopeWindow(toolbar);
    } else {
        m_windowShortcutManager->removeScopeWindow(toolbar);
    }
}

void ScreenshotController::Impl::clearCanvasColorSampling() {
    m_canvasColorSampler.reset();
    if (m_overlayInputHandler != nullptr) {
        m_overlayInputHandler->cancelCanvasColorSampling();
    }
    if (m_canvasColorSampling != nullptr) {
        m_canvasColorSampling->end();
    }
    setCanvasColorSamplingActive(false);
}

void ScreenshotController::Impl::beginCanvasColorSampling(adqt::widgets::AdColorPicker* picker) {
    if (picker == nullptr || m_overlayInputHandler == nullptr || m_interaction.scrollingCapture()) {
        return;
    }
    if (!ensureCanvasSamplingUi()) {
        return;
    }

    clearCanvasColorSampling();
    setCanvasColorSamplingActive(true);
    m_canvasColorSampling->begin(picker, [this]() { clearCanvasColorSampling(); });
    m_overlayInputHandler->armCanvasColorSampling();
    const std::optional<QPoint> physicalPosition =
        m_physicalCursor != nullptr ? m_physicalCursor->position() : std::nullopt;
    if (physicalPosition.has_value()) {
        const CapturedDisplayModel* display =
#ifdef Q_OS_MACOS
            m_geometry.displayForLogicalPoint(
                m_displaySession, m_physicalCursor->logicalPosition().value_or(QCursor::pos()));
#else
            m_geometry.displayForPhysicalPoint(m_displaySession, *physicalPosition);
#endif
        if (ScreenshotOverlayWindow* overlay = m_displaySession.overlayForDisplay(display)) {
            updateCanvasColorSamplingPreviewAtPhysicalPoint(overlay, *physicalPosition);
        }
    } else if (ScreenshotOverlayWindow* overlay = overlayUnderCursor()) {
        updateCanvasColorSamplingPreview(overlay, overlay->canvasLocalPosition(QCursor::pos()));
    }
}

void ScreenshotController::Impl::adjustSelectionFromToolbar(int minDx, int minDy, int maxDx,
                                                            int maxDy) {
    m_selectionEditWorkflow->adjustSelectionFromToolbar(minDx, minDy, maxDx, maxDy);
}

void ScreenshotController::Impl::setSelectionCornerRadiusFromToolbar(int radius) {
    m_selectionEditWorkflow->setSelectionCornerRadiusFromToolbar(radius);
}

void ScreenshotController::Impl::setSelectionEffectWidthFromToolbar(int effectWidth) {
    m_selectionEditWorkflow->setSelectionEffectWidthFromToolbar(effectWidth);
}

void ScreenshotController::Impl::endGlobalMouseDrag() {
    const quint64 id = m_globalMouseDrag.id();
    m_globalMouseDrag.reset();
    if (m_overlayInputHandler) {
        m_overlayInputHandler->setExternalDragActive(false);
    }
    if (id != 0) {
        emit owner.globalMouseCaptureEnded(id);
    }
}

QPointF ScreenshotController::Impl::globalMouseCanvasPosition(const QPointF& point) const {
    if (m_globalMouseDrag.coordinateSpace() ==
        snow_shot::presentation::GlobalMouseCoordinateSpace::DesktopPoints) {
        bool points = false;
        m_displaySession.forEachActiveDisplay([&](qsizetype, const CapturedDisplayModel& display) {
            points |= display.canvasUsesPoints;
        });
        if (points)
            return point - m_geometry.canvasOrigin();
    }
    const QPointF physical =
        m_globalMouseDrag.coordinateSpace() ==
                snow_shot::presentation::GlobalMouseCoordinateSpace::DesktopPoints
            ? m_geometry.physicalPositionForLogicalPoint(m_displaySession, point)
            : point;
    return m_geometry.canvasPositionForPhysicalPoint(m_displaySession, physical);
}

void ScreenshotController::Impl::prepareGlobalMouseSelection() {
    const auto id = m_globalMouseDrag.id();
    if (!id)
        return;
    const QPointer<ScreenshotController> lifetime(&owner);
    emit owner.globalMouseSampleRequested(id, true);
    if (!lifetime || m_globalMouseDrag.id() != id)
        return;
    m_globalMouseDrag.setReady();
    const QPointF end = globalMouseCanvasPosition(m_globalMouseDrag.end());
    updateGlobalMousePointer(end);
    m_overlayInputHandler->beginExternalSelectionDrag(
        globalMouseCanvasPosition(m_globalMouseDrag.start()), end);
    if (lifetime && m_globalMouseDrag.id() == id)
        finishGlobalMouseDragIfReleased(m_pendingCaptureCommand.invocation.directExport);
}

void ScreenshotController::Impl::updateGlobalMousePointer(const QPointF& end) {
    if (const auto* display = m_geometry.displayForCanvasPoint(m_displaySession, end)) {
        if (auto* overlay = m_displaySession.overlayForDisplay(display)) {
            const QPointF local = m_geometry.logicalPositionForCanvasPoint(*display, end) -
                                  overlay->captureGeometry().topLeft();
            m_presentationServices->updatePointerPresentation(overlay, local);
        }
    }
}

void ScreenshotController::Impl::applyGlobalMouseDrag() {
    const QPointF end = globalMouseCanvasPosition(m_globalMouseDrag.end());
    updateGlobalMousePointer(end);
    m_overlayInputHandler->updateExternalSelectionDrag(end);
}

void ScreenshotController::Impl::finishGlobalMouseDragIfReleased(bool finishReleased) {
    if (!m_globalMouseDrag.released())
        return;
    if (!m_selection.hasPixelSelection()) {
        cancelCapture();
        return;
    }
    if (finishReleased) {
        const QPointer<ScreenshotController> lifetime(&owner);
        const quint64 session = m_captureState.sessionId;
        m_interaction.finishDrag();
        endGlobalMouseDrag();
        if (lifetime && m_captureState.sessionId == session && !m_interaction.inactive())
            m_overlayInputHandler->confirmSelection();
    }
}

void ScreenshotController::Impl::invalidateDelayedCapture() {
    m_delayedCapture.invalidate();
}

void ScreenshotController::Impl::resetPendingCaptureRequest() {
    endGlobalMouseDrag();
    invalidateDelayedCapture();
    m_pendingCaptureCommand = {};
    m_ocrTranslateAfterRecognition = false;
}

void ScreenshotController::Impl::scheduleIdleCheck() {
    if (m_shuttingDown || std::exchange(m_idleCheckScheduled, true))
        return;
    QTimer::singleShot(0, &owner, [this] {
        m_idleCheckScheduled = false;
        if (owner.captureIdle()) {
            m_deferredPresentation.resume();
            emit owner.captureIdleAvailable();
        }
    });
}

void ScreenshotController::Impl::scheduleCaptureAvailabilityUpdate() {
    scheduleIdleCheck();
    // Publish live admission after callers finish unwinding. A captured idle snapshot could
    // reopen input after a newer session or suspension; inline observers could replace it
    // before the original caller has finished its failure cleanup.
    QTimer::singleShot(0, &owner,
                       [this] { emit owner.captureAvailabilityChanged(canBeginCapture()); });
}

bool ScreenshotController::Impl::canBeginCapture(bool includeCaptureSuspension,
                                                 bool includePreparation) const {
    if (m_shuttingDown || m_recordingTransition || (includePreparation && m_capturePreparing) ||
        (includeCaptureSuspension && m_captureWorkflow && m_captureWorkflow->captureSuspended()) ||
        m_captureState.captureInProgress || !m_interaction.inactive() || !m_captureState.idle()) {
        return false;
    }
    return m_captureWorkflow != nullptr;
}

std::function<void()> ScreenshotController::Impl::beginSelectionCaptureActivity() {
    const QPointer<ScreenshotController> lifetime(&owner);
    const auto prepare = m_prepareCaptureAcquisition;
    auto beforeAcquisition = prepare ? prepare() : std::function<void()>{};
    if (lifetime)
        emit owner.captureActivityChanged(QStringLiteral("selection"), true);
    return beforeAcquisition;
}

void ScreenshotController::Impl::restoreSelectionPreferences() {
    m_selection.setLayoutCompaction(m_selectionSettings->layoutCompaction());
    m_selection.setBackgroundOpacityPercent(m_selectionSettings->backgroundOpacityPercent());
    m_selection.setBackgroundBlurPercent(m_selectionSettings->backgroundBlurPercent());
    m_selection.setRegionType(m_selectionSettings->regionType());
    static_cast<void>(m_selection.setCornerRadius(m_selectionSettings->cornerRadius()));
    static_cast<void>(m_selection.setShadowWidth(m_selectionSettings->shadowWidth()));
    m_selection.setShadowColor(m_selectionSettings->shadowColor());
    m_selection.setBorderType(m_selectionSettings->borderType());
    m_selection.setBorderWidth(m_selectionSettings->borderWidth());
    m_selection.setBorderColor(m_selectionSettings->borderColor());
    m_selection.setEffectOffsets(m_selectionSettings->shadowOffset(),
                                 m_selectionSettings->borderOffset());
    static_cast<void>(
        m_selection.setAspectRatioPreset(m_selectionSettings->aspectRatioPreset(), {},
                                         snow_shot::presentation::kScreenshotSelectionMinimumSize));
    static_cast<void>(m_selection.setAspectRatioLockEnabled(
        m_selectionSettings->aspectRatioLocked(),
        snow_shot::presentation::kScreenshotSelectionMinimumSize));
}

void ScreenshotController::Impl::setPendingSelectionAction(PendingSelectionAction action,
                                                           CaptureOrigin origin) {
    const auto* command = snow_shot::presentation::captureCommandForPendingAction(action);
    m_pendingCaptureCommand =
        command ? PendingCaptureCommand{command,
                                        commandInvocation(*command, origin,
                                                          action == CaptureAction::RecognizeText)}
                : PendingCaptureCommand{};
}

CaptureCommandInvocation
ScreenshotController::Impl::commandInvocation(const ScreenshotCaptureCommand& command,
                                              CaptureOrigin origin, bool quickOcr) const {
    CaptureCommandInvocation invocation;
    const bool recognize = command.pending == CaptureAction::RecognizeText;
    invocation.quickOcr = quickOcr && recognize;
    const auto followUp =
        recognize ? snow_shot::storage::ScreenshotSettings().autoExecuteAfterTextRecognition()
                  : QString{};
    invocation.directExport = snow_shot::presentation::captureCommandExportsSelection(
        command.pending, followUp, invocation.quickOcr);
    if (!command.supportsSilentExecution || !m_mcpOptions.isEmpty() ||
        origin == CaptureOrigin::Other)
        return invocation;
    const snow_shot::storage::SilentExecutionSettings settings;
    if (snow_shot::presentation::shouldExecuteScreenshotCommandSilently(
            command, origin, settings.scenarios(), settings.excludedActions()))
        invocation.feedback = ActionFeedback::Desktop;
    return invocation;
}

ScreenshotCaptureWorkflow::PresentationMode
ScreenshotController::Impl::capturePresentation(CaptureOrigin origin) const {
    using Mode = ScreenshotCaptureWorkflow::PresentationMode;
    if (!m_mcpOptions.isEmpty())
        return m_mcpOptions.value(QStringLiteral("presentation")).toString() == u"silent"
                   ? Mode::Silent
                   : Mode::Visible;

    const auto& [command, invocation] = m_pendingCaptureCommand;
    const snow_shot::storage::SilentExecutionSettings settings;
    if (!command || !invocation.directExport || !settings.minimalMode())
        return Mode::Visible;
    if (invocation.feedback == ActionFeedback::Desktop)
        return Mode::Minimal;

    // Direct and automatic OCR copies always run in the background.
    if (!m_pendingCaptureCommand.copiesRecognizedText() ||
        !snow_shot::presentation::matchesSilentExecutionOrigin(origin, settings.scenarios()))
        return Mode::Visible;
    const auto* copy = snow_shot::presentation::captureCommandForPendingAction(
        CaptureAction::RecognizeTextAndCopy);
    return settings.excludedActions().contains(copy->shortcut) ? Mode::Visible : Mode::Minimal;
}

void ScreenshotController::Impl::showDesktopActionResult(CaptureAction action,
                                                         ScreenshotActionResult result) {
    if (m_shuttingDown ||
        (result.outcome != ActionOutcome::Succeeded && result.outcome != ActionOutcome::Failed))
        return;
    if (result.detail.isEmpty())
        result.detail = captureActionMessage(action, result.succeeded());
    showSilentResult(result.succeeded(), std::move(result.detail));
}

CaptureActionStart ScreenshotController::Impl::copyRecognitionInBackground(CaptureAction action,
                                                                           bool userInitiated) {
    if (m_interaction.inactive() || !ensureRecognitionFeature())
        return {};
    const auto publication =
        ScreenshotClipboardService::reservePublication(QApplication::clipboard());
    const bool manual = action == CaptureAction::Copy;
    const bool translate = action != CaptureAction::RecognizeText &&
                           (m_ocrController->translationRequested() ||
                            (m_ocrTranslateAfterRecognition &&
                             m_interaction.activeTool() == ScreenshotActiveTool::TextTranslation));
    const auto mode = manual ? m_ocrController->mode() : ScreenshotRecognitionMode::Text;
    const auto messages = recognitionCopyMessages(mode, translate);
    const QPointer<ScreenshotController> lifetime(&owner);
    const auto sessionId = m_captureState.sessionId;
    ScreenshotImageOutputOptions output;
    output.feedback = ActionFeedback::Desktop;
    output.successMessage = messages.success;
    QString error;
    auto background = m_ocrController->takeCopySession(
        manual ? ScreenshotRecognitionCopy::Result : ScreenshotRecognitionCopy::SourceText,
        translate, publication, error);
    if (!lifetime || sessionId != m_captureState.sessionId) {
        ScreenshotClipboardService::cancelPublication(publication);
        return {CaptureActionStart::Consumed};
    }
    if (background && manual && translate) {
        output.copy = m_copies->track(publication);
        if (background->detachedCopyProducesImage() && ensureExportFeature()) {
            output.tasks = tasksFor(ExportTrigger::ScreenshotCopy, userInitiated);
            prepareFollowUpPin(output.tasks, m_selection.pixelSelection());
        }
    }
    // Own the job before teardown, which can synchronously start another screenshot.
    const QPointer<ScreenshotRecognitionSessionController> session(background.release());
    if (session) {
        session->setParent(&owner);
        m_backgroundCopies.insert(session);
        QObject::connect(session, &QObject::destroyed, &owner,
                         [this](QObject* job) { m_backgroundCopies.remove(job); });
    }
    detachCaptureForExport(ScreenshotCaptureFocusDisposition::RestorePrevious);
    if (!lifetime)
        return {CaptureActionStart::Consumed};
    if (!session) {
        if (ScreenshotClipboardService::publicationCurrent(publication))
            showDesktopActionResult(action, {ActionOutcome::Failed, std::move(error)});
        return {CaptureActionStart::Consumed};
    }
    session->prepareBackgroundCopy(
        [session, lifetime, publication, output = std::move(output), empty = messages.empty,
         userInitiated](std::unique_ptr<QMimeData> mime, QString reason) mutable {
            if (session)
                session->deleteLater();
            if (!lifetime || !ScreenshotClipboardService::publicationCurrent(publication))
                return;
            auto& impl = *lifetime->m_impl;
            if (!mime) {
                impl.showDesktopActionResult(
                    CaptureAction::Copy,
                    {ActionOutcome::Failed, reason.isEmpty() ? empty : std::move(reason)});
                return;
            }
            impl.publishRecognitionPayload(std::move(mime), publication, std::move(output),
                                           userInitiated);
        });
    return {CaptureActionStart::Started};
}

bool ScreenshotController::Impl::beginCapture(
    CaptureStartOptions options, snow_shot::presentation::FirstPresentation completion) {
    const auto& [action, mode, origin, historyRecordId] = options;
    if (!canBeginCapture())
        return false;
    const QPointer<ScreenshotController> lifetime(&owner);
    // Closing a blocker and publishing activity can run arbitrary synchronous observers.
    // Reserve preparation so a nested request cannot dismiss the same blocker or start a
    // competing session. The reservation is also visible to transition/trim admission.
    m_capturePreparing = true;
    const auto preparation = makeScopeExit([this, lifetime] {
        if (!lifetime)
            return;
        m_capturePreparing = false;
        scheduleCaptureAvailabilityUpdate();
    });
#ifdef Q_OS_MACOS
    if (m_mcpOptions.value(QStringLiteral("presentation")).toString() != QStringLiteral("silent"))
        m_sessionFocus->prepare(mode == ScreenshotCaptureWorkflow::StartMode::ExternalDrag);
#endif
    if (!snow_shot::presentation::prepareCaptureInput() || !lifetime ||
        !canBeginCapture(true, false)) {
#ifdef Q_OS_MACOS
        if (lifetime)
            m_sessionFocus->abandonPrepared();
#endif
        return false;
    }

    if (historyRecordId.isEmpty()) {
        ++m_captureEpoch;
        invalidateDelayedCapture();
        if (!lifetime)
            return false;
    }
    m_pendingHistoryEditRecordId = historyRecordId;
    setPendingSelectionAction(action, origin);
    auto beforeAcquisition = beginSelectionCaptureActivity();
    if (!lifetime)
        return false;
    emit owner.captureAvailabilityChanged(false);
    if (!lifetime)
        return false;
    if (!canBeginCapture(true, false)) {
        m_pendingHistoryEditRecordId.clear();
        m_pendingCaptureCommand = {};
#ifdef Q_OS_MACOS
        m_sessionFocus->abandonPrepared();
#endif
        emit owner.captureActivityChanged(QStringLiteral("selection"), false);
        return false;
    }
    using ToolbarPreparation = ScreenshotCaptureWorkflow::ToolbarPreparation;
    using ToolbarVisibility = ScreenshotCaptureWorkflow::ToolbarVisibility;
    using PresentationMode = ScreenshotCaptureWorkflow::PresentationMode;
    const auto presentation = capturePresentation(origin);
    const bool entersEditing = !m_pendingCaptureCommand.invocation.directExport &&
                               action != PendingSelectionAction::StartVideo;
    m_captureWorkflow->startCapture({
        .mode = mode,
        .toolbarPreparation =
            entersEditing ? ToolbarPreparation::Prewarm : ToolbarPreparation::OnDemand,
        .toolbarVisibility = entersEditing && presentation != PresentationMode::Silent
                                 ? ToolbarVisibility::ShowAfterSelection
                                 : ToolbarVisibility::Suppressed,
        .presentation = presentation,
        .beforeAcquisition = std::move(beforeAcquisition),
        .firstPresentation = std::move(completion),
    });
    return true;
}

ScreenshotSelectionRestoreTarget ScreenshotController::Impl::selectionRestoreTarget() const {
    return ScreenshotSelectionRestoreTarget::fromDisplays(m_displaySession, m_geometry);
}

bool ScreenshotController::Impl::selectPreviousSelection(bool previous) {
    if (!m_historyService || !m_overlayInputHandler) {
        return false;
    }
    const auto applySelection = [this](const ScreenshotSelectionParams& params) {
        return m_overlayInputHandler->restorePreviousSelection(params);
    };
    const auto target = selectionRestoreTarget();
    const bool restored = previous
                              ? m_historyService->browsePreviousSelection(target, applySelection)
                              : m_historyService->browseNextSelection(target, applySelection);
    if (!restored) {
        return false;
    }
    if (m_colorPickerController != nullptr && m_presentationServices != nullptr) {
        m_presentationServices->refreshCursorPresentation();
    }
    return true;
}

void ScreenshotController::Impl::synchronizeQrToolbar() {
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
    auto* toolbar = m_overlayCoordinator ? m_overlayCoordinator->toolbar() : nullptr;
    auto* palette = toolbar ? toolbar->palette() : nullptr;
    if (!palette)
        return;
    if (m_qrPalette != palette) {
        if (m_qrPalette)
            QObject::disconnect(m_qrPalette, &ScreenshotToolPalette::qrCodeVisibilityRequested,
                                &owner, nullptr);
        m_qrPalette = palette;
        QObject::connect(palette, &ScreenshotToolPalette::qrCodeVisibilityRequested, &owner,
                         [this](bool visible) {
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
                             if (m_qrController)
                                 m_qrController->setMarkersVisible(visible);
#endif
                         });
    }
    palette->setQrCodeState(snow_shot::storage::ScreenshotSettings().autoRecognizeQrCode() &&
                                !m_interaction.scrollingCapture() && m_qrController &&
                                m_qrController->available(),
                            !m_qrController || m_qrController->markersVisible(),
                            m_qrController ? m_qrController->error() : QString());
#endif
}

void ScreenshotController::Impl::synchronizeAutomaticQr() {
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
    if (m_interaction.scrollingCapture()) {
        if (m_qrController)
            m_qrController->synchronize({}, false, false);
        synchronizeQrToolbar();
        return;
    }
    if (m_pendingQrConfirmation && !m_qrConfirmationTimer.isActive())
        tryStartScheduledAutomaticQrRecognition();
    if (m_qrController) {
        const bool editing = m_captureState.sessionState == ScreenshotSessionState::Editing &&
                             !m_interaction.inactive();
        m_qrController->synchronize(
            m_selection.selectionRegion().path(), editing,
            m_interaction.activeTool() == ScreenshotActiveTool::Move && !m_interaction.dragging() &&
                !m_selection.regionOperationActive() && !m_selection.constructionActive());
    }
    synchronizeQrToolbar();
#endif
}

void ScreenshotController::Impl::startAutomaticQrRecognition() {
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
    if (!snow_shot::storage::ScreenshotSettings().autoRecognizeQrCode()) {
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
        if (m_qrController)
            m_qrController->invalidate();
#endif
        synchronizeQrToolbar();
        return;
    }
    if (m_captureState.sessionState != ScreenshotSessionState::Editing ||
        m_interaction.scrollingCapture() || m_captureState.presentationSuppressed ||
        !m_selection.hasPixelSelection() || m_selection.regionOperationActive() ||
        m_selection.constructionActive() || m_recaptureBusy)
        return;
    cancelScheduledAutomaticQrRecognition();
    m_qrScannedSession = m_captureState.sessionId;
    if (!m_qrRecognition)
        m_qrRecognition = std::make_unique<ScreenshotQrRecognitionService>(&owner);
    if (!m_qrController) {
        m_qrController = std::make_unique<ScreenshotQrController>(
            *m_qrRecognition, ScreenshotQrController::Actions{{}, [this] { cancelCapture(); }},
            &owner);
        QObject::connect(m_qrController.get(), &ScreenshotQrController::stateChanged, &owner,
                         [this] { synchronizeQrToolbar(); });
    }
    m_displaySession.forEachActiveOverlay(
        [this](qsizetype, const CapturedDisplayModel&, ScreenshotOverlayWindow* overlay) {
            if (overlay)
                m_qrController->attachCanvas(overlay->canvas());
        });
    const auto spec = screenshotSelectionRenderSpec(m_displaySession, m_selection.pixelSelection());
    ScreenshotQrController::Snapshot snapshot;
    snapshot.bounds = spec.canvasRect;
    snapshot.pixelSize = spec.pixelSize;
    snapshot.selection = m_selection.selectionRegion().path();
    m_displaySession.forEachImageSource([&](qsizetype, const CapturedDisplayModel& display) {
        const QRectF source = ScreenshotGeometryMapper::displayImageSourceCanvasRect(display);
        const QRectF destination = source.intersected(snapshot.bounds);
        if (!display.image.isNull() && !destination.isEmpty())
            snapshot.layers.append({display.image, source, destination});
    });
    m_qrController->setEnabled(true);
    m_qrController->recognize(std::move(snapshot));
    synchronizeAutomaticQr();
#endif
}

void ScreenshotController::Impl::scheduleAutomaticQrRecognition() {
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
    if (m_qrScannedSession == m_captureState.sessionId || m_captureState.presentationSuppressed ||
        !snow_shot::storage::ScreenshotSettings().autoRecognizeQrCode())
        return;
    m_pendingQrConfirmation = {m_captureState.sessionId, m_captureEpoch};
    m_qrConfirmationTimer.start(0);
#endif
}

#if SNOW_SHOT_ENABLE_QR_RECOGNITION
void ScreenshotController::Impl::cancelScheduledAutomaticQrRecognition() {
    m_qrConfirmationTimer.stop();
    m_pendingQrConfirmation.reset();
}

void ScreenshotController::Impl::tryStartScheduledAutomaticQrRecognition() {
    if (!m_pendingQrConfirmation)
        return;
    if (m_pendingQrConfirmation->sessionId != m_captureState.sessionId ||
        m_pendingQrConfirmation->captureEpoch != m_captureEpoch || m_interaction.inactive()) {
        cancelScheduledAutomaticQrRecognition();
        return;
    }
    // An active selection transaction can settle without another confirmation, such
    // as when a region edit rolls back. Retry from synchronizeAutomaticQr in that case.
    if (m_captureState.sessionState != ScreenshotSessionState::Editing ||
        m_interaction.scrollingCapture() || m_overlayInputHandler->selectionTransactionActive() ||
        m_recaptureBusy)
        return;
    m_pendingQrConfirmation.reset();
    startAutomaticQrRecognition();
}
#endif

void ScreenshotController::Impl::handleSelectionConfirmed() {
    const auto [command, invocation] = std::exchange(m_pendingCaptureCommand, {});
    if (!invocation.directExport)
        scheduleAutomaticQrRecognition();
    auto* toolbar = invocation.directExport || m_captureWorkflow->suppressCaptureToolbar()
                        ? m_overlayCoordinator->toolbar()
                        : m_overlayCoordinator->ensureToolbar();
    if (!command) {
        if (toolbar && !m_captureWorkflow->suppressCaptureToolbar())
            toolbar->restoreRememberedDrawingTool();
        return;
    }

    if (toolbar && !invocation.directExport)
        toolbar->suppressRememberedDrawingTool();
    // Dispatch before a confirmed selection presents editing UI. If the command
    // cannot start, the selection remains editable.
    const QPointer<ScreenshotController> lifetime(&owner);
    const quint64 sessionId = m_captureState.sessionId;
    if (invokeCaptureCommand(*command, invocation) || !lifetime ||
        sessionId != m_captureState.sessionId || m_captureState.presentationSuppressed)
        return;
    if (invocation.directExport) {
        m_captureWorkflow->enableCaptureToolbar();
        if (auto* editingToolbar = m_overlayCoordinator->ensureToolbar())
            editingToolbar->suppressRememberedDrawingTool();
        scheduleAutomaticQrRecognition();
    }
    if (command->tool && isScreenshotRecognitionTool(*command->tool) &&
        recognitionSelectionTooLarge()) {
        m_messages->warning(QStringLiteral("screenshot-ocr-pixel-limit"),
                            QCoreApplication::translate(
                                "ScreenshotRecognitionSessionController",
                                "Text recognition is unavailable for screenshots larger than 4K"));
    }
}

void ScreenshotController::Impl::shutdown() {
    m_shuttingDown = true;
    m_deferredPresentation.stop();
    m_delayedCapture.stop();
#ifdef Q_OS_MACOS
    m_sessionFocus->discard();
    m_recaptureKeyboardOwner.clear();
#endif
    finishRecapture(false, false);
    if (auto cancel = std::exchange(m_cancelSaveDialog, {}))
        cancel();
    clearCanvasColorSampling();
    m_keyboardOwnerOverlay.clear();
    for (const auto& handle : std::exchange(m_recognitionSaveJobs, {}))
        handle.cancel();
    m_clipboardScope.cancelAll();
    m_exportJob.cancel();
    m_exportJob = {};
#if SNOW_SHOT_ENABLE_DOCUMENT_RECOGNITION
    m_documentSaveJob.cancel();
    m_documentSaveJob = {};
#endif
    for (const auto& weak : m_saveArtifacts) {
        if (auto artifact = weak.lock())
            artifact->cancel();
    }
    m_saveArtifacts.clear();
    m_pendingOpenWith.reset();
    cancelImageEditingHandoff();
    cancelCloudUpload();
    if (m_selectionExportUiServices != nullptr) {
        m_selectionExportUiServices->cancelClipboardPublication();
    }
    cancelLivePinInitialization();
    cancelContentPin();
    m_filePinQueue.cancel();
    cancelHistoryPins();
    ++m_imageExportGeneration;
    m_activeImageExports.clear();
    m_imageExportCaptureEpochs.clear();
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
    m_qrController.reset();
#endif
    qDeleteAll(std::exchange(m_backgroundCopies, {}));
    m_ocrController.reset();
    if (m_captureWorkflow)
        m_captureWorkflow->shutdown();
    // Activity observers also need a final notification for an idle controller.
    emit owner.captureActivityChanged(QStringLiteral("selection"), false);
    emit owner.mcpCaptureTerminated();
    if (m_historyService != nullptr) {
        m_historyService->drainPendingWrites();
    }
    if (m_selectorCoordinator != nullptr) {
        QObject::disconnect(m_selectorCoordinator, nullptr, &owner, nullptr);
    }
    if (m_overlayEventAdapter != nullptr) {
        m_overlayEventAdapter->clearEventTargets();
    }
    m_overlayInputHandler.reset();
    m_scrollingCaptureController.reset();
    m_displayConfigurationObserver.reset();
    m_historyService.reset();
    m_captureWorkflow.reset();
    m_captureRuntime.reset();
    m_selectionEditWorkflow.reset();
    m_toolCommandWorkflow.reset();
    m_selectorWorkflow.reset();
    m_presentationServices.reset();
    m_colorPickerController.reset();
    m_toolbarPresenter.reset();
    m_selectionResizeWorkflow.reset();
    m_selectionExportUiServices.reset();
    m_exportService.reset();
    m_selectionSettings.reset();
    m_screenRecordingController.reset();
    emit owner.captureActivityChanged(QStringLiteral("recording-transition"), false);
    m_autoFilterController.reset();
    m_overlayCoordinator.reset();
    m_overlayEventAdapter.reset();
}

ScreenshotController::ScreenshotController(
    QObject* parent, snow_shot::presentation::PinnedWindowGroupManager* groupManager,
    ScreenshotOcrRecognitionPort* sharedOcrRecognition, SnowShotApiClient* sharedApiClient,
    std::shared_ptr<ScreenshotCopyTracker> copyTracker)
    : QObject(parent), m_impl(std::make_unique<Impl>(*this, groupManager, sharedOcrRecognition,
                                                     sharedApiClient, std::move(copyTracker))) {}

ScreenshotController::~ScreenshotController() {
    // Shutdown publishes final capture activity and retires controllers with callbacks.
    // Their observers must still be able to query this controller through m_impl.
    m_impl->shutdown();
}

void ScreenshotController::prewarmResources() {
    m_impl->m_deferredPresentation.requestPrewarm();
}

void ScreenshotController::restoreLastClosedPinnedWindow() {
    if (m_impl->ensureExportFeature())
        m_impl->m_selectionExportUiServices->restoreLastClosedWindow();
}

void ScreenshotController::togglePinnedWindowsVisibility() {
    if (m_impl->ensureExportFeature())
        static_cast<void>(m_impl->m_selectionExportUiServices->toggleAllWindowsVisibility());
}
void ScreenshotController::showPinnedRecord(const QString& id) {
    if (m_impl->ensureExportFeature() && !m_impl->m_selectionExportUiServices->restoreRecord(id))
        m_impl->m_messages->error(QStringLiteral("restore-pinned"),
                                  tr("The pinned window could not be restored"));
}
void ScreenshotController::showPinnedRecords(const QStringList& ids) {
    if (m_impl->ensureExportFeature() && !m_impl->m_selectionExportUiServices->restoreRecords(ids))
        m_impl->m_messages->error(QStringLiteral("restore-pinned"),
                                  tr("The pinned window could not be restored"));
}
void ScreenshotController::destroyPinnedRecords(const QVector<QString>& ids) {
    if (m_impl->ensureExportFeature())
        m_impl->m_selectionExportUiServices->destroyRecords(ids);
}

void ScreenshotController::restorePinnedWindows() {
    m_impl->m_deferredPresentation.requestRestore(
        ScreenshotDeferredPresentation::Restore::Automatic);
}

void ScreenshotController::restoreActivePinnedGroupWindows() {
    m_impl->m_deferredPresentation.requestRestore(
        ScreenshotDeferredPresentation::Restore::ActiveGroup);
}

bool ScreenshotController::captureAvailable() const {
    return m_impl->canBeginCapture();
}

bool ScreenshotController::recordingOpen() const {
    return m_impl->m_screenRecordingController && m_impl->m_screenRecordingController->isOpen();
}

bool ScreenshotController::captureIdle() const {
    return captureAvailable() && !m_impl->m_delayedCapture.active() &&
           (!m_impl->m_screenRecordingController ||
            !m_impl->m_screenRecordingController->desktopCaptureActive());
}

#ifdef Q_OS_MACOS
void ScreenshotController::setCaptureBackgroundWindow(QWidget* window) {
    if (m_impl->m_captureBackgroundWindow == window)
        return;
    m_impl->m_sessionFocus->releaseBackgroundWindow();
    m_impl->m_captureBackgroundWindow = window;
}

void ScreenshotController::releaseCaptureBackgroundWindow() {
    m_impl->m_sessionFocus->releaseBackgroundWindow();
}
#endif

void ScreenshotController::setPrepareCaptureAcquisition(
    std::function<std::function<void()>()> prepare) {
    m_impl->m_prepareCaptureAcquisition = std::move(prepare);
}

void ScreenshotController::setCaptureSuspended(bool suspended) {
    if (!m_impl->m_captureWorkflow || m_impl->m_captureWorkflow->captureSuspended() == suspended)
        return;
    m_impl->m_deferredPresentation.setSuspended(suspended);
    if (m_impl->m_selectionExportUiServices)
        m_impl->m_selectionExportUiServices->setPresentationSuspended(suspended);
    m_impl->m_captureWorkflow->setCaptureSuspended(suspended);
    if (!suspended)
        m_impl->scheduleIdleCheck();
    emit captureAvailabilityChanged(captureAvailable());
}

bool ScreenshotController::blocksApplicationUpdate(bool includeCaptureSuspension) const {
    return !m_impl->canBeginCapture(includeCaptureSuspension) || m_impl->m_filePinQueue.active() ||
           m_impl->clipboardPinPending() || m_impl->m_historyPinQueue.active() ||
           (m_impl->m_selectionExportUiServices &&
            m_impl->m_selectionExportUiServices->restoringWindows()) ||
           m_impl->hasPendingExports() ||
           ScreenshotExportCoordinator::shared().pendingJobCount() > 0 ||
           (m_impl->m_screenRecordingController != nullptr &&
            (m_impl->m_screenRecordingController->isOpen() ||
             m_impl->m_screenRecordingController->isRecording() ||
             m_impl->m_screenRecordingController->hasPendingExports()));
}

bool ScreenshotController::blocksMemoryTrimming(bool includeCaptureSuspension) const {
    const auto& state = *m_impl;
    return !state.canBeginCapture(includeCaptureSuspension) || state.m_recaptureBusy ||
           state.m_globalMouseDrag.active() || state.clipboardPinPending() ||
           state.m_filePinBatch.active() || state.m_filePinQueue.active() ||
           state.m_historyPinQueue.active() ||
           (state.m_selectionExportUiServices &&
            state.m_selectionExportUiServices->restoringWindows()) ||
           state.hasPendingExports() ||
           (state.m_historyService && state.m_historyService->navigationInProgress()) ||
           (state.m_scrollingCaptureController && state.m_scrollingCaptureController->active()) ||
           (state.m_screenRecordingController &&
            state.m_screenRecordingController->blocksMemoryTrimming());
}

bool ScreenshotController::captureAcquisitionActive() const {
    return m_impl->m_captureState.captureInProgress ||
           (m_impl->m_captureWorkflow && m_impl->m_captureWorkflow->recaptureInProgress());
}

bool ScreenshotController::beginGlobalMouseCapture(
    snow_shot::presentation::settings::SettingsGlobalMouseAction action, quint64 gestureId,
    const QPointF& position, snow_shot::presentation::GlobalMouseCoordinateSpace space) {
    if (gestureId == 0 || !m_impl->canBeginCapture())
        return false;
    using Action = snow_shot::presentation::settings::SettingsGlobalMouseAction;
    Impl::PendingSelectionAction pending;
    switch (action) {
    case Action::Screenshot:
        pending = Impl::PendingSelectionAction::None;
        break;
    case Action::ScreenshotCopy:
        pending = Impl::PendingSelectionAction::Copy;
        break;
    case Action::ScreenshotPinToScreen:
        pending = Impl::PendingSelectionAction::Pin;
        break;
    case Action::ScreenshotOcr:
        pending = Impl::PendingSelectionAction::RecognizeText;
        break;
    case Action::ScreenshotOcrCopy:
        pending = Impl::PendingSelectionAction::RecognizeTextAndCopy;
        break;
    case Action::ScreenshotTranslation:
        pending = Impl::PendingSelectionAction::RecognizeTextTranslation;
        break;
    case Action::ScreenshotQuickSave:
        pending = Impl::PendingSelectionAction::QuickSave;
        break;
    case Action::ScreenshotSave:
        pending = Impl::PendingSelectionAction::Save;
        break;
    case Action::ScreenRecording:
        pending = Impl::PendingSelectionAction::StartVideo;
        break;
    default:
        return false;
    }
    m_impl->m_globalMouseDrag.begin(gestureId, position, space);
    m_impl->m_overlayInputHandler->setExternalDragActive(true);
    const QPointer<ScreenshotController> lifetime(this);
    if (!m_impl->beginCapture({.action = pending,
                               .mode = ScreenshotCaptureWorkflow::StartMode::ExternalDrag,
                               .origin = CaptureOrigin::GlobalMouse})) {
        if (lifetime)
            m_impl->endGlobalMouseDrag();
        return false;
    }
    return true;
}

void ScreenshotController::setGlobalMouseDragKeys(
    snow_shot::presentation::GlobalMouseDragKeys keys) {
    m_impl->m_globalMouseDragKeys = std::move(keys);
}

void ScreenshotController::requestGlobalMouseFrame(quint64 gestureId, const QPointF& position) {
    if (m_impl->m_globalMouseDrag.id() != gestureId || !m_impl->m_globalMouseDrag.ready())
        return;
    const auto* display = m_impl->m_geometry.displayForCanvasPoint(
        m_impl->m_displaySession, m_impl->globalMouseCanvasPosition(position));
    m_impl->m_presentationServices->requestExternalDragFrame(display ? display->screen.data()
                                                                     : nullptr);
}

void ScreenshotController::updateGlobalMouseCapture(quint64 gestureId, const QPointF& position) {
    auto& drag = m_impl->m_globalMouseDrag;
    if (drag.end() != position && drag.update(gestureId, position) && drag.ready())
        m_impl->applyGlobalMouseDrag();
}

void ScreenshotController::finishGlobalMouseCapture(quint64 gestureId, const QPointF& position) {
    auto& drag = m_impl->m_globalMouseDrag;
    if (drag.update(gestureId, position, true) && drag.ready()) {
        const QPointF end = m_impl->globalMouseCanvasPosition(position);
        m_impl->updateGlobalMousePointer(end);
        m_impl->m_overlayInputHandler->applyExternalReleasePosition(end);
        m_impl->finishGlobalMouseDragIfReleased(true);
    }
}

void ScreenshotController::cancelGlobalMouseCapture(quint64 gestureId) {
    if (m_impl->m_globalMouseDrag.active() && m_impl->m_globalMouseDrag.id() == gestureId) {
        m_impl->cancelCapture();
    }
}

bool ScreenshotController::captureForAction(CaptureAction action, CaptureOrigin origin) {
    using namespace snow_shot::app;
    if ((action == CaptureAction::RecognizeTable && !edition::tableRecognition) ||
        (action == CaptureAction::RecognizeQr && !edition::qrRecognition) ||
        (action == CaptureAction::RecognizeFormula && !edition::latexRecognition) ||
        (action == CaptureAction::RecognizeTextTranslation && !edition::textTranslation) ||
        ((action == CaptureAction::ConvertMarkdown || action == CaptureAction::ConvertHtml) &&
         !edition::imageConversion))
        return false;
    return m_impl->beginCapture({.action = action, .origin = origin});
}

bool ScreenshotController::handleActiveScreenshotShortcut(
    snow_shot::presentation::GlobalShortcutAction action, CaptureOrigin origin) {
    return handleActiveScreenshotShortcut(action, false, origin);
}

bool ScreenshotController::handleActiveScreenshotShortcut(
    snow_shot::presentation::GlobalShortcutAction action, bool requireActivation,
    CaptureOrigin origin) {
    const auto state = m_impl->m_captureState.sessionState;
    if (!m_impl->m_captureState.active())
        return false;
    if (action == snow_shot::presentation::GlobalShortcutAction::ScreenRecordCopy &&
        m_impl->m_screenRecordingController != nullptr &&
        m_impl->m_screenRecordingController->isOpen())
        return false;
    const bool ready = (state == ScreenshotSessionState::OverlayVisible ||
                        state == ScreenshotSessionState::Editing) &&
                       !captureAcquisitionActive() &&
                       !m_impl->m_captureState.presentationSuppressed &&
                       m_impl->m_captureWorkflow && !m_impl->m_captureWorkflow->captureSuspended();
    if (!m_impl->m_overlayShortcutController)
        return false;
    return m_impl->m_overlayShortcutController->handleGlobalScreenshotShortcut(
        action, ready, requireActivation, [this, origin](const QString& id) {
            return m_impl->activateScreenshotShortcut(id, origin);
        });
}

void ScreenshotController::pinFilesToScreen(QStringList paths,
                                            std::function<void()> firstFileFinished,
                                            bool initialAnnotationMode) {
    const auto pending = std::make_shared<std::function<void()>>(std::move(firstFileFinished));
    const auto finish = [pending] {
        if (*pending)
            std::exchange(*pending, {})();
    };
    const auto failure = [finish](const QString&) { finish(); };
    const auto supported = ScreenshotClipboardContentReader::supportedFileExtensions();
    QStringList supportedPaths;
    for (const QString& path : paths) {
        if (supported.contains(QFileInfo(path).suffix().toLower()))
            supportedPaths.append(path);
        else
            failure(path);
    }
    if (supportedPaths.isEmpty()) {
        finish();
        return;
    }
    if (!m_impl->ensureExportFeature()) {
        for (const QString& path : supportedPaths)
            failure(path);
        return;
    }
    auto* screen = QGuiApplication::screenAt(QCursor::pos());
    if (!screen)
        screen = QGuiApplication::primaryScreen();
    const QPointer<QScreen> requestedScreen(screen);
    m_impl->m_filePinQueue.enqueue(
        std::move(supportedPaths),
        [this, requestedScreen, initialAnnotationMode, finish] {
            QScreen* target =
                requestedScreen ? requestedScreen.data() : QGuiApplication::primaryScreen();
            auto filter = m_impl->filePinDuplicateFilter(
                snow_shot::storage::PinToScreenSettings().duplicateContentAction());
            if (filter.consume) {
                filter.consume = [consume = std::move(filter.consume),
                                  finish](const auto& identity) {
                    const bool consumed = consume(identity);
                    if (consumed)
                        finish();
                    return consumed;
                };
            }
            return ScreenshotFilePinQueue::Options{
                m_impl->filePinPresenter(
                    target, snow_shot::storage::PinnedWindowCreationSource::SelectedFiles, filter,
                    initialAnnotationMode, [finish](bool, QImage) { finish(); }),
                std::move(filter)};
        },
        failure);
    if (screen && m_impl->m_selectionExportUiServices)
        m_impl->m_selectionExportUiServices->prewarmPinnedWindow(screen);
}

void ScreenshotController::pinDroppedContent(ScreenshotClipboardContentSnapshot snapshot,
                                             QStringList paths) {
    if (!m_impl->ensureExportFeature())
        return;
    auto* screen = QGuiApplication::screenAt(QCursor::pos());
    if (!screen)
        screen = QGuiApplication::primaryScreen();
    if (!screen)
        return;
    m_impl->cancelContentPin();
    const auto filter = m_impl->filePinDuplicateFilter(
        snow_shot::storage::PinToScreenSettings().duplicateContentAction());
    const auto present = m_impl->filePinPresenter(
        screen, snow_shot::storage::PinnedWindowCreationSource::Other, filter);
    if (!paths.isEmpty()) {
        m_impl->m_filePinBatch.start(paths, present, filter);
        return;
    }
    snapshot.textStyle = ScreenshotClipboardContentReader::capturePinnedTextStyle();
    snapshot.colorSwatchStyle = capturePinnedColorSwatchStyle();
    auto content = std::make_shared<std::optional<ScreenshotClipboardContent>>();
    m_impl->m_clipboardPinJob = ScreenshotExportCoordinator::shared().submit(
        this, ScreenshotExportCoordinator::Priority::Foreground,
        [snapshot = std::move(snapshot),
         content](const ScreenshotExportCancellation& cancellation) mutable {
            *content = decodeScreenshotDropContent(std::move(snapshot), [&cancellation] {
                return cancellation.isCancellationRequested();
            });
            return ScreenshotExportTaskResult{};
        },
        [this, content, present,
         generation = m_impl->m_clipboardPinGeneration](ScreenshotExportTaskResult) {
            if (generation != m_impl->m_clipboardPinGeneration)
                return;
            m_impl->m_clipboardPinJob = {};
            if (*content && (*content)->isValid()) {
                present(std::move(**content));
            } else {
                emit selectedFilePinFailed(tr("The dropped content could not be opened"));
            }
        });
    if (!m_impl->m_clipboardPinJob.isValid())
        emit selectedFilePinFailed(tr("The dropped content could not be queued"));
}

void ScreenshotController::startDelayedCapture(int delaySeconds) {
    static_cast<void>(m_impl->m_delayedCapture.request(delaySeconds));
}

void ScreenshotController::captureAndPinSelection() {
    static_cast<void>(m_impl->beginCapture({.action = CaptureAction::Pin}));
}

void ScreenshotController::captureAndRecognizeText() {
    static_cast<void>(m_impl->beginCapture({.action = CaptureAction::RecognizeText}));
}

void ScreenshotController::captureAndTranslateText() {
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    static_cast<void>(m_impl->beginCapture({.action = CaptureAction::RecognizeTextTranslation}));
#endif
}

void ScreenshotController::captureAndCopySelection() {
    static_cast<void>(m_impl->beginCapture({.action = CaptureAction::Copy}));
}

void ScreenshotController::setRecordingPermissionCheck(
    std::function<bool(bool, bool, bool, bool)> check) {
    m_impl->m_recordingPermissionCheck = std::move(check);
    if (m_impl->m_screenRecordingController)
        m_impl->m_screenRecordingController->setPermissionCheck(m_impl->m_recordingPermissionCheck);
}

#ifdef Q_OS_MACOS
void ScreenshotController::setRecordingPreviewPermissionSnapshot(
    const snow_shot::presentation::AppPermissionSnapshot& snapshot) {
    m_impl->m_recordingPreviewPermissions = snapshot;
    if (m_impl->m_screenRecordingController)
        m_impl->m_screenRecordingController->setPreviewPermissionSnapshot(snapshot);
}
#endif

void ScreenshotController::prepareForSessionEnd(int timeoutMs) {
    if (m_impl->m_screenRecordingController)
        m_impl->m_screenRecordingController->prepareForSessionEnd(timeoutMs);
}

void ScreenshotController::requestInteractiveCapture(
    InteractiveCapture kind, snow_shot::presentation::FirstPresentation completion) {
    if (kind == InteractiveCapture::Screenshot) {
        static_cast<void>(m_impl->beginCapture({}, std::move(completion)));
        return;
    }
    using namespace snow_shot::presentation;
    if (!m_impl->canBeginCapture())
        return;
    if (recordingMedia(snow_shot::storage::RecordingSettings().outputFormat()) ==
        RecordingMedia::AudioOnly) {
        if (m_impl->ensureRecordingFeature() && m_impl->canBeginCapture())
            m_impl->m_screenRecordingController->openAudioRecorder();
        return;
    }
    const QPointer<ScreenshotController> lifetime(this);
    if (m_impl->m_recordingPermissionCheck &&
        !m_impl->m_recordingPermissionCheck(true, false, false, true))
        return;
    if (!lifetime)
        return;
    static_cast<void>(
        m_impl->beginCapture({.action = CaptureAction::StartVideo}, std::move(completion)));
}

void ScreenshotController::startOrStopScreenRecordingAndCopy() {
    if (!recordingOpen()) {
        requestInteractiveCapture(InteractiveCapture::Recording);
    } else if (!m_impl->m_screenRecordingController->isRecording()) {
        m_impl->m_screenRecordingController->startRecording();
    } else {
        m_impl->m_screenRecordingController->stopRecordingAndCopy();
    }
}

void ScreenshotController::openScreenRecordingFolder() {
    if (m_impl->m_screenRecordingController)
        m_impl->m_screenRecordingController->openRecordingFolder();
    else
        static_cast<void>(snow_shot::presentation::recording::openScreenRecordingFolder());
}

std::optional<ScreenshotSelectionParams> ScreenshotController::selectionForRepeatCapture(
    const std::optional<snow_shot::storage::CaptureHistoryRecord>& pendingDirectCapture) const {
    if (!m_impl->m_historyService)
        return std::nullopt;
    auto displays = snow_shot::presentation::currentCaptureDisplaySession();
    ScreenshotGeometryMapper geometry;
    geometry.rebuild(displays);
    return m_impl->m_historyService->selectionForRepeatCapture(displays, geometry,
                                                               pendingDirectCapture);
}

void ScreenshotController::editHistoryRecord(const QString& recordId) {
    if (recordId.isEmpty())
        return;
    // An explicit history edit supersedes a delayed shortcut even if admission is blocked.
    const QPointer<ScreenshotController> lifetime(this);
    ++m_impl->m_captureEpoch;
    m_impl->invalidateDelayedCapture();
    if (lifetime && m_impl->m_historyService)
        static_cast<void>(m_impl->beginCapture({.historyRecordId = recordId}));
}

bool ScreenshotController::pinDirectCapture(const ScreenshotClipboardContent& content,
                                            const QRect& logicalBounds,
                                            const ScreenshotPinTarget& target) {
    const auto& image = content.image;
    auto* screen = QGuiApplication::screenAt(logicalBounds.isEmpty() ? QCursor::pos()
                                                                     : logicalBounds.center());
    if (!screen)
        screen = QGuiApplication::primaryScreen();
    if (!screen || image.isNull() || !m_impl->ensureExportFeature())
        return false;
    const auto geometry = screenshotClipboardPinGeometry(
        content.placement, image.size(),
        snow_shot::presentation::pinnedImageWindowSize(image, screen->devicePixelRatio()), screen,
        snow_shot::storage::PinToScreenSettings().autoResizeWindow());
    const auto& fit = geometry.fit;
    if (!fit.valid)
        return false;
    // A composited selection already describes the outline in window units, even
    // when the underlying raster was captured at a higher display scale.
    bool ready = content.appearance.has_value();
#if defined(Q_OS_WIN) || defined(_WIN32)
    ready = ready || fit.initialWindowSize == image.size();
#endif
    if (ready) {
        return m_impl->m_selectionExportUiServices->presentDecodedContent(
            content, geometry.screen, fit,
            snow_shot::storage::PinnedWindowCreationSource::Screenshot, {}, target);
    }
    return m_impl->m_selectionExportUiServices->presentPinnedImageArtifact(
        std::make_shared<ScreenshotExportArtifact>(ScreenshotExportSource::fromImage(image)),
        geometry.screen, fit.nativeGeometry, fit.initialWindowSize, {}, target);
}

void ScreenshotController::pinHistoryRecord(const QString& recordId) {
    m_impl->pinHistoryRecord(recordId);
}

void ScreenshotController::pinClipboardContentToScreen() {
    if (!handleActiveScreenshotShortcut(
            snow_shot::presentation::GlobalShortcutAction::ScreenshotPinToScreen,
            /*requireActivation=*/true, CaptureOrigin::Other))
        m_impl->pinClipboardContentToScreen();
}

void ScreenshotController::pinSelectedFilesToScreen() {
    pinSelectedFilesToScreen(snow_shot::platform::createSelectedFileBackend()->captureTarget());
}

void ScreenshotController::pinSelectedFilesToScreen(
    snow_shot::platform::SelectedFileTarget target) {
    m_impl->pinSelectedFilesToScreen(target);
}

void ScreenshotController::mcpCancelCapture() {
    if (m_impl != nullptr) {
        m_impl->cancelCapture();
    }
}

void ScreenshotController::mcpCopySelectionToClipboard() {
    if (m_impl != nullptr) {
        m_impl->copySelection(false);
    }
}

void ScreenshotController::mcpPinSelectionToScreen() {
    if (m_impl != nullptr) {
        m_impl->pinSelection(false);
    }
}

#ifdef SNOW_SHOT_CONTROLLER_LIFETIME_TESTS
void ScreenshotControllerTestAccess::setManualSaveDialog(
    ScreenshotController& controller, std::function<QString(const QString&, QString*)> choose) {
    controller.m_impl->m_manualSaveDialogForTest = std::move(choose);
}

void ScreenshotControllerTestAccess::publishSaveHistory(
    ScreenshotController& controller, std::shared_ptr<ScreenshotExportArtifact> artifact) {
    controller.m_impl->publishHistoryResult(
        std::make_shared<std::optional<ScreenshotHistoryEntry>>(std::in_place),
        snow_shot::storage::CaptureHistorySource::SavedToFile, std::move(artifact));
}

void ScreenshotControllerTestAccess::publishRecognitionPayload(ScreenshotController& controller,
                                                               std::unique_ptr<QMimeData> mime) {
    controller.m_impl->publishRecognitionPayload(
        std::move(mime), ScreenshotClipboardService::reservePublication(QApplication::clipboard()),
        {}, true);
}

void ScreenshotControllerTestAccess::setShutterSoundPlayer(ScreenshotController& controller,
                                                           std::function<void()> play) {
    controller.m_impl->m_playShutterSound = std::move(play);
}

quint64
ScreenshotControllerTestAccess::clipboardPinGeneration(const ScreenshotController& controller) {
    return controller.m_impl->m_clipboardPinGeneration;
}

bool ScreenshotControllerTestAccess::clipboardFormulaPending(
    const ScreenshotController& controller) {
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    return controller.m_impl->m_clipboardFormulaRenderer.active();
#else
    Q_UNUSED(controller);
    return false;
#endif
}

void ScreenshotControllerTestAccess::prepareSelection(ScreenshotController& controller,
                                                      QImage image,
                                                      const ScreenshotSelectionParams& selection,
                                                      bool useFixtureGeometry) {
    auto& state = *controller.m_impl;
    state.m_captureWorkflow->destroyDisplayPool();
    CapturedDisplayModel display;
    display.stableId = QStringLiteral("pin-copy-fixture");
    display.screen = QGuiApplication::primaryScreen();
    display.physicalRect = QRect(QPoint(0, 0), image.size());
    display.canvasRect = display.physicalRect;
    display.logicalRect = display.physicalRect;
    display.imageSourceCanvasRect = display.physicalRect;
    display.geometryResolved = useFixtureGeometry;
    if (useFixtureGeometry)
        display.logicalToPhysicalScale = 1.0;
    display.image = std::move(image);
    display.active = true;
    state.m_displaySession.appendDisplay(std::move(display));
    state.m_geometry.rebuild(state.m_displaySession);
    if (selection.selection.isEmpty())
        state.m_selection.clearSelection();
    else
        static_cast<void>(state.m_selection.applyParams(
            selection, state.m_geometry.canvasBounds().toAlignedRect()));
    state.m_interaction.beginCapture();
    state.m_interaction.confirmSelection();
    state.m_captureState.sessionState = ScreenshotSessionState::Editing;
}

SnowCanvasRuntime& ScreenshotControllerTestAccess::runtime(ScreenshotController& controller) {
    return controller.m_impl->m_canvasRuntime;
}

ScreenshotOverlayInputHandler&
ScreenshotControllerTestAccess::overlayInput(ScreenshotController& controller) {
    return *controller.m_impl->m_overlayInputHandler;
}

ScreenshotSelectionModel&
ScreenshotControllerTestAccess::selection(ScreenshotController& controller) {
    return controller.m_impl->m_selection;
}

ScreenshotInteractionState&
ScreenshotControllerTestAccess::interaction(ScreenshotController& controller) {
    return controller.m_impl->m_interaction;
}

void ScreenshotControllerTestAccess::restoreSelectionPreferences(ScreenshotController& controller) {
    controller.m_impl->restoreSelectionPreferences();
}

ScreenshotIntelligentSelectionModel&
ScreenshotControllerTestAccess::intelligentSelection(ScreenshotController& controller) {
    return controller.m_impl->m_intelligentSelection;
}

bool ScreenshotControllerTestAccess::exportActive(const ScreenshotController& controller) {
    return !controller.m_impl->m_activeImageExports.isEmpty();
}

bool ScreenshotControllerTestAccess::openWithPending(const ScreenshotController& controller) {
    return !controller.m_impl->m_pendingOpenWith.expired();
}

bool ScreenshotControllerTestAccess::imageEditingHandoffPending(
    const ScreenshotController& controller) {
    return controller.m_impl->m_imageEditingExportGeneration != 0;
}

ScreenshotController::CaptureAction
ScreenshotControllerTestAccess::pendingCaptureAction(const ScreenshotController& controller) {
    const auto* command = controller.m_impl->m_pendingCaptureCommand.command;
    return command ? command->pending : ScreenshotController::CaptureAction::None;
}

bool ScreenshotControllerTestAccess::startsInMinimalMode(
    ScreenshotController& controller, ScreenshotController::CaptureAction action,
    ScreenshotController::CaptureOrigin origin) {
    auto& state = *controller.m_impl;
    state.setPendingSelectionAction(action, origin);
    return state.capturePresentation(origin) ==
           ScreenshotCaptureWorkflow::PresentationMode::Minimal;
}

void ScreenshotControllerTestAccess::failCaptureDuringStartup(
    ScreenshotController& controller, ScreenshotController::CaptureAction action,
    ScreenshotController::CaptureOrigin origin, ScreenshotCaptureFailureReason reason) {
    auto& state = *controller.m_impl;
    state.setPendingSelectionAction(action, origin);
    state.m_captureState.sessionState = ScreenshotSessionState::Capturing;
    state.m_captureState.captureInProgress = true;
    state.m_interaction.beginCapture();
    state.m_displaySession.startup->phase = ScreenshotStartupContext::Phase::Preparing;
    if (reason == ScreenshotCaptureFailureReason::DisplayChange) {
        state.m_captureWorkflow->handleDisplayConfigurationChanged();
        return;
    }
    ScreenshotCaptureResult result;
    result.requestId = state.m_captureState.sessionId;
    result.failure = QStringLiteral("desktop frame acquisition timed out");
    state.m_captureWorkflow->handleCaptureFinished(result);
}

void ScreenshotControllerTestAccess::setDisplayScale(ScreenshotController& controller,
                                                     qreal scale) {
    controller.m_impl->m_displaySession.displayAt(0).logicalToPhysicalScale = scale;
}

void ScreenshotControllerTestAccess::setCursorPatch(ScreenshotController& controller, QImage patch,
                                                    QPoint position) {
    auto& displays = controller.m_impl->m_displaySession;
    auto& display = displays.displayAt(0);
    display.cursorPixelRect = QRect(position, patch.size());
    display.cursorPatch = std::move(patch);
    displays.cursorAvailable = true;
}

void ScreenshotControllerTestAccess::prepareRecaptureInput(ScreenshotController& controller,
                                                           QWidget& hiddenWindow,
                                                           bool& inputTransparent) {
    auto& state = *controller.m_impl;
    state.m_recaptureBusy = true;
    state.m_recaptureHiddenWindows.push_back(&hiddenWindow);
    state.m_recaptureInputTransparency =
        std::make_unique<snow_shot::presentation::WindowInputTransparency>(
            [&inputTransparent](QWidget*, bool enabled) {
                return std::exchange(inputTransparent, enabled);
            });
    if (!state.m_recaptureInputTransparency->enable(&hiddenWindow))
        qFatal("Recapture test could not install input transparency");
}

void ScreenshotControllerTestAccess::prepareScrollingSnapshot(
    ScreenshotController& controller, ScreenshotScrollingSnapshot snapshot,
    ScreenshotScrollingRecognitionMode mode) {
    if (!controller.m_impl->ensureScrollingFeature())
        qFatal("Scrolling export test could not initialize its controller");
    auto* overlay = presentSelection(controller);
    prepareScrollingSnapshot(*controller.m_impl->m_scrollingCaptureController, std::move(snapshot),
                             controller.m_impl->m_selection.pixelSelection(), overlay, mode);
}

bool ScreenshotControllerTestAccess::hasToolbar(const ScreenshotController& controller) {
    return controller.m_impl->m_overlayCoordinator->toolbar() != nullptr;
}

ScreenshotToolbarWindow* ScreenshotControllerTestAccess::toolbar(ScreenshotController& controller) {
    return controller.m_impl->m_overlayCoordinator->ensureToolbar();
}

void ScreenshotControllerTestAccess::setScrollingSource(ScreenshotController& controller,
                                                        ScrollingSource source) {
    auto& state = *controller.m_impl;
    if (!state.ensureScrollingFeature())
        qFatal("Scrolling interface test could not initialize its controller");
    setScrollingSource(*state.m_scrollingCaptureController, std::move(source));
}

void ScreenshotControllerTestAccess::addDisplay(ScreenshotController& controller,
                                                CapturedDisplayModel display) {
    auto& state = *controller.m_impl;
    state.m_displaySession.appendDisplay(std::move(display));
    state.m_geometry.rebuild(state.m_displaySession);
}

bool ScreenshotControllerTestAccess::scrollingCapturePausedForExport(
    const ScreenshotController& controller) {
    const auto* scrolling = controller.m_impl->m_scrollingCaptureController.get();
    return scrolling && scrollingCapturePausedForExport(*scrolling);
}

ScreenshotHistoryService&
ScreenshotControllerTestAccess::history(ScreenshotController& controller) {
    return *controller.m_impl->m_historyService;
}

ScreenshotToolbarCommandSink&
ScreenshotControllerTestAccess::commands(ScreenshotController& controller) {
    return *controller.m_impl;
}

#if SNOW_SHOT_ENABLE_QR_RECOGNITION
void ScreenshotControllerTestAccess::setQrRecognition(
    ScreenshotController& controller, std::unique_ptr<ScreenshotQrRecognitionPort> recognition) {
    Q_ASSERT(!controller.m_impl->m_qrController);
    controller.m_impl->m_qrRecognition = std::move(recognition);
}
#endif

void ScreenshotControllerTestAccess::prepareGlobalMouseSelection(
    ScreenshotController& controller, ScreenshotController::CaptureAction action, quint64 id,
    const QPointF& start) {
    auto& state = *controller.m_impl;
    state.m_interaction.enterOverlayVisible(false);
    state.m_captureState.sessionState = ScreenshotSessionState::OverlayVisible;
    state.setPendingSelectionAction(action, ScreenshotController::CaptureOrigin::GlobalMouse);
    state.m_overlayCoordinator->applyDisplayModels(state.m_displaySession);
    state.m_presentationServices->updateOverlayState();
    state.m_globalMouseDrag.begin(id, start);
    state.m_overlayInputHandler->setExternalDragActive(true);
    state.prepareGlobalMouseSelection();
}

void ScreenshotControllerTestAccess::confirmCaptureSelection(
    ScreenshotController& controller, ScreenshotController::CaptureAction action,
    ScreenshotController::CaptureOrigin origin) {
    auto& state = *controller.m_impl;
    state.m_overlayCoordinator->resetToolbarForNewCapture();
    state.m_interaction.enterOverlayVisible(false);
    state.m_captureState.sessionState = ScreenshotSessionState::OverlayVisible;
    state.setPendingSelectionAction(action, origin);
    state.m_overlayInputHandler->confirmSelection();
}

ScreenshotOverlayWindow*
ScreenshotControllerTestAccess::presentSelection(ScreenshotController& controller) {
    auto& state = *controller.m_impl;
    state.m_intelligentSelection.beginCaptureSession(snow_shot::SmartSelectionMode::Disabled);
    state.m_overlayCoordinator->applyDisplayModels(state.m_displaySession);
    state.m_presentationServices->updateOverlayState();
    state.m_overlayCoordinator->showOverlayWindows(state.m_displaySession,
                                                   ScreenshotOverlayShowMode::CapturedImage);
    return state.m_displaySession.overlayAt(0);
}
#ifdef Q_OS_MACOS
void ScreenshotControllerTestAccess::installSessionFocus(
    ScreenshotController& controller,
    snow_shot::platform::macos::ScreenshotSessionFocus::Capture capture,
    std::unique_ptr<snow_shot::platform::macos::ScreenshotBackgroundWindowGuard> background) {
    controller.m_impl->m_sessionFocus =
        std::make_unique<snow_shot::platform::macos::ScreenshotSessionFocus>(std::move(capture),
                                                                             std::move(background));
    controller.m_impl->m_sessionFocus->begin(true);
}

#endif
#endif

void ScreenshotController::mcpUndoCanvasEdit() {
    if (m_impl != nullptr) {
        static_cast<void>(m_impl->m_canvasRuntime.undo());
    }
}

void ScreenshotController::mcpRedoCanvasEdit() {
    if (m_impl != nullptr) {
        static_cast<void>(m_impl->m_canvasRuntime.redo());
    }
}

void ScreenshotController::Impl::setSelectionToolbarHovered(bool hovered) {
    if (m_presentationServices != nullptr) {
        m_presentationServices->setSelectionToolbarHovered(hovered);
    }
}
void ScreenshotController::Impl::reorderSelectedElements(SnowCanvasSelectionOrder order) {
    m_overlayCoordinator->reorderSelectedElements(m_displaySession, order);
}

void ScreenshotController::Impl::alignSelectedElements(SnowCanvasSelectionAlignment alignment) {
    m_overlayCoordinator->alignSelectedElements(m_displaySession, alignment);
}

void ScreenshotController::Impl::setSelectedElementsOpacity(qreal opacity) {
    m_overlayCoordinator->setSelectedElementsOpacity(m_displaySession, opacity);
}

void ScreenshotController::Impl::duplicateSelectedElements() {
    m_overlayCoordinator->duplicateSelectedElements(m_displaySession);
}

QByteArray ScreenshotController::Impl::selectedDrawTemplatePayload() {
    return m_canvasRuntime.serializeSelectedDrawTemplate();
}

void ScreenshotController::Impl::insertDrawTemplate(const QByteArray& payload) {
    const QRectF selection = m_selection.normalizedSelection();
    const CapturedDisplayModel* display =
        m_geometry.displayForCanvasRect(m_displaySession, selection);
    ScreenshotOverlayWindow* overlay = m_displaySession.overlayForDisplay(display);
    if (!m_selection.hasPixelSelection() || overlay == nullptr || overlay->canvas() == nullptr ||
        !overlay->canvas()->insertDrawTemplate(payload, selection.center())) {
        if (m_messages != nullptr) {
            m_messages->error(
                QStringLiteral("draw-template"),
                QCoreApplication::translate("ScreenshotController",
                                            "Could not insert the annotation template"));
        }
    }
}

void ScreenshotController::Impl::deleteSelectedElements() {
    m_overlayCoordinator->deleteSelectedElements(m_displaySession);
}

void ScreenshotController::Impl::deleteAllElements() {
    m_overlayCoordinator->deleteAllElements(m_displaySession);
}

void ScreenshotController::Impl::prepareAutoFilter() {
    if (!m_autoFilterController) {
        m_autoFilterController = std::make_unique<ScreenshotAutoFilterController>(
            [this]() { return QRectF(m_selection.pixelSelection()); },
            [this](ScreenshotAutoFilterController::ImageCompletion completion) {
                completion(composeScreenshotSourceSelection(m_displaySession,
                                                            m_selection.pixelSelection()));
            },
            &owner);
        QObject::connect(m_autoFilterController.get(),
                         &ScreenshotAutoFilterController::detectionFailed, &owner,
                         [this](const QString& message) {
                             m_mcpOperationError = message;
                             if (m_captureState.presentationSuppressed)
                                 return;
                             m_messages->error(QStringLiteral("auto-filter"), message);
                         });
        QObject::connect(m_autoFilterController.get(),
                         &ScreenshotAutoFilterController::availabilityChanged, &owner,
                         [this](bool available) {
                             if (auto* toolbar = m_overlayCoordinator->toolbar()) {
                                 if (auto* palette = toolbar->palette()) {
                                     palette->setAutoFilterAvailable(available);
                                 }
                             }
                         });
    }
    m_displaySession.forEachActiveOverlay(
        [this](qsizetype, const CapturedDisplayModel&, ScreenshotOverlayWindow* overlay) {
            if (overlay) {
                m_autoFilterController->attachCanvas(overlay->canvas());
            }
        });
}

namespace {
QJsonArray mcpRect(const QRectF& r) {
    return {r.x(), r.y(), r.width(), r.height()};
}
const std::pair<const char*, ScreenshotActiveTool> mcpTools[] = {
    {"move", ScreenshotActiveTool::Move},
#define SNOW_SHOT_CANVAS_TOOL(signal, appTool, canvasTool, shortcut, automation)                   \
    {automation, ScreenshotActiveTool::appTool},
#include "snow_shot/presentation/screenshotcanvastools.inc"
#undef SNOW_SHOT_CANVAS_TOOL
    {"ocr", ScreenshotActiveTool::Ocr},
    {"text_translation", ScreenshotActiveTool::TextTranslation},
    {"document", ScreenshotActiveTool::Document},
    {"table", ScreenshotActiveTool::Table},
    {"qr", ScreenshotActiveTool::Qr},
    {"latex", ScreenshotActiveTool::Latex},
    {"markdown", ScreenshotActiveTool::Markdown},
    {"html", ScreenshotActiveTool::Html},
};
} // namespace
QJsonObject ScreenshotController::mcpState() const {
    Q_ASSERT(QThread::currentThread() == thread());
    const auto& s = *m_impl;
    QString phase;
    switch (s.m_captureState.sessionState) {
    case ScreenshotSessionState::IdleCold:
    case ScreenshotSessionState::IdlePrepared:
    case ScreenshotSessionState::IdlePendingExport:
    case ScreenshotSessionState::Prewarming:
        phase = QStringLiteral("idle");
        break;
    case ScreenshotSessionState::Capturing:
        phase = QStringLiteral("capturing");
        break;
    case ScreenshotSessionState::OverlayVisible:
        phase = QStringLiteral("selecting");
        break;
    case ScreenshotSessionState::Editing:
        phase = QStringLiteral("editing");
        break;
    case ScreenshotSessionState::Releasing:
    case ScreenshotSessionState::Shutdown:
        phase = QStringLiteral("releasing");
        break;
    }
    QJsonArray displays;
    s.m_displaySession.forEachActiveDisplay([&](qsizetype, const CapturedDisplayModel& d) {
        const qreal scale = ScreenshotGeometryMapper::canvasToLogicalScale(d);
        const QRectF source = ScreenshotGeometryMapper::displayImageSourceCanvasRect(d);
        displays.append(QJsonObject{
            {QStringLiteral("stable_id"), d.stableId},
            {QStringLiteral("name"), d.name},
            {QStringLiteral("physical_bounds"), mcpRect(d.physicalRect)},
            {QStringLiteral("logical_bounds"), mcpRect(d.logicalRect)},
            {QStringLiteral("canvas_bounds"), mcpRect(d.canvasRect)},
            {QStringLiteral("image_source_canvas_bounds"), mcpRect(source)},
            {QStringLiteral("canvas_to_logical"),
             QJsonArray{scale, 0, 0, scale, d.logicalRect.x() - d.canvasRect.x() * scale,
                        d.logicalRect.y() - d.canvasRect.y() * scale}},
            {QStringLiteral("image_width"), d.image.width()},
            {QStringLiteral("image_height"), d.image.height()},
            {QStringLiteral("backing_scale"), d.backingScale},
            {QStringLiteral("native_backend"), static_cast<int>(d.backend)},
            {QStringLiteral("canvas_uses_points"), d.canvasUsesPoints}});
    });
    QString tool = QStringLiteral("move");
    for (const auto& entry : mcpTools)
        if (s.m_interaction.activeTool() == entry.second)
            tool = QString::fromLatin1(entry.first);
    QJsonObject styleState;
    s.m_displaySession.forEachActiveOverlay([&](qsizetype, const CapturedDisplayModel&,
                                                ScreenshotOverlayWindow* overlay) {
        if (!styleState.isEmpty() || !overlay || !overlay->canvas())
            return;
        const auto state = overlay->canvas()->canvasStyleToolbarState();
        const auto color = [](const QColor& c) {
            return QJsonArray{c.red(), c.green(), c.blue(), c.alpha()};
        };
        styleState = {
            {QStringLiteral("selected_count"), static_cast<qint64>(state.selectedElementCount)},
            {QStringLiteral("shape"),
             QJsonObject{{QStringLiteral("stroke"), color(state.shapeStyle.stroke)},
                         {QStringLiteral("fill"), color(state.shapeStyle.fill)},
                         {QStringLiteral("stroke_width"), state.shapeStyle.strokeWidth},
                         {QStringLiteral("opacity"), state.shapeStyle.opacity},
                         {QStringLiteral("mixed"), static_cast<qint64>(state.shapeStyleMixed)}}},
            {QStringLiteral("text"),
             QJsonObject{{QStringLiteral("color"), color(state.textStyle.color)},
                         {QStringLiteral("font_size"), state.textStyle.fontSize},
                         {QStringLiteral("font_family"), state.textStyle.fontFamily},
                         {QStringLiteral("mixed"), static_cast<qint64>(state.textStyleMixed)}}}};
    });
    const auto selected = s.m_canvasRuntime.selectedElementIds();
    QJsonObject actions;
    const bool ready = s.m_selection.hasPixelSelection() && !s.m_captureState.captureInProgress &&
                       !s.m_interaction.inactive();
    const bool scrolling = s.activeScrollingViewport().has_value();
    const auto addAction = [&](const QString& name, bool available) {
        const bool enabled = ready && available;
        actions.insert(name, QJsonObject{{QStringLiteral("enabled"), enabled},
                                         {QStringLiteral("reason"),
                                          enabled  ? QString()
                                          : !ready ? QStringLiteral("capture_not_ready")
                                                   : QStringLiteral("invalid_state")}});
    };
    addAction(QStringLiteral("edit"), !scrolling);
    addAction(QStringLiteral("recognize"),
              ready && !scrolling &&
                  s.commandState(*snow_shot::presentation::captureCommandForAction(
                                     &ScreenshotToolbarCommandSink::setOcrTool))
                      .enabled);
    addAction(QStringLiteral("scrolling_start"), ready && s.canStartScrollingScreenshot());
    const bool exportable = s.imageAvailability() != ScreenshotImageAvailability::Preparing;
    addAction(QStringLiteral("scroll_once"),
              scrolling && s.m_scrollingCaptureController->canScrollOnce());
    addAction(QStringLiteral("export"), exportable);
    addAction(QStringLiteral("recapture"), ready && s.canRecapture());
    auto selectionState = snow_shot::app::mcp::selectionStyleState(s.m_selection);
    selectionState.insert(QStringLiteral("bounds"), mcpRect(s.m_selection.normalizedSelection()));
    selectionState.insert(QStringLiteral("type"),
                          screenshotRegionTypeId(s.m_selection.regionType()));
    selectionState.insert(QStringLiteral("region"), s.m_selection.selectionRegion().toJson());
    return {
        {QStringLiteral("capture_phase"), phase},
        {QStringLiteral("canvas_bounds"), mcpRect(s.m_geometry.canvasBounds())},
        {QStringLiteral("selection"), selectionState},
        {QStringLiteral("selection_revision"), static_cast<qint64>(s.m_selection.changeRevision())},
        {QStringLiteral("active_tool"), tool},
        {QStringLiteral("capture_epoch"), static_cast<qint64>(s.m_captureEpoch)},
        {QStringLiteral("selected_element_ids"), selected},
        {QStringLiteral("styles"), styleState},
        {QStringLiteral("available_actions"), actions},
        {QStringLiteral("scrolling"), s.m_scrollingCaptureController
                                          ? s.m_scrollingCaptureController->state()
                                          : QJsonObject{{QStringLiteral("active"), false}}},
        {QStringLiteral("can_undo"), s.m_canvasRuntime.canUndo()},
        {QStringLiteral("can_redo"), s.m_canvasRuntime.canRedo()},
        {QStringLiteral("document_revision"),
         static_cast<qint64>(s.m_canvasRuntime.documentRevision())},
        {QStringLiteral("displays"), displays},
        {QStringLiteral("platform"), QSysInfo::productType()},
        {QStringLiteral("coordinate_space"), QStringLiteral("canvas_half_open")},
        {QStringLiteral("show_cursor"), s.m_displaySession.cursorVisible},
        {QStringLiteral("cursor_available"), s.m_displaySession.cursorAvailable},
        {QStringLiteral("restore_original_screen_colors"),
         s.m_captureState.restoreOriginalScreenColors},
        {QStringLiteral("presentation"), s.m_captureState.presentationSuppressed
                                             ? QStringLiteral("silent")
                                             : QStringLiteral("visible")}};
}
bool ScreenshotController::mcpBegin(const QJsonObject& options, QString* error) {
    Q_ASSERT(QThread::currentThread() == thread());
    if (!m_impl->canBeginCapture()) {
        if (error)
            *error = QStringLiteral("busy");
        return false;
    }
    const QString presentation =
        options.value(QStringLiteral("presentation")).toString(QStringLiteral("visible"));
    const QString target =
        options.value(QStringLiteral("target")).toString(QStringLiteral("all_displays"));
    if ((presentation != QStringLiteral("visible") && presentation != QStringLiteral("silent")) ||
        (target != QStringLiteral("all_displays") && target != QStringLiteral("monitor") &&
         target != QStringLiteral("current_monitor") &&
         target != QStringLiteral("focused_window"))) {
        if (error)
            *error = QStringLiteral("presentation_or_target");
        return false;
    }
    if (target == QStringLiteral("monitor") &&
        options.value(QStringLiteral("monitor_id")).toString().isEmpty()) {
        if (error)
            *error = QStringLiteral("monitor_id");
        return false;
    }
    if (target == QStringLiteral("focused_window")) {
#ifdef Q_OS_WIN
        RECT rect{};
        const HWND window = GetForegroundWindow();
        if (!window || !GetWindowRect(window, &rect)) {
            if (error)
                *error = QStringLiteral("focused_window");
            return false;
        }
        m_impl->m_mcpFocusedBounds =
            QRectF(rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top);
#elif defined(Q_OS_MACOS)
        m_impl->m_mcpFocusedBounds = snow_shot::platform::screenshotFocusedWindowBounds();
#endif
        if (m_impl->m_mcpFocusedBounds.isEmpty()) {
            if (error)
                *error = QStringLiteral("focused_window");
            return false;
        }
    }
    m_impl->m_mcpOptions = options;
    m_impl->m_mcpOptions.insert(QStringLiteral("presentation"), presentation);
    m_impl->m_mcpOptions.insert(QStringLiteral("target"), target);
    m_impl->m_mcpObserving = true;
    m_impl->m_canvasRuntime.setDocumentChangedHandler([this] { emit mcpCanvasChanged(); });
    const QPointer<ScreenshotController> lifetime(this);
    if (!m_impl->beginCapture()) {
        if (lifetime) {
            m_impl->m_mcpObserving = false;
            m_impl->m_canvasRuntime.setDocumentChangedHandler({});
            m_impl->m_mcpOptions = {};
        }
        if (error)
            *error = QStringLiteral("capture_unavailable");
        return false;
    }
    return true;
}
bool ScreenshotController::mcpSetSelection(const QJsonObject& params, QString* error) {
    Q_ASSERT(QThread::currentThread() == thread());
    if (m_impl->m_pendingScrollingStart) {
        if (error)
            *error = QStringLiteral("busy");
        return false;
    }
    if (m_impl->m_captureState.captureInProgress || m_impl->m_interaction.inactive() ||
        m_impl->m_interaction.scrollingCapture()) {
        if (error)
            *error = QStringLiteral("capture_phase");
        return false;
    }
    // A protocol revision covers published document state, not uncommitted pointer/draft
    // state. Let its input owner finish or roll back before atomically applying API geometry.
    if (m_impl->m_overlayInputHandler->selectionTransactionActive()) {
        if (error)
            *error = QStringLiteral("busy");
        return false;
    }
    if (!snow_shot::app::mcp::applySelection(m_impl->m_selection, m_impl->m_geometry.canvasBounds(),
                                             params, error))
        return false;
    const auto current = m_impl->beginToolActivation();
    if (m_impl->m_ocrController)
        m_impl->m_ocrController->invalidateSession();
    if (!current())
        return true;
    m_impl->m_intelligentSelection.clearTransientState();
    if (isScreenshotRecognitionTool(m_impl->m_interaction.activeTool())) {
        m_impl->m_toolCommandWorkflow->setMoveTool();
        if (!current())
            return true;
        m_impl->syncActiveTool();
    } else {
        m_impl->m_interaction.confirmSelection();
    }
    m_impl->m_captureState.sessionState = ScreenshotSessionState::Editing;
    m_impl->scheduleAutomaticQrRecognition();
    if (m_impl->m_mcpOptions.value(QStringLiteral("presentation")).toString() !=
        QStringLiteral("silent")) {
        m_impl->m_presentationServices->updateOverlayState();
        m_impl->m_presentationServices->showToolbar();
        m_impl->m_presentationServices->showSelectionToolbar();
    }
    return true;
}
bool ScreenshotController::mcpSetTool(const QString& tool, QString* error) {
    Q_ASSERT(QThread::currentThread() == thread());
    if (m_impl->m_pendingScrollingStart) {
        if (error)
            *error = QStringLiteral("busy");
        return false;
    }
    for (const auto& entry : mcpTools) {
        if (tool == QLatin1String(entry.first)) {
            m_impl->m_overlayInputHandler->discardReselectionTool();
            const bool ok =
                m_impl->activateTool(entry.second, ScreenshotToolActivationReason::Command);
            emit mcpCanvasChanged();
            return ok;
        }
    }
    if (error)
        *error = QStringLiteral("tool");
    return false;
}
bool ScreenshotController::mcpApplyAnnotations(const QByteArray& payload, QJsonObject* result,
                                               QString* error) {
    Q_ASSERT(QThread::currentThread() == thread());
    const auto object = QJsonDocument::fromJson(payload).object();
    const QRectF canvas = m_impl->m_geometry.canvasBounds();
    const auto finite = [](double value) { return std::isfinite(value); };
    const auto finitePoint = [&finite](const QJsonValue& value) {
        const auto point = value.toArray();
        return point.size() == 2 && finite(point[0].toDouble()) && finite(point[1].toDouble());
    };
    const auto finiteBounds = [&finite](const QJsonValue& value) {
        const auto bounds = value.toArray();
        return bounds.size() == 4 &&
               std::all_of(bounds.cbegin(), bounds.cend(),
                           [&finite](const QJsonValue& item) { return finite(item.toDouble()); });
    };
    // Rust is the authoritative style/type validator. The adapter additionally checks the
    // operation's coordinates against this capture, which the generic draw engine does not own.
    for (const auto& value : object.value(QStringLiteral("operations")).toArray()) {
        const auto operation = value.toObject();
        if (operation.contains(QStringLiteral("bounds"))) {
            const auto b = operation.value(QStringLiteral("bounds")).toArray();
            const QRectF rect(
                b.size() == 4 ? b.at(0).toDouble() : 0, b.size() == 4 ? b.at(1).toDouble() : 0,
                b.size() == 4 ? b.at(2).toDouble() : 0, b.size() == 4 ? b.at(3).toDouble() : 0);
            if (!finiteBounds(operation.value(QStringLiteral("bounds"))) || rect.isEmpty() ||
                !canvas.contains(rect)) {
                if (error)
                    *error = QStringLiteral("operations.bounds");
                return false;
            }
        }
        QJsonArray points = operation.value(QStringLiteral("points")).toArray();
        if (operation.contains(QStringLiteral("center")))
            points.append(operation.value(QStringLiteral("center")));
        for (const auto& point : points) {
            const auto p = point.toArray();
            if (!finitePoint(point) ||
                !canvas.contains(QPointF(p[0].toDouble(), p[1].toDouble()))) {
                if (error)
                    *error = QStringLiteral("operations.points");
                return false;
            }
        }
    }
    const auto spec = screenshotSelectionRenderSpec(m_impl->m_displaySession,
                                                    m_impl->m_selection.pixelSelection());
    const qreal scale = spec.isValid() ? spec.scale : 1.0;
    const auto annotated =
        snow_shot::app::mcp::mcpDistanceAnnotationsWithPixelScale(object, QSizeF(scale, scale));
    const auto response = m_impl->m_canvasRuntime.applyAnnotationTransaction(
        QJsonDocument(annotated).toJson(QJsonDocument::Compact));
    if (response.isEmpty()) {
        if (error)
            *error = QStringLiteral("operations");
        return false;
    }
    if (result)
        *result = QJsonDocument::fromJson(response).object();
    emit mcpCanvasChanged();
    return true;
}
std::shared_ptr<ScreenshotExportArtifact> ScreenshotController::mcpExportArtifact(qreal scale) {
    Q_ASSERT(QThread::currentThread() == thread());
    if (!m_impl->m_selection.hasPixelSelection() ||
        m_impl->imageAvailability() == ScreenshotImageAvailability::Preparing ||
        !m_impl->ensureExportFeature())
        return {};
    const quint64 epoch = m_impl->m_captureEpoch;
    QPointer<ScreenshotController> guard(this);
    if (const auto viewport = m_impl->activeScrollingViewport()) {
        // The loader is lazy. Only acquire rows for the viewport and trim used for placement.
        const auto revision = m_impl->m_scrollingCaptureController->contentRevision();
        auto source = ScreenshotExportSource::fromRowSourceLoader(
            [guard, epoch, viewport, revision](QObject* receiver,
                                               ScreenshotExportSource::RowSourceCallback done) {
                if (!guard || guard->m_impl->m_captureEpoch != epoch ||
                    guard->m_impl->activeScrollingViewport() != viewport)
                    return false;
                auto* scrolling = guard->m_impl->m_scrollingCaptureController.get();
                if (scrolling->contentRevision() != revision)
                    return false;
                scrolling->setExportPaused(true);
                const QPointer<QObject> target(receiver);
                struct PendingRows {
                    ScreenshotExportSource::RowSourceCallback done;
                    bool snapshotAccepted = false;
                    bool snapshotCancelled = false;

                    void complete(ScreenshotImageRowSource rows) {
                        if (auto callback = std::exchange(done, {}))
                            callback(std::move(rows), {});
                    }
                    void cancelSnapshot() {
                        snapshotCancelled = true;
                        if (snapshotAccepted)
                            complete({});
                    }
                };
                auto pending = std::make_shared<PendingRows>();
                pending->done = std::move(done);
                const auto unpause = [guard, epoch] {
                    if (guard && guard->m_impl->m_captureEpoch == epoch &&
                        guard->m_impl->m_scrollingCaptureController)
                        guard->m_impl->m_scrollingCaptureController->setExportPaused(false);
                };
                const bool accepted = scrolling->requestTrimmedSnapshot(
                    [unpause, target, pending](ScreenshotScrollingSnapshot snapshot) {
                        unpause();
                        if (target)
                            pending->complete(snapshot.rowSource());
                    },
                    [unpause, target, pending] {
                        unpause();
                        if (target)
                            pending->cancelSnapshot();
                    });
                // Snapshot rejection can cancel synchronously before returning false. Only
                // an accepted request may terminalize through this cancellation callback.
                pending->snapshotAccepted = accepted;
                if (accepted && pending->snapshotCancelled)
                    pending->complete({});
                if (!accepted)
                    unpause();
                return accepted;
            },
            kScreenshotScrollingMaximumInteractivePixels, m_impl->scrollingPinPlacement(*viewport));
        return std::make_shared<ScreenshotExportArtifact>(std::move(source).withOutputScale(scale));
    }
    const QRect selection = m_impl->m_selection.pixelSelection();
    const auto style = m_impl->m_selection.resultStyle();
    const auto placement = m_impl->m_exportService->prepareClipboardPlacement(
        selection, style, m_impl->m_selection.exportLayoutCompaction());
    if (!m_impl->m_canvasRuntime.prepareForImageExport() || !guard ||
        m_impl->m_captureEpoch != epoch)
        return {};
    const auto compaction = m_impl->m_selection.exportLayoutCompaction();
    auto frozen =
        m_impl->m_exportService->freezeSelectionResult(selection, style, compaction, scale);
    if (!frozen.load)
        return {};
    return std::make_shared<ScreenshotExportArtifact>(ScreenshotExportSource::fromImageLoader(
        [guard, epoch, load = std::move(frozen.load)](QObject* receiver,
                                                      std::function<void(QImage)> done) {
            return guard && guard->m_impl->m_captureEpoch == epoch &&
                   load(receiver, std::move(done));
        },
        placement, screenshotSelectionClipboardAppearance(std::move(frozen.frame))));
}
bool ScreenshotController::mcpPinArtifact(std::shared_ptr<ScreenshotExportArtifact> artifact,
                                          std::function<void(bool)> completion) {
    Q_ASSERT(QThread::currentThread() == thread());
    if (!artifact || !m_impl->ensureExportFeature())
        return false;
    auto complete = [completion = std::move(completion)](bool ok, auto) { completion(ok); };
    if (const auto placement = artifact->imagePinPlacement()) {
        const auto& [screen, fit] = *placement;
        return screen && fit.valid &&
               m_impl->m_selectionExportUiServices->presentPinnedImageArtifact(
                   std::move(artifact), screen, fit.nativeGeometry, fit.initialWindowSize,
                   std::move(complete));
    }
    const auto request = m_impl->m_exportService->preparePinnedSelection(
        m_impl->m_selection.pixelSelection(), m_impl->m_selection.resultStyle(),
        m_impl->m_selection.exportLayoutCompaction());
    if (!request)
        return false;
    return m_impl->m_selectionExportUiServices->presentPinnedArtifact(*request, std::move(artifact),
                                                                      std::move(complete));
}

bool ScreenshotController::mcpPresentDocument(ScreenshotHistoryEntry entry,
                                              std::function<void(bool)> completion) {
    if (entry.displays.isEmpty() || entry.canvasHistory.isEmpty() || !m_impl->canBeginCapture() ||
        m_impl->m_pendingMcpDocument)
        return false;
    m_impl->m_pendingMcpDocument = std::move(entry);
    m_impl->m_pendingMcpDocumentCompletion = std::move(completion);
    QString error;
    if (mcpBegin({{QStringLiteral("presentation"), QStringLiteral("visible")}}, &error))
        return true;
    m_impl->m_pendingMcpDocument.reset();
    m_impl->m_pendingMcpDocumentCompletion = {};
    return false;
}

ScreenRecordingController* ScreenshotController::automationRecordingController() {
    return m_impl->ensureRecordingFeature() ? m_impl->m_screenRecordingController.get() : nullptr;
}

ScreenshotQrRecognitionPort* ScreenshotController::mcpQrRecognition() {
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
    return m_impl->ensureRecognitionFeature() ? m_impl->m_qrRecognition.get() : nullptr;
#else
    return nullptr;
#endif
}

void ScreenshotController::mcpPinnedImage(const QString& id,
                                          std::function<void(QImage, QString)> completion) {
    auto* window = m_impl->m_groupManager ? m_impl->m_groupManager->liveWindow(id) : nullptr;
    auto artifact = window ? window->automationArtifact() : nullptr;
    if (!artifact) {
        completion({}, QStringLiteral("pinned_not_available"));
        return;
    }
    const auto done = std::make_shared<std::function<void(QImage, QString)>>(std::move(completion));
    if (!artifact->requestImage(this, [artifact, done](ScreenshotExportImageResult result) {
            (*done)(std::move(result.image), std::move(result.error));
        }))
        (*done)({}, QStringLiteral("queue_full"));
}

bool ScreenshotController::mcpPinContent(ScreenshotClipboardContent content,
                                         std::function<void(bool)> completion) {
    if (!content.isValid() || !m_impl->ensureExportFeature())
        return false;
    QScreen* screen = QGuiApplication::screenAt(QCursor::pos());
    if (!screen)
        screen = QGuiApplication::primaryScreen();
    if (!screen)
        return false;
    const qreal scale = content.isFormattedText() ? content.formattedTextDevicePixelRatio
                                                  : screen->devicePixelRatio();
    const auto geometry = screenshotClipboardPinGeometry(
        content.placement, content.image.size(),
        snow_shot::presentation::pinnedImageWindowSize(content.image, scale), screen,
        snow_shot::storage::PinToScreenSettings().autoResizeWindow());
    return m_impl->m_selectionExportUiServices->presentDecodedContent(
        std::move(content), geometry.screen, geometry.fit,
        snow_shot::storage::PinnedWindowCreationSource::Other,
        [completion = std::move(completion)](bool ok, QImage) {
            if (completion)
                completion(ok);
        });
}

bool ScreenshotController::mcpPinDocument(ScreenshotPinnedSelectionRequest pin, QImage image,
                                          std::function<void(bool)> completion) {
    Q_ASSERT(QThread::currentThread() == thread());
    if (!m_impl->ensureExportFeature())
        return false;
    QScreen* screen = QGuiApplication::screenAt(QCursor::pos());
    if (!screen)
        screen = QGuiApplication::primaryScreen();
    return m_impl->m_selectionExportUiServices->presentSelectionOnScreen(
        std::move(pin), std::move(image), screen,
        snow_shot::storage::PinToScreenSettings().autoResizeWindow(), std::move(completion));
}

#include "screenshotmcpcommands_p.h"
