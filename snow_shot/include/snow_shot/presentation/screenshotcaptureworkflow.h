#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTCAPTUREWORKFLOW_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTCAPTUREWORKFLOW_H

#include "snow_shot/presentation/firstpresentation.h"
#include "snow_shot/presentation/screenshotcaptureworkflowports.h"
#include "snow_shot/presentation/screenshotintelligentselectionmodel.h"
#include "snow_shot/presentation/screenshottypes.h"

#include "snow_shot/presentation/screenshotstartupcontext.h"
#include <QCursor>
#include <QTimer>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

struct ScreenshotCaptureState;
class ScreenshotDisplaySession;
class ScreenshotGeometryMapper;
class ScreenshotInteractionState;
class ScreenshotIntelligentSelectionModel;
class ScreenshotSelectionModel;

enum class ScreenshotCaptureFocusDisposition { RestorePrevious, KeepCurrent };

enum class ScreenshotCaptureEndReason { Cancel, Export, Restart, Shutdown };

enum class ScreenshotCaptureFailureReason { Acquisition, DisplayChange };

struct ScreenshotCapturePresentationCallbacks {
    std::function<void()> updateOverlayState;
    std::function<void()> updateColorPicker;
    // Session readiness after visible reveal (or silent readiness). The first frame always
    // has captured pixels, but smart selection may still be running after its wait expires.
    // Presentation callbacks are synchronous and may cancel or replace the session.
    std::function<void()> capturePresented;
    std::function<void()> beforeCapturePresented = []() {};
    std::function<void()> resetPresentation = []() {};
    std::function<void()> endInteractions = []() {};
};

struct ScreenshotCaptureWorkflowContext {
    ScreenshotCaptureState& state;
    ScreenshotCaptureRuntimePort& runtime;
    ScreenshotGeometryMapper& geometry;
    ScreenshotDisplaySession& displaySession;
    ScreenshotInteractionState& interaction;
    ScreenshotSelectionModel& selection;
    ScreenshotIntelligentSelectionModel& intelligentSelection;
    ScreenshotCapturePresentationCallbacks presentation;
    std::function<void(ScreenshotCaptureEndReason)> captureTerminated{};
    std::function<snow_shot::SmartSelectionMode()> smartSelectionMode = []() {
        return snow_shot::SmartSelectionMode::WindowSubElement;
    };
    std::function<void()> refreshCanvasCreationStyles = []() {};
    std::function<void()> restoreSelectionPreferences = []() {};
    std::function<bool()> restoreOriginalScreenColors = []() { return true; };
    std::function<bool()> showCursor = []() { return false; };
    std::function<void(bool, const QString&)> recaptureCompleted = [](bool, const QString&) {};
    std::function<QPoint()> cursorPosition = [] { return QCursor::pos(); };
    // Navigation's live desktop backup belongs to the ending capture, not its exports.
    std::function<void()> releaseCaptureHistory = []() {};
    std::function<bool()> screenshotSoundNotification = []() { return false; };
    std::function<void()> playShutterSound = []() {};
    std::function<void(bool)> captureStarting = [](bool) {};
    std::function<void(ScreenshotCaptureFocusDisposition)> captureEnding =
        [](ScreenshotCaptureFocusDisposition) {};
    // Runs after presentation teardown, unlike captureTerminated's model cleanup hook.
    std::function<void()> captureEnded = []() {};
    std::function<void(ScreenshotCaptureFailureReason)> captureFailed =
        [](ScreenshotCaptureFailureReason) {};
};

class ScreenshotCaptureWorkflow final : private ScreenshotCaptureWorkerEventSink {
  public:
    explicit ScreenshotCaptureWorkflow(ScreenshotCaptureWorkflowContext context);
    ~ScreenshotCaptureWorkflow() override;

    void prewarmResources();
    void setCaptureSuspended(bool suspended);
    [[nodiscard]] bool captureSuspended() const;
    enum class StartMode { Normal, ExternalDrag };
    enum class ToolbarPreparation { Prewarm, OnDemand };
    enum class ToolbarVisibility { ShowAfterSelection, Suppressed };
    enum class PresentationMode { Visible, Minimal, Silent };
    struct StartOptions {
        StartMode mode = StartMode::Normal;
        ToolbarPreparation toolbarPreparation = ToolbarPreparation::Prewarm;
        ToolbarVisibility toolbarVisibility = ToolbarVisibility::ShowAfterSelection;
        PresentationMode presentation = PresentationMode::Visible;
        std::function<void()> beforeAcquisition{};
        snow_shot::presentation::FirstPresentation firstPresentation{};
    };
    void startCapture(StartOptions options);
    [[nodiscard]] bool startRecapture(const QVector<std::uint32_t>& excludedWindowIds = {});
    [[nodiscard]] bool recaptureInProgress() const;
    [[nodiscard]] bool suppressCaptureToolbar() const;
    // Explicit editing commands may replace a quick action's hidden toolbar policy.
    // Silent capture sessions retain their presentation policy.
    void enableCaptureToolbar();
    void cancelCapture(ScreenshotCaptureFocusDisposition focus =
                           ScreenshotCaptureFocusDisposition::RestorePrevious);
    void finishCaptureForExport(ScreenshotCaptureFocusDisposition focus,
                                std::optional<quint64> deferredGeneration = std::nullopt);
    void completeDeferredExportCleanup(quint64 generation);
    void shutdown();
    void handleInitialSmartSelectionResolved(quint64 sessionId);

    void destroyDisplayPool();
    void shutdownCaptureWorker();
    void handleDisplayConfigurationChanged();
    void handleDisplayRecovery();

  private:
    friend class ScreenshotControllerTestAccess;
    void failCaptureForDisplayChange();
    void failCapture(ScreenshotCaptureFailureReason reason);
    void endCapture(ScreenshotCaptureEndReason reason, ScreenshotCaptureFocusDisposition focus,
                    std::optional<quint64> deferredGeneration = std::nullopt);
    void clearCapturePresentationReadiness();
    void resetCaptureModels();
    enum class NextUse { Idle, Capture };
    void initializeResources(NextUse next);
    void releaseCaptureResources(NextUse next);
    void finishResourceTransition(bool canvasReady, NextUse next);
    void destroyRuntime();
    void beginCapturePreparation(quint64 sessionId, std::function<void()> beforeAcquisition);
    [[nodiscard]] bool beginCapturePresentation(quint64 sessionId);
    void prepareOverlayPresentation(quint64 sessionId);
    void finishCapturePreparation(const ScreenshotCaptureResult& result);
    void finishRecapturePreparation(const ScreenshotCaptureResult& result);
    void completeRecapture(bool succeeded, const QString& errorMessage = {});
    void showCapturePresentationWhenReady(quint64 sessionId);
    void enterOverlaySelectionModeAtCursor();
    void handleLayoutReady(const ScreenshotCaptureLayout& layout) override;
    void handleCaptureFinished(const ScreenshotCaptureResult& result) override;
    void handleLayoutRefreshed(quint64 requestId, bool ok) override;
    void prewarmOverlayPool();
    void scheduleLayoutRefresh();
    [[nodiscard]] bool resetCanvasRuntimeState();
    [[nodiscard]] bool capturePresentationPrepared(quint64 sessionId) const;

    std::shared_ptr<ScreenshotStartupContext> m_startup;
    ScreenshotCaptureWorkflowContext m_context;
    ScreenshotCaptureState& m_state;
    quint64 m_preparedPresentationSessionId = 0;
    quint64 m_capturedPresentationSessionId = 0;
    QTimer m_initialSelectionWait;
    quint64 m_visiblePresentationSessionId = 0;
    std::optional<quint64> m_deferredExportGeneration;
    bool m_recaptureInProgress = false;
    bool m_captureSuspended = false;
    quint64 m_recaptureRequestId = 0;
    quint64 m_nextRecaptureRequestId = 0;
    quint64 m_layoutRevision = 0;
    quint64 m_appliedLayoutRevision = 0;
    quint64 m_layoutRefreshInFlight = 0;
    std::function<void()> m_firstPresentation;
    StartMode m_startMode = StartMode::Normal;
    ToolbarPreparation m_toolbarPreparation = ToolbarPreparation::Prewarm;
    ToolbarVisibility m_toolbarVisibility = ToolbarVisibility::ShowAfterSelection;
};

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTCAPTUREWORKFLOW_H
