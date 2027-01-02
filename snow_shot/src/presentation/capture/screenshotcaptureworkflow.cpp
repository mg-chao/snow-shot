#include "snow_shot/presentation/screenshotcaptureworkflow.h"

#include "screenshotcaptureperfinstrumentation.h"
#include "../pinned/screenshotpintoperfinstrumentation.h"
#include "snow_shot/presentation/screenshotcapturedisplaymodelreconciler.h"
#include "snow_shot/presentation/screenshotcapturestate.h"
#include "snow_shot/presentation/screenshotdisplaysession.h"
#include "snow_shot/presentation/screenshotgeometry.h"
#include "snow_shot/presentation/screenshotintelligentselectionmodel.h"
#include "snow_shot/presentation/screenshotinteractionstate.h"
#include "snow_shot/presentation/screenshotselectionmodel.h"

#include <QCursor>
#include <QDebug>
#include <QGuiApplication>
#include <QScreen>
#include <QSet>

#include <algorithm>
#include <chrono>
#include <utility>

#if defined(Q_OS_WIN) || defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace {
// Allow one foreground selector query (QueryControl::foreground) in parallel with capture.
constexpr auto kInitialSelectionWait = std::chrono::milliseconds(168);

bool hasGuiApplication() {
    return qobject_cast<QGuiApplication*>(QCoreApplication::instance()) != nullptr;
}

} // namespace

ScreenshotCaptureWorkflow::ScreenshotCaptureWorkflow(ScreenshotCaptureWorkflowContext context)
    : m_startup(std::make_shared<ScreenshotStartupContext>()), m_context(std::move(context)),
      m_state(m_context.state) {
    m_initialSelectionWait.setSingleShot(true);
    m_initialSelectionWait.setTimerType(Qt::PreciseTimer);
    m_initialSelectionWait.callOnTimeout([this] {
        SNOW_SHOT_CAPTURE_PERF_MILESTONE("selector.initial_wait_expired");
        showCapturePresentationWhenReady(m_state.sessionId);
    });
    m_context.runtime.setEventSink(this);
    m_context.displaySession.startup = m_startup;
}

ScreenshotCaptureWorkflow::~ScreenshotCaptureWorkflow() {
    m_initialSelectionWait.stop();
    completeRecapture(false);
    m_context.runtime.setEventSink(nullptr);
    m_context.displaySession.startup.reset();
}

void ScreenshotCaptureWorkflow::prewarmResources() {
    if (m_state.sessionState != ScreenshotSessionState::IdleCold || m_state.captureInProgress ||
        !m_context.interaction.inactive()) {
        return;
    }
    SNOW_SHOT_CAPTURE_PERF_MILESTONE("idle.kernel_prepare_started");
    initializeResources(NextUse::Idle);
    SNOW_SHOT_CAPTURE_PERF_MILESTONE("idle.kernel_prepared");
}

bool ScreenshotCaptureWorkflow::suppressCaptureToolbar() const {
    return m_toolbarVisibility == ToolbarVisibility::Suppressed;
}

void ScreenshotCaptureWorkflow::enableCaptureToolbar() {
    if (!m_state.presentationSuppressed) {
        m_toolbarVisibility = ToolbarVisibility::ShowAfterSelection;
        m_context.displaySession.minimalMode = false;
    }
}

void ScreenshotCaptureWorkflow::setCaptureSuspended(bool suspended) {
    m_captureSuspended = suspended;
    if (!suspended)
        scheduleLayoutRefresh();
}

bool ScreenshotCaptureWorkflow::captureSuspended() const {
    return m_captureSuspended;
}

void ScreenshotCaptureWorkflow::startCapture(StartOptions options) {
    const auto mode = options.mode;
    const auto presentation = options.presentation;
    if (m_captureSuspended || (!m_state.idle() && !m_state.active()))
        return;
    m_context.captureStarting(presentation != PresentationMode::Silent);
    const QPoint initialCursorGlobalPosition = m_context.cursorPosition();
    const bool coldStart = m_state.sessionState == ScreenshotSessionState::IdleCold;
    if (m_state.active()) {
        endCapture(ScreenshotCaptureEndReason::Restart,
                   ScreenshotCaptureFocusDisposition::KeepCurrent);
    } else if (m_state.sessionState == ScreenshotSessionState::IdlePendingExport) {
        releaseCaptureResources(NextUse::Capture);
    }
    if (!m_state.idle())
        return;
    SNOW_SHOT_CAPTURE_PERF_BEGIN("overlay", 0, 0);
    SNOW_SHOT_CAPTURE_PERF_MILESTONE("workflow.start");
    SNOW_SHOT_CAPTURE_PERF_COUNTER("workflow.cold_start", coldStart ? 1 : 0);
    if (coldStart)
        initializeResources(NextUse::Capture);
    if (m_state.sessionState != ScreenshotSessionState::IdlePrepared) {
        SNOW_SHOT_CAPTURE_PERF_FINISH(false);
        return;
    }
    if (!m_context.runtime.captureWorkerCreated()) {
        m_context.runtime.ensureCaptureWorker();
    }
    m_firstPresentation = options.firstPresentation.take();
    const quint64 sessionId = ++m_state.sessionId;
    m_startMode = mode;
    m_toolbarPreparation = options.toolbarPreparation;
    m_toolbarVisibility = options.toolbarVisibility;
    m_state.presentationSuppressed = presentation == PresentationMode::Silent;
    m_context.displaySession.minimalMode = presentation == PresentationMode::Minimal;
    m_state.restoreOriginalScreenColors = m_context.restoreOriginalScreenColors();
    m_state.captureCursor = true;
    m_context.displaySession.cursorVisible = m_context.showCursor();
    m_context.displaySession.cursorAvailable = false;
    m_state.sessionState = ScreenshotSessionState::Capturing;
    m_state.captureInProgress = true;
    clearCapturePresentationReadiness();
    m_context.restoreSelectionPreferences();
    m_context.interaction.beginCapture();
    m_context.intelligentSelection.beginCaptureSession(mode == StartMode::ExternalDrag
                                                           ? snow_shot::SmartSelectionMode::Disabled
                                                           : m_context.smartSelectionMode());
    *m_startup = {};
    m_startup->sessionId = sessionId;
    m_startup->invocationLogicalPosition = initialCursorGlobalPosition;
    m_startup->logicalPosition = initialCursorGlobalPosition;
    m_startup->anchorCursor = mode != StartMode::ExternalDrag;
    m_startup->phase = ScreenshotStartupContext::Phase::Preparing;
    if (!m_state.presentationSuppressed)
        m_context.runtime.createColorPicker(initialCursorGlobalPosition);
    if (m_context.screenshotSoundNotification())
        m_context.playShutterSound();
    beginCapturePreparation(sessionId, std::move(options.beforeAcquisition));
}

bool ScreenshotCaptureWorkflow::startRecapture(const QVector<std::uint32_t>& excludedWindowIds) {
    if (m_captureSuspended || m_recaptureInProgress || m_state.captureInProgress ||
        m_state.sessionState != ScreenshotSessionState::Editing ||
        !m_context.interaction.moveToolActive()) {
        return false;
    }
    if (!m_context.runtime.captureWorkerCreated()) {
        m_context.runtime.ensureCaptureWorker();
    }

    m_state.restoreOriginalScreenColors = m_context.restoreOriginalScreenColors();
    m_state.captureCursor = true;
    m_recaptureInProgress = true;
    m_recaptureRequestId = ++m_nextRecaptureRequestId;
    m_context.runtime.captureAsync(ScreenshotCaptureRequest{m_recaptureRequestId,
                                                            m_layoutRevision,
                                                            m_state.restoreOriginalScreenColors,
                                                            m_state.captureCursor,
                                                            ScreenshotCapturePurpose::Recapture,
                                                            {},
                                                            excludedWindowIds});
    return true;
}

bool ScreenshotCaptureWorkflow::recaptureInProgress() const {
    return m_recaptureInProgress;
}

void ScreenshotCaptureWorkflow::handleInitialSmartSelectionResolved(quint64 sessionId) {
    if (sessionId != m_state.sessionId || !m_initialSelectionWait.isActive()) {
        return;
    }

    SNOW_SHOT_CAPTURE_PERF_MILESTONE("selector.initial_resolved");
    m_initialSelectionWait.stop();
    showCapturePresentationWhenReady(sessionId);
}

void ScreenshotCaptureWorkflow::failCaptureForDisplayChange() {
    ++m_layoutRevision;
    failCapture(ScreenshotCaptureFailureReason::DisplayChange);
}

void ScreenshotCaptureWorkflow::failCapture(ScreenshotCaptureFailureReason reason) {
    const auto failedSession = m_state.sessionId;
    m_context.captureFailed(reason);
    if (failedSession == m_state.sessionId)
        cancelCapture();
}

void ScreenshotCaptureWorkflow::cancelCapture(ScreenshotCaptureFocusDisposition focus) {
    endCapture(ScreenshotCaptureEndReason::Cancel, focus);
}

void ScreenshotCaptureWorkflow::finishCaptureForExport(ScreenshotCaptureFocusDisposition focus,
                                                       std::optional<quint64> deferredGeneration) {
    SNOW_SHOT_PIN_PERF_SCOPE("cleanup.cancel_capture_for_export");
    endCapture(ScreenshotCaptureEndReason::Export, focus, deferredGeneration);
}

void ScreenshotCaptureWorkflow::endCapture(ScreenshotCaptureEndReason reason,
                                           ScreenshotCaptureFocusDisposition focus,
                                           std::optional<quint64> deferredGeneration) {
    if (!m_state.active())
        return;

    auto pending = std::exchange(m_firstPresentation, {});
    if (reason == ScreenshotCaptureEndReason::Shutdown)
        pending = {};
    snow_shot::presentation::FirstPresentation completion(std::move(pending));

    // Publish both retirement and the export token before any reentrant callback.
    m_state.sessionState = ScreenshotSessionState::Releasing;
    m_deferredExportGeneration = deferredGeneration;
    ++m_state.sessionId;
    m_state.captureInProgress = false;
    clearCapturePresentationReadiness();
    *m_startup = {};

    if (deferredGeneration) {
        SNOW_SHOT_CAPTURE_PERF_MILESTONE("workflow.export_cancel_requested");
        SNOW_SHOT_PIN_PERF_MILESTONE("cleanup.export_cancel_started");
    } else {
        SNOW_SHOT_CAPTURE_PERF_MILESTONE("workflow.cancel_requested");
        SNOW_SHOT_CAPTURE_PERF_FINISH(false);
    }

    // A restart retains the original invocation's focus restoration target.
    if (reason == ScreenshotCaptureEndReason::Cancel ||
        reason == ScreenshotCaptureEndReason::Export)
        m_context.captureEnding(focus);
    m_context.presentation.endInteractions();
    completeRecapture(false);
    {
        SNOW_SHOT_PIN_PERF_SCOPE("cleanup.hide_overlays_immediately");
        m_context.runtime.hideOverlayWindowsImmediately(m_context.displaySession);
    }
    SNOW_SHOT_PIN_PERF_MILESTONE("controller.presentation_hidden");
    {
        SNOW_SHOT_PIN_PERF_SCOPE("cleanup.cancel_active_capture");
        m_context.runtime.cancelActiveCapture();
    }
    if (m_context.captureTerminated) {
        SNOW_SHOT_PIN_PERF_SCOPE("cleanup.capture_terminated");
        m_context.captureTerminated(reason);
    }
    {
        SNOW_SHOT_PIN_PERF_SCOPE("cleanup.finish_capture_session");
        resetCaptureModels();
        m_context.displaySession.minimalMode = false;
        m_context.runtime.releaseColorPicker();
        m_context.releaseCaptureHistory();
    }
    if (reason == ScreenshotCaptureEndReason::Shutdown ||
        m_state.sessionState == ScreenshotSessionState::Shutdown) {
        destroyRuntime();
        return;
    }

    const bool restarting = reason == ScreenshotCaptureEndReason::Restart;
    if (m_deferredExportGeneration)
        m_state.sessionState = ScreenshotSessionState::IdlePendingExport;
    else
        releaseCaptureResources(restarting ? NextUse::Capture : NextUse::Idle);

    if (!restarting && m_state.idle()) {
        scheduleLayoutRefresh();
        m_context.captureEnded();
    }
}

void ScreenshotCaptureWorkflow::clearCapturePresentationReadiness() {
    m_preparedPresentationSessionId = 0;
    m_capturedPresentationSessionId = 0;
    m_initialSelectionWait.stop();
    m_visiblePresentationSessionId = 0;
}

void ScreenshotCaptureWorkflow::resetCaptureModels() {
    m_context.interaction.reset();
    m_context.selection.reset();
    m_context.intelligentSelection.reset();
    if (m_context.presentation.resetPresentation) {
        m_context.presentation.resetPresentation();
    }
}

void ScreenshotCaptureWorkflow::initializeResources(NextUse next) {
    m_state.sessionState = ScreenshotSessionState::Prewarming;
    // Native preparation is opportunistic. Only a clean document permits reuse.
    if (next == NextUse::Idle)
        m_context.runtime.prepareAsync();
    resetCaptureModels();
    finishResourceTransition(resetCanvasRuntimeState(), next);
}

void ScreenshotCaptureWorkflow::releaseCaptureResources(NextUse next) {
    m_state.sessionState = ScreenshotSessionState::Releasing;
    m_deferredExportGeneration.reset();
    bool canvasReady;
    {
        SNOW_SHOT_PIN_PERF_SCOPE("cleanup.release_selector_cache");
        m_context.runtime.releaseSelectorCache();
    }
    {
        SNOW_SHOT_PIN_PERF_SCOPE("cleanup.reset_canvas_runtime");
        canvasReady = resetCanvasRuntimeState();
    }
    {
        SNOW_SHOT_PIN_PERF_SCOPE("cleanup.release_overlays");
        m_context.runtime.releaseCaptureResources(m_context.displaySession);
    }
    m_context.displaySession.cursorAvailable = false;
    m_context.displaySession.cursorVisible = false;
    m_context.geometry.clear();
    finishResourceTransition(canvasReady, next);
}

void ScreenshotCaptureWorkflow::finishResourceTransition(bool canvasReady, NextUse next) {
    const bool rejected = !canvasReady && next == NextUse::Capture;
    if (m_state.sessionState != ScreenshotSessionState::Shutdown) {
        if (canvasReady && next == NextUse::Idle) {
            prewarmOverlayPool();
        } else if (rejected) {
            // Balance the admitted request's activity and focus hooks. No new session
            // owns the canvas, so there is nothing to hide or release a second time.
            m_context.captureFailed(ScreenshotCaptureFailureReason::Acquisition);
            m_context.captureEnding(ScreenshotCaptureFocusDisposition::RestorePrevious);
            if (m_context.captureTerminated)
                m_context.captureTerminated(ScreenshotCaptureEndReason::Cancel);
        }
    }
    if (m_state.sessionState == ScreenshotSessionState::Shutdown) {
        destroyRuntime();
        return;
    }
    m_state.sessionState =
        canvasReady ? ScreenshotSessionState::IdlePrepared : ScreenshotSessionState::IdleCold;
    if (rejected)
        m_context.captureEnded();
}

void ScreenshotCaptureWorkflow::completeDeferredExportCleanup(quint64 generation) {
    if (m_deferredExportGeneration != generation)
        return;
    // A nested event loop may finish the export before endCapture returns. Leave
    // the release to that stack frame until the last consumer has detached.
    if (m_state.sessionState == ScreenshotSessionState::Releasing) {
        m_deferredExportGeneration.reset();
        return;
    }
    if (m_state.sessionState == ScreenshotSessionState::IdlePendingExport) {
        SNOW_SHOT_PIN_PERF_SCOPE("cleanup.deferred_export_cleanup");
        releaseCaptureResources(NextUse::Idle);
    }
}

void ScreenshotCaptureWorkflow::destroyDisplayPool() {
    m_deferredExportGeneration.reset();
    clearCapturePresentationReadiness();
    m_context.runtime.destroyDisplayPool(m_context.displaySession);
    m_context.geometry.clear();
}

void ScreenshotCaptureWorkflow::shutdown() {
    if (m_state.sessionState == ScreenshotSessionState::Shutdown)
        return;
    if (m_state.active()) {
        endCapture(ScreenshotCaptureEndReason::Shutdown,
                   ScreenshotCaptureFocusDisposition::KeepCurrent);
    } else if (m_state.idle()) {
        destroyRuntime();
    } else {
        // The transition in progress owns the runtime until its callbacks return.
        m_state.sessionState = ScreenshotSessionState::Shutdown;
    }
}

void ScreenshotCaptureWorkflow::destroyRuntime() {
    m_state.sessionState = ScreenshotSessionState::Shutdown;
    destroyDisplayPool();
    shutdownCaptureWorker();
    m_context.runtime.destroySelectorService();
}

void ScreenshotCaptureWorkflow::shutdownCaptureWorker() {
    completeRecapture(false);
    m_context.runtime.shutdownCaptureWorker();
    m_layoutRefreshInFlight = 0;
}

void ScreenshotCaptureWorkflow::handleDisplayConfigurationChanged() {
    if (m_startup->phase == ScreenshotStartupContext::Phase::Preparing ||
        (m_startMode == StartMode::ExternalDrag &&
         (m_state.captureInProgress || m_context.interaction.dragging()))) {
        failCaptureForDisplayChange();
        return;
    }
    handleDisplayRecovery();
}

void ScreenshotCaptureWorkflow::handleDisplayRecovery() {
    if (m_context.runtime.captureWorkerCreated()) {
        ++m_layoutRevision;
        scheduleLayoutRefresh();
    }
}

void ScreenshotCaptureWorkflow::scheduleLayoutRefresh() {
    if ((!m_state.idle() && !m_state.active()) || m_appliedLayoutRevision == m_layoutRevision ||
        m_layoutRefreshInFlight || m_captureSuspended || m_state.captureInProgress ||
        m_recaptureInProgress || !m_context.runtime.captureWorkerCreated()) {
        return;
    }
    m_layoutRefreshInFlight = m_layoutRevision;
    m_context.runtime.refreshLayoutAsync(m_layoutRevision);
}

void ScreenshotCaptureWorkflow::beginCapturePreparation(quint64 sessionId,
                                                        std::function<void()> beforeAcquisition) {
    const bool cursorVisible = m_context.displaySession.cursorVisible;
    const bool preCapturePrepared =
        m_context.runtime.preparePreCaptureOverlayWindows(m_context.displaySession);
    m_context.displaySession.cursorVisible = cursorVisible;
    m_context.displaySession.cursorAvailable = false;
    m_context.displaySession.forEachActiveDisplay(
        [this](qsizetype slot, const CapturedDisplayModel& display) {
            m_startup->qtDisplays.push_back(display);
            m_startup->qtDisplaySlots.push_back(slot);
        });
    SNOW_SHOT_CAPTURE_PERF_MILESTONE("capture.overlay_prep_done");
    // Once Snow Shot's windows are excluded, start native acquisition at
    // once. The capture worker can initialize lazy GPU resources while the
    // UI thread prepares selector and presentation state.
    m_context.runtime.captureAsync(ScreenshotCaptureRequest{sessionId,
                                                            m_layoutRevision,
                                                            m_state.restoreOriginalScreenColors,
                                                            m_state.captureCursor,
                                                            ScreenshotCapturePurpose::Initial,
                                                            {},
                                                            {},
                                                            std::move(beforeAcquisition)});
    SNOW_SHOT_CAPTURE_PERF_MILESTONE("capture.async_dispatched");
    if (sessionId != m_state.sessionId || !m_state.captureInProgress) {
        return;
    }
    if (preCapturePrepared && m_startMode == StartMode::ExternalDrag &&
        !m_state.presentationSuppressed && m_toolbarPreparation == ToolbarPreparation::Prewarm) {
        m_context.runtime.prewarmToolbarSurface(m_context.displaySession);
    }
}

bool ScreenshotCaptureWorkflow::beginCapturePresentation(quint64 sessionId) {
    if (capturePresentationPrepared(sessionId) || sessionId != m_state.sessionId ||
        !m_state.captureInProgress || !m_context.displaySession.hasActiveDisplays()) {
        return false;
    }

    m_context.geometry.rebuild(m_context.displaySession);
    SNOW_SHOT_CAPTURE_PERF_COUNTER("startup.geometry_builds", 1);
    if (m_context.geometry.isEmpty()) {
        return false;
    }

    m_state.sessionState = ScreenshotSessionState::OverlayVisible;
    enterOverlaySelectionModeAtCursor();
    return true;
}

void ScreenshotCaptureWorkflow::prepareOverlayPresentation(quint64 sessionId) {
    if (sessionId != m_state.sessionId || !m_state.captureInProgress ||
        !m_context.displaySession.hasActiveDisplays()) {
        return;
    }

    m_preparedPresentationSessionId = sessionId;
    m_context.runtime.prepareDisplayModels(m_context.displaySession);
    if (m_context.presentation.updateOverlayState) {
        m_context.presentation.updateOverlayState();
    }
}

void ScreenshotCaptureWorkflow::finishCapturePreparation(const ScreenshotCaptureResult& result) {
    const quint64 sessionId = result.requestId;
    SNOW_SHOT_CAPTURE_PERF_MILESTONE("capture.ui_finish_entry");
    if (sessionId != m_state.sessionId || !m_state.captureInProgress) {
        return;
    }
    if (!result.succeeded || result.displays.isEmpty()) {
        if (result.failure.silent()) {
            cancelCapture();
            return;
        }
        if (result.failure.kind == snow_shot::CaptureFailure::Kind::DisplayChange) {
            failCaptureForDisplayChange();
            return;
        }
        if (!result.failure.detail.isEmpty())
            qWarning("Screenshot capture failed: %s", qPrintable(result.failure.detail));
        failCapture(ScreenshotCaptureFailureReason::Acquisition);
        return;
    }

    if (!m_startup->displays || result.displays.size() != m_startup->displays->size()) {
        failCaptureForDisplayChange();
        return;
    }
    QSet<QString> attached;
    bool layoutMatches = true;
    m_context.displaySession.forEachMutableActiveDisplay(
        [&](qsizetype, CapturedDisplayModel& display) {
            const auto found = std::find_if(result.displays.cbegin(), result.displays.cend(),
                                            [&](const CapturedDisplayModel& frame) {
                                                return frame.stableId == display.stableId;
                                            });
            if (found == result.displays.cend() || attached.contains(display.stableId) ||
                !startupFrameMatchesDisplay(display, *found) ||
                (hasGuiApplication() &&
                 (!display.screen || display.screen->geometry() != display.logicalRect))) {
                layoutMatches = false;
                return;
            }
            attached.insert(display.stableId);
            display.image = found->image;
            display.cursorPatch = found->cursorPatch;
            display.cursorPixelRect = found->cursorPixelRect;
            display.backend = found->backend;
        });
    if (!layoutMatches || attached.size() != result.displays.size()) {
        failCaptureForDisplayChange();
        return;
    }
    m_appliedLayoutRevision = std::max(m_appliedLayoutRevision, result.layoutRevision);
    m_state.captureInProgress = false;

    m_context.displaySession.cursorAvailable = result.cursorAvailable;
    m_context.runtime.applyDisplayModels(m_context.displaySession);
    if (sessionId != m_state.sessionId)
        return;
    if (m_context.presentation.updateOverlayState) {
        m_context.presentation.updateOverlayState();
    }
    if (sessionId != m_state.sessionId)
        return;
    SNOW_SHOT_CAPTURE_PERF_MILESTONE("capture.displays_applied");

    m_capturedPresentationSessionId = sessionId;
    showCapturePresentationWhenReady(sessionId);
    if (sessionId == m_state.sessionId)
        scheduleLayoutRefresh();
}

void ScreenshotCaptureWorkflow::finishRecapturePreparation(const ScreenshotCaptureResult& result) {
    if (!m_recaptureInProgress || result.requestId != m_recaptureRequestId) {
        return;
    }
    if (result.failure.silent()) {
        completeRecapture(false);
        return;
    }

    const bool validResult =
        result.succeeded && !result.displays.isEmpty() &&
        std::all_of(result.displays.cbegin(), result.displays.cend(), [](const auto& display) {
            return display.active && !display.image.isNull() && !display.physicalRect.isEmpty();
        });
    if (!validResult) {
        if (result.succeeded ||
            result.failure.kind == snow_shot::CaptureFailure::Kind::DisplayChange)
            ++m_layoutRevision;
        completeRecapture(false, result.failure.detail.isEmpty()
                                     ? QStringLiteral("Screenshot recapture returned invalid data")
                                     : result.failure.detail);
        return;
    }

    QVector<CapturedDisplayModel> previousDisplays;
    previousDisplays.reserve(m_context.displaySession.size());
    m_context.displaySession.forEachDisplay(
        [&previousDisplays](qsizetype, const CapturedDisplayModel& display) {
            previousDisplays.push_back(display);
        });

    ScreenshotCaptureDisplayModelReconciler::applySnapshots(m_context.displaySession,
                                                            result.displays);
    m_context.geometry.clear();
    m_context.geometry.rebuild(m_context.displaySession);
    if (!m_context.displaySession.hasActiveDisplays() || m_context.geometry.isEmpty()) {
        ++m_layoutRevision;
        ScreenshotCaptureDisplayModelReconciler::applySnapshots(m_context.displaySession,
                                                                previousDisplays);
        m_context.geometry.clear();
        m_context.geometry.rebuild(m_context.displaySession);
        completeRecapture(false, QStringLiteral("Screenshot recapture geometry is invalid"));
        return;
    }

    m_context.displaySession.cursorAvailable = result.cursorAvailable;
    m_context.runtime.applyDisplayModels(m_context.displaySession);
    if (m_context.presentation.updateOverlayState) {
        m_context.presentation.updateOverlayState();
    }
    if (m_context.presentation.updateColorPicker) {
        m_context.presentation.updateColorPicker();
    }
    m_appliedLayoutRevision = std::max(m_appliedLayoutRevision, result.layoutRevision);
    completeRecapture(true);
}

void ScreenshotCaptureWorkflow::completeRecapture(bool succeeded, const QString& errorMessage) {
    if (!m_recaptureInProgress) {
        return;
    }
    m_recaptureInProgress = false;
    m_recaptureRequestId = 0;
    if (m_context.recaptureCompleted) {
        m_context.recaptureCompleted(succeeded, errorMessage);
    }
    scheduleLayoutRefresh();
}

void ScreenshotCaptureWorkflow::showCapturePresentationWhenReady(quint64 sessionId) {
    if (sessionId != m_state.sessionId || m_capturedPresentationSessionId != sessionId ||
        m_visiblePresentationSessionId == sessionId ||
        !m_context.displaySession.hasActiveDisplays()) {
        return;
    }
    if (m_initialSelectionWait.isActive()) {
        return;
    }

    if (hasGuiApplication() &&
        std::any_of(
            m_startup->qtDisplays.cbegin(), m_startup->qtDisplays.cend(), [](const auto& d) {
                return !d.screen || d.screen->geometry() != d.logicalRect ||
                       ScreenshotGeometryMapper::physicalRectForScreen(*d.screen) != d.physicalRect;
            })) {
        failCaptureForDisplayChange();
        return;
    }
    m_visiblePresentationSessionId = sessionId;
    if (m_context.presentation.beforeCapturePresented) {
        m_context.presentation.beforeCapturePresented();
    }
    if (sessionId != m_state.sessionId) {
        return;
    }
    SNOW_SHOT_CAPTURE_PERF_MILESTONE("presentation.reveal_begin");

    // Give fast selections a stable first frame. After the deadline the selector can
    // still update the visible overlay through its normal hover path.
    // A global-mouse drag is already in progress when this frame arrives, so
    // reveal it frame-paced: the first paint runs as a queued update instead of
    // a synchronous commit, letting paced drag updates interleave ahead of it.
    const ScreenshotOverlayShowMode revealMode =
        m_startMode == StartMode::ExternalDrag ? ScreenshotOverlayShowMode::CapturedImageFramePaced
                                               : ScreenshotOverlayShowMode::CapturedImage;
    if (!m_state.presentationSuppressed)
        m_context.runtime.showOverlayWindows(m_context.displaySession, revealMode);
    // Native show and all presentation callbacks may synchronously retire this session.
    // View generations protect individual windows, not this workflow's continuation.
    if (sessionId != m_state.sessionId)
        return;
#ifdef Q_OS_WIN
    SNOW_SHOT_CAPTURE_PERF_FLUSH_COMPOSITION();
    SNOW_SHOT_CAPTURE_PERF_MILESTONE("presentation.composited");
#endif
    SNOW_SHOT_CAPTURE_PERF_FINISH(true);
    // OverlayVisible also covers layout preparation. Only a successful reveal settles
    // presentation. Detach before observers can synchronously cancel or restart capture.
    snow_shot::presentation::FirstPresentation completion(std::exchange(m_firstPresentation, {}));
    m_startup->phase = ScreenshotStartupContext::Phase::Revealed;
    if (m_startMode != StartMode::ExternalDrag && !m_state.presentationSuppressed &&
        m_context.presentation.updateColorPicker) {
        m_context.presentation.updateColorPicker();
    }
    if (sessionId != m_state.sessionId)
        return;
    if (m_context.presentation.capturePresented) {
        m_context.presentation.capturePresented();
    }
    if (sessionId != m_state.sessionId)
        return;
    if (!m_state.presentationSuppressed &&
        m_context.selection.regionType() == ScreenshotRegionType::Rectangle &&
        m_startMode != StartMode::ExternalDrag &&
        m_context.intelligentSelection.smartSelectionEnabled() &&
        !m_context.runtime.selectorReady() && !m_context.runtime.selectorRefreshInFlight()) {
        m_context.runtime.startWorkflowRefresh();
    }
}

void ScreenshotCaptureWorkflow::enterOverlaySelectionModeAtCursor() {
    if (m_state.presentationSuppressed ||
        (m_startMode != StartMode::ExternalDrag &&
         !m_context.intelligentSelection.smartSelectionEnabled())) {
        m_context.interaction.enterOverlayVisible(false);
        m_context.intelligentSelection.clearTransientState();
        m_context.runtime.clearSelectorSelection();
        return;
    }
    if (m_startMode != StartMode::ExternalDrag &&
        m_context.selection.regionType() != ScreenshotRegionType::Rectangle) {
        m_context.interaction.enterOverlayVisible(false);
        m_context.intelligentSelection.clearTransientState();
        m_context.runtime.clearSelectorSelection();
        return;
    }
    if (m_startMode == StartMode::ExternalDrag) {
        m_context.interaction.enterOverlayVisible(false);
        static_cast<void>(
            m_context.interaction.enterSelectionDrag(ScreenshotSelectionDragMode::Marquee));
        m_context.intelligentSelection.clearTransientState();
        m_context.runtime.clearSelectorSelection();
        return;
    }
    bool selectorReady = m_context.runtime.selectorReady();
    bool selectorRefreshInFlight = m_context.runtime.selectorRefreshInFlight();
    if (!selectorRefreshInFlight && !selectorReady) {
        m_context.runtime.startWorkflowRefresh();
        selectorRefreshInFlight = m_context.runtime.selectorRefreshInFlight();
        selectorReady = m_context.runtime.selectorReady();
    }

    const bool selectorCanRespond = selectorRefreshInFlight || selectorReady;
    m_context.interaction.enterOverlayVisible(selectorCanRespond);
    m_context.intelligentSelection.clearPress();
    m_context.runtime.clearSelectorSelection();
    if (!selectorCanRespond) {
        return;
    }

    if (!m_context.runtime.selectorHitTestInFlight()) {
        const quint64 sessionId = m_state.sessionId;
        m_initialSelectionWait.start(kInitialSelectionWait);
        if (!m_context.runtime.updateSelectorSelectionAt(m_startup->physicalPosition) &&
            sessionId == m_state.sessionId) {
            m_initialSelectionWait.stop();
            showCapturePresentationWhenReady(sessionId);
        }
    }
}

void ScreenshotCaptureWorkflow::handleLayoutReady(const ScreenshotCaptureLayout& layout) {
    if (layout.requestId != m_state.sessionId || !m_state.captureInProgress || m_startup->displays)
        return;
    const auto matched = matchStartupDisplays(
        m_startup->qtDisplays, m_startup->qtDisplaySlots, layout.displays,
        [](const CapturedDisplayModel& qt) {
            if (!hasGuiApplication())
                return true;
            return qt.screen && qt.screen->geometry() == qt.logicalRect &&
                   ScreenshotGeometryMapper::physicalRectForScreen(*qt.screen) == qt.physicalRect;
        });
    if (!matched) {
        failCaptureForDisplayChange();
        return;
    }
    QVector<CapturedDisplayModel> resolved;
    resolved.reserve(matched->size());
    for (const StartupDisplayBinding& binding : *matched) {
        m_context.displaySession.displayAt(binding.slot) = binding.display;
        resolved.push_back(binding.display);
    }
    m_startup->layoutGeneration = layout.generation;
    m_startup->displays = std::make_shared<const QVector<CapturedDisplayModel>>(resolved);
    const CapturedDisplayModel* owner = nullptr;
    for (const auto& display : *m_startup->displays)
        if (ScreenshotHalfOpenRect::fromRect(display.logicalRect)
                .contains(m_startup->logicalPosition)) {
            owner = &display;
            break;
        }
    if (!owner) {
        const auto primary =
            std::find_if(m_startup->displays->cbegin(), m_startup->displays->cend(),
                         [](const auto& d) { return d.primary; });
        owner = primary == m_startup->displays->cend() ? &m_startup->displays->first() : &*primary;
        m_startup->logicalPosition =
            QPoint(std::clamp(m_startup->logicalPosition.x(), owner->logicalRect.left(),
                              owner->logicalRect.right()),
                   std::clamp(m_startup->logicalPosition.y(), owner->logicalRect.top(),
                              owner->logicalRect.bottom()));
    }
    m_startup->displayId = owner->stableId;
    m_context.displaySession.forEachActiveDisplay(
        [&](qsizetype slot, const CapturedDisplayModel& display) {
            if (display.stableId == owner->stableId)
                m_startup->displaySlot = slot;
        });
    m_startup->nativeDisplayId = owner->nativeDisplayId;
    m_startup->physicalPosition = m_context.geometry.physicalPositionForLogicalPoint(
        m_context.displaySession, m_startup->logicalPosition);
    // Read and apply tool defaults while the worker acquires pixels. A synchronous
    // layout reply must also see the current styles before preparing the canvas.
    if (m_context.refreshCanvasCreationStyles) {
        m_context.refreshCanvasCreationStyles();
        if (layout.requestId != m_state.sessionId || !m_state.captureInProgress)
            return;
    }
    if (!m_state.presentationSuppressed)
        m_context.runtime.prepareColorPickerSurface(m_context.displaySession);
    if (!m_state.presentationSuppressed && m_startMode != StartMode::ExternalDrag &&
        m_context.intelligentSelection.smartSelectionEnabled() &&
        m_context.selection.regionType() == ScreenshotRegionType::Rectangle)
        m_context.runtime.startWorkflowRefresh();
    if (beginCapturePresentation(layout.requestId)) {
        // Let the initial hit test run while the hidden editing toolbar is prepared.
        if (layout.requestId == m_state.sessionId && m_state.captureInProgress &&
            !m_state.presentationSuppressed && m_startMode == StartMode::Normal &&
            m_toolbarPreparation == ToolbarPreparation::Prewarm) {
            m_context.runtime.prewarmToolbarSurface(m_context.displaySession);
        }
        prepareOverlayPresentation(layout.requestId);
        // Native acquisition is already running and the native/Qt layout now
        // agrees. Prepare the real hidden pixels without delaying capture dispatch
        // or publishing an incomplete screenshot/selection frame.
        if (!m_state.presentationSuppressed && m_state.captureInProgress &&
            layout.requestId == m_state.sessionId)
            m_context.runtime.prepareOverlayBackingStores(m_context.displaySession);
    }
}

void ScreenshotCaptureWorkflow::handleCaptureFinished(const ScreenshotCaptureResult& result) {
    if (result.purpose == ScreenshotCapturePurpose::Recapture) {
        finishRecapturePreparation(result);
    } else {
        finishCapturePreparation(result);
    }
}

void ScreenshotCaptureWorkflow::handleLayoutRefreshed(quint64 refreshId, bool ok) {
    if (refreshId != m_layoutRefreshInFlight)
        return;
    m_layoutRefreshInFlight = 0;
    if (ok)
        m_appliedLayoutRevision = std::max(m_appliedLayoutRevision, refreshId);
    // A failed current revision is retried on demand. Only a superseded one queues more work.
    if (refreshId != m_layoutRevision)
        scheduleLayoutRefresh();
}

void ScreenshotCaptureWorkflow::prewarmOverlayPool() {
    SNOW_SHOT_PIN_PERF_SCOPE("cleanup.prewarm_overlay_pool");
    const int screenCount =
        std::max(1, hasGuiApplication() ? static_cast<int>(QGuiApplication::screens().size()) : 0);
    m_context.runtime.prewarmDisplayPool(m_context.displaySession, screenCount);
}

bool ScreenshotCaptureWorkflow::resetCanvasRuntimeState() {
    if (m_context.runtime.clearDocumentPreservingViewports() ||
        m_context.runtime.resetCanvasRuntime() ||
        m_context.runtime.clearDocumentPreservingViewports()) {
        return true;
    }
    qWarning("Failed to reset screenshot canvas runtime");
    return false;
}

bool ScreenshotCaptureWorkflow::capturePresentationPrepared(quint64 sessionId) const {
    return m_preparedPresentationSessionId == sessionId;
}
