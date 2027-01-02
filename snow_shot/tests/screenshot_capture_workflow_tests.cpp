#include "snow_shot/presentation/screenshotcapturestate.h"
#include "snow_shot/presentation/screenshotcapturedisplaymodelreconciler.h"
#include "snow_shot/presentation/screenshotcaptureworkflow.h"
#include "snow_shot/presentation/screenshotdisplaysession.h"
#include "snow_shot/presentation/screenshotgeometry.h"
#include "snow_shot/presentation/screenshotintelligentselectionmodel.h"
#include "snow_shot/presentation/screenshotinteractionstate.h"
#include "snow_shot/presentation/screenshotselectionmodel.h"
#include "snow_shot/presentation/screenshotselectorworkflow.h"
#include "snow_shot/presentation/screenshottoolbarpresentationstatefactory.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QTimer>
#include <QVector>

#include <array>
#include <cstdlib>
#include <iostream>
#include <utility>

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

class CaptureRuntime final : public ScreenshotCaptureRuntimePort {
  public:
    void setEventSink(ScreenshotCaptureWorkerEventSink* sink) override {
        eventSink = sink;
    }

    [[nodiscard]] bool captureWorkerCreated() const override {
        return true;
    }
    void ensureCaptureWorker() override {}
    void prepareAsync() override {
        ++prepareAsyncCalls;
    }
    void refreshLayoutAsync(quint64 requestId) override {
        ++refreshLayoutCalls;
        lastRefreshRequestId = requestId;
    }
    void captureAsync(const ScreenshotCaptureRequest& request) override {
        ++captureAllAsyncCalls;
        operations.push_back(QStringLiteral("capture-dispatched"));
        lastCaptureRequest = request;
        captureWasQueuedBeforeSelectorRefresh = !selectorRefreshActive;
        if (!failCaptureSynchronously && seedActiveDisplayOnPrepare &&
            request.purpose == ScreenshotCapturePurpose::Initial) {
            deliverLayout();
        }
        if (failCaptureSynchronously && eventSink != nullptr) {
            ScreenshotCaptureResult result;
            result.requestId = request.requestId;
            result.purpose = request.purpose;
            result.failure = QStringLiteral("Synchronous capture setup failure");
            eventSink->handleCaptureFinished(result);
        }
    }
    void deliverLayout() {
        ScreenshotCaptureLayout layout;
        layout.requestId = lastCaptureRequest.requestId;
        layout.generation = layout.requestId;
        preparedDisplays->forEachActiveDisplay(
            [&](qsizetype, const CapturedDisplayModel& d) { layout.displays.push_back(d); });
        eventSink->handleLayoutReady(layout);
    }
    void deliverResult(ScreenshotCaptureResult result) {
        if (result.requestId == lastCaptureRequest.requestId)
            result.layoutRevision = lastCaptureRequest.layoutRevision;
        if (result.purpose == ScreenshotCapturePurpose::Initial && result.succeeded &&
            preparedDisplays && preparedDisplays->startup &&
            preparedDisplays->startup->phase == ScreenshotStartupContext::Phase::Preparing &&
            !preparedDisplays->startup->displays &&
            result.requestId == lastCaptureRequest.requestId)
            deliverLayout();
        eventSink->handleCaptureFinished(result);
    }
    void cancelActiveCapture() override {
        ++cancelActiveCaptureCalls;
    }
    void shutdownCaptureWorker() override {
        ++shutdownWorkerCalls;
    }

    [[nodiscard]] bool selectorReady() const override {
        return selectorIsReady;
    }
    [[nodiscard]] bool selectorRefreshInFlight() const override {
        return selectorRefreshActive;
    }
    [[nodiscard]] bool selectorHitTestInFlight() const override {
        return false;
    }
    void releaseSelectorCache() override {
        ++releaseSelectorCacheCalls;
        selectorIsReady = false;
        selectorRefreshActive = false;
    }
    void resetHitTestState() override {}
    void destroySelectorService() override {
        ++destroySelectorCalls;
    }
    void startWorkflowRefresh() override {
        ++startWorkflowRefreshCalls;
        selectorIsReady = false;
        selectorRefreshActive = true;
    }
    void clearSelectorSelection() override {}
    [[nodiscard]] bool updateSelectorSelectionAt(const QPoint& point) override {
        operations.push_back(QStringLiteral("selector-hit-test"));
        queriedPoint = point;
        return acceptSelectorHitTest;
    }

    void prewarmDisplayPool(ScreenshotDisplaySession&, int) override {
        ++prewarmDisplayPoolCalls;
        if (onPrewarm)
            onPrewarm();
        prewarmAfterRelease = releaseResourcesCalls > 0;
    }
    void releaseCaptureResources(ScreenshotDisplaySession&) override {
        ++releaseResourcesCalls;
        if (onReleaseResources)
            onReleaseResources();
        operations.push_back(QStringLiteral("release-overlays"));
    }
    void destroyDisplayPool(ScreenshotDisplaySession& displays) override {
        ++destroyPoolCalls;
        displays.clear();
    }
    void prepareDisplayModels(ScreenshotDisplaySession&) override {
        operations.push_back(QStringLiteral("prepare-models"));
    }
    void prepareOverlayBackingStores(const ScreenshotDisplaySession& displaySession) override {
        ++prepareOverlayBackingStoreCalls;
        operations.push_back(QStringLiteral("prepare-backing-store"));
        backingStoreSawResolvedLayout =
            displaySession.startup && displaySession.startup->displays != nullptr;
        displaySession.forEachActiveDisplay([&](qsizetype, const CapturedDisplayModel& display) {
            backingStoreSawResolvedLayout &= display.geometryResolved && display.image.isNull();
        });
    }
    void applyDisplayModels(ScreenshotDisplaySession&) override {
        ++applyDisplayModelsCalls;
        if (onApplyDisplayModels)
            onApplyDisplayModels();
    }
    [[nodiscard]] bool
    preparePreCaptureOverlayWindows(ScreenshotDisplaySession& displaySession) override {
        ++preparePreCaptureOverlayCalls;
        operations.push_back(QStringLiteral("prepare-overlays"));
        preparedDisplays = &displaySession;
        displaySession.clear();
        {
            CapturedDisplayModel display;
            display.stableId = QStringLiteral("primary");
            display.name = QStringLiteral("Primary");
            display.physicalRect = QRect(0, 0, 64, 48);
            display.logicalRect = display.physicalRect;
            display.active = true;
            displaySession.appendDisplay(display);
        }
        return true;
    }
    void showOverlayWindows(const ScreenshotDisplaySession&,
                            ScreenshotOverlayShowMode mode) override {
        ++showOverlayCalls;
        operations.push_back(QStringLiteral("show-overlays"));
        showOverlayModes.push_back(mode);
        if (mode == ScreenshotOverlayShowMode::WarmSurface) {
            ++warmSurfaceShowCalls;
        }
        if (mode == ScreenshotOverlayShowMode::CapturedImage) {
            ++capturedImageShowCalls;
        }
        if (onShowOverlayWindows)
            onShowOverlayWindows();
    }
    void hideOverlayWindowsImmediately(const ScreenshotDisplaySession&) override {
        ++hideOverlayImmediatelyCalls;
        operations.push_back(QStringLiteral("hide-overlays-immediately"));
    }
    void prewarmToolbarSurface(const ScreenshotDisplaySession&) override {
        ++prewarmToolbarSurfaceCalls;
        operations.push_back(QStringLiteral("prewarm-toolbar"));
        prewarmToolbarSawDispatchedCapture = captureAllAsyncCalls > 0;
    }

    [[nodiscard]] bool clearDocumentPreservingViewports() override {
        ++clearDocumentCalls;
        operations.push_back(QStringLiteral("clear-document"));
        return clearDocumentCalls > documentClearFailures;
    }
    [[nodiscard]] bool resetCanvasRuntime() override {
        ++resetCanvasCalls;
        return resetCanvasSucceeds;
    }
    void createColorPicker(const QPoint&) override {
        ++createColorPickerCalls;
        colorPickerAlive = true;
        operations.push_back(QStringLiteral("create-picker"));
    }
    void prepareColorPickerSurface(const ScreenshotDisplaySession&) override {
        ++prepareColorPickerCalls;
        operations.push_back(QStringLiteral("prepare-picker"));
    }
    void releaseColorPicker() override {
        ++releaseColorPickerCalls;
        colorPickerAlive = false;
        operations.push_back(QStringLiteral("release-picker"));
    }

    int createColorPickerCalls = 0;
    int prepareColorPickerCalls = 0;
    int releaseColorPickerCalls = 0;
    bool colorPickerAlive = false;

    ScreenshotCaptureWorkerEventSink* eventSink = nullptr;
    std::function<void()> onReleaseResources;
    std::function<void()> onPrewarm;
    int prepareAsyncCalls = 0;
    int captureAllAsyncCalls = 0;
    int cancelActiveCaptureCalls = 0;
    int refreshLayoutCalls = 0;
    quint64 lastRefreshRequestId = 0;
    int startWorkflowRefreshCalls = 0;
    int releaseSelectorCacheCalls = 0;
    int shutdownWorkerCalls = 0;
    int destroySelectorCalls = 0;
    int destroyPoolCalls = 0;
    int resetCanvasCalls = 0;
    int documentClearFailures = 0;
    bool resetCanvasSucceeds = true;
    int showOverlayCalls = 0;
    int warmSurfaceShowCalls = 0;
    int capturedImageShowCalls = 0;
    QVector<ScreenshotOverlayShowMode> showOverlayModes;
    int applyDisplayModelsCalls = 0;
    int preparePreCaptureOverlayCalls = 0;
    int prepareOverlayBackingStoreCalls = 0;
    bool backingStoreSawResolvedLayout = false;
    int hideOverlayImmediatelyCalls = 0;
    int prewarmToolbarSurfaceCalls = 0;
    bool prewarmToolbarSawDispatchedCapture = false;
    int releaseResourcesCalls = 0;
    int clearDocumentCalls = 0;
    int prewarmDisplayPoolCalls = 0;
    bool prewarmAfterRelease = false;
    bool selectorIsReady = false;
    bool selectorRefreshActive = false;
    bool acceptSelectorHitTest = false;
    bool captureWasQueuedBeforeSelectorRefresh = false;
    bool failCaptureSynchronously = false;
    bool seedActiveDisplayOnPrepare = true;
    ScreenshotDisplaySession* preparedDisplays = nullptr;
    QPoint queriedPoint;
    ScreenshotCaptureRequest lastCaptureRequest;
    QVector<QString> operations;
    std::function<void()> onApplyDisplayModels;
    std::function<void()> onShowOverlayWindows;
};

ScreenshotCaptureResult successfulResult(quint64 requestId, const CapturedDisplayModel& snapshot) {
    ScreenshotCaptureResult result;
    result.requestId = requestId;
    result.displays = {snapshot};
    result.succeeded = true;
    return result;
}

ScreenshotCaptureResult successfulRecaptureResult(quint64 requestId,
                                                  const CapturedDisplayModel& snapshot) {
    ScreenshotCaptureResult result = successfulResult(requestId, snapshot);
    result.purpose = ScreenshotCapturePurpose::Recapture;
    return result;
}

ScreenshotCaptureWorkflow
makeWorkflow(ScreenshotCaptureState& state, ScreenshotDisplaySession& displaySession,
             ScreenshotGeometryMapper& geometry, ScreenshotInteractionState& interaction,
             ScreenshotSelectionModel& selection,
             ScreenshotIntelligentSelectionModel& intelligentSelection, CaptureRuntime& runtime,
             snow_shot::SmartSelectionMode mode = snow_shot::SmartSelectionMode::WindowSubElement) {
    return ScreenshotCaptureWorkflow({
        state,
        runtime,
        geometry,
        displaySession,
        interaction,
        selection,
        intelligentSelection,
        {},
        {},
        [mode]() { return mode; },
    });
}

void captureStartSoundDefaultsToDisabled() {
    ScreenshotCaptureState state;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotInteractionState interaction;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    CaptureRuntime runtime;
    ScreenshotCaptureWorkflowContext context{state,       runtime,   geometry,    displays,
                                             interaction, selection, intelligent, {}};
    int soundCalls = 0;
    context.playShutterSound = [&]() { ++soundCalls; };
    ScreenshotCaptureWorkflow workflow(std::move(context));
    workflow.startCapture({});
    require(soundCalls == 0 && runtime.captureAllAsyncCalls == 1,
            "capture start sound must default to disabled without preventing capture");
}

void captureStartSoundFollowsSessionLifetime() {
    using Workflow = ScreenshotCaptureWorkflow;
    for (const bool prewarm : {false, true}) {
        for (const auto mode : {Workflow::StartMode::Normal, Workflow::StartMode::ExternalDrag}) {
            for (const auto presentation :
                 {Workflow::PresentationMode::Visible, Workflow::PresentationMode::Silent}) {
                ScreenshotCaptureState state;
                ScreenshotDisplaySession displays;
                ScreenshotGeometryMapper geometry;
                ScreenshotInteractionState interaction;
                ScreenshotSelectionModel selection;
                ScreenshotIntelligentSelectionModel intelligent;
                CaptureRuntime runtime;
                ScreenshotCaptureWorkflowContext context{
                    state, runtime, geometry, displays, interaction, selection, intelligent, {}};
                bool enabled = true;
                int soundCalls = 0;
                context.screenshotSoundNotification = [&]() { return enabled; };
                context.playShutterSound = [&]() {
                    require(state.captureInProgress &&
                                state.sessionState == ScreenshotSessionState::Capturing,
                            "sound must play after the new capture session is established");
                    ++soundCalls;
                    runtime.operations.push_back(QStringLiteral("shutter"));
                };
                Workflow workflow(std::move(context));
                if (prewarm)
                    workflow.prewarmResources();
                require(soundCalls == 0, "prewarming must not play capture start sound");

                int settled = 0;
                const auto start = [&]() {
                    workflow.startCapture(
                        {.mode = mode,
                         .toolbarPreparation = Workflow::ToolbarPreparation::OnDemand,
                         .toolbarVisibility = Workflow::ToolbarVisibility::Suppressed,
                         .presentation = presentation,
                         .firstPresentation =
                             snow_shot::presentation::FirstPresentation([&] { ++settled; })});
                };
                enabled = false;
                start();
                require(soundCalls == 0 && runtime.captureAllAsyncCalls == 1,
                        "disabled capture start sound must preserve acquisition in every mode");
                require(settled == 0, "acquisition alone cannot settle first presentation");
                workflow.cancelCapture();
                require(settled == 1, "cancel settles a waiting capture exactly once");

                enabled = true;
                runtime.operations.clear();
                start();
                const auto soundIndex = runtime.operations.indexOf(QStringLiteral("shutter"));
                const auto captureIndex =
                    runtime.operations.indexOf(QStringLiteral("capture-dispatched"));
                require(soundCalls == 1 && soundIndex >= 0 && captureIndex > soundIndex,
                        "enabled sound must play once before dispatch in every capture mode");

                CapturedDisplayModel snapshot;
                snapshot.stableId = QStringLiteral("primary");
                snapshot.physicalRect = QRect(0, 0, 64, 48);
                snapshot.logicalRect = snapshot.physicalRect;
                snapshot.image = QImage(snapshot.physicalRect.size(), QImage::Format_RGB32);
                snapshot.image.fill(Qt::blue);
                const auto result = successfulResult(state.sessionId, snapshot);
                runtime.deliverResult(result);
                workflow.handleInitialSmartSelectionResolved(state.sessionId);
                runtime.deliverResult(result);
                require(settled == 2,
                        "presentation settles exactly once despite duplicate results");
                require(soundCalls == 1,
                        "layout, presentation and duplicate completion must not replay sound");
                workflow.cancelCapture();

                enabled = false;
                start();
                require(soundCalls == 1,
                        "disabling the preference must silence the next session immediately");
                workflow.cancelCapture();

                enabled = true;
                workflow.setCaptureSuspended(true);
                const int priorCaptures = runtime.captureAllAsyncCalls;
                start();
                require(soundCalls == 1 && runtime.captureAllAsyncCalls == priorCaptures,
                        "suspended starts must neither capture nor play sound");
                workflow.setCaptureSuspended(false);
                start();
                require(soundCalls == 2,
                        "resuming capture must restore one sound per accepted session");
                workflow.cancelCapture();

                state.sessionState = ScreenshotSessionState::Editing;
                interaction.setMoveTool(true, false);
                require(workflow.startRecapture() && soundCalls == 2,
                        "recapture within an editing session must not play start sound");
                runtime.deliverResult(
                    successfulRecaptureResult(runtime.lastCaptureRequest.requestId, snapshot));
                require(soundCalls == 2, "recapture completion must not play start sound");
                workflow.cancelCapture();

                runtime.failCaptureSynchronously = true;
                start();
                require(soundCalls == 3 && !state.captureInProgress,
                        "capture setup failure must retain the single start notification");
            }
        }
    }
}

void toolbarPresentationTracksSelectionDragLifetime() {
    for (const auto mode : {ScreenshotSelectionDragMode::Marquee, ScreenshotSelectionDragMode::All,
                            ScreenshotSelectionDragMode::Top}) {
        ScreenshotInteractionState interaction;
        ScreenshotSelectionModel selection;
        interaction.beginCapture();
        selection.setSelectionRect(QRectF(40, 0, 100, 20));
        selection.setBackgroundOpacityPercent(37);
        require(!makeScreenshotToolbarPresentationState(interaction, selection)
                     .backgroundOpacityAvailable,
                "a single selection without an effect disables background editing");
        selection.setEffectWidth(3);
        require(makeScreenshotToolbarPresentationState(interaction, selection)
                        .backgroundOpacityAvailable &&
                    makeScreenshotToolbarPresentationState(interaction, selection)
                            .backgroundOpacityPercent == 37,
                "a visible effect enables background opacity without resetting it");
        require(!makeScreenshotToolbarPresentationState(interaction, selection).selectionDragging,
                "idle capture must not disable toolbar pointer interaction");
        require(interaction.enterSelectionDrag(mode), "selection drag must begin");
        const auto state = makeScreenshotToolbarPresentationState(interaction, selection);
        require(!state.backgroundOpacityAvailable,
                "selection creation, movement and resize suspend background opacity editing");
        require(
            state.selectionToolbarMode && state.selectionDragging,
            "create, move and resize drags must retain the toolbar with pointer input disabled");
        interaction.finishDrag();
        require(makeScreenshotToolbarPresentationState(interaction, selection)
                    .backgroundOpacityAvailable,
                "finishing a drag restores background opacity editing");
        require(!makeScreenshotToolbarPresentationState(interaction, selection).selectionDragging,
                "release must restore toolbar pointer interaction");
        require(interaction.enterSelectionDrag(mode), "a second drag must begin");
        interaction.cancelDrag();
        require(!makeScreenshotToolbarPresentationState(interaction, selection).selectionDragging,
                "cancel must restore toolbar pointer interaction");
        selection.setDraftRegion(ScreenshotRegionGeometry(QRect(10, 10, 40, 40)));
        require(!makeScreenshotToolbarPresentationState(interaction, selection)
                     .backgroundOpacityAvailable,
                "selection construction suspends background opacity editing");
        selection.commitDraftRegion(QRect(0, 0, 500, 500));
        require(makeScreenshotToolbarPresentationState(interaction, selection)
                    .backgroundOpacityAvailable,
                "ending selection construction restores background opacity editing");
    }
}

void manualCustomSelectionHidesEditingToolbar() {
    for (auto type : {ScreenshotRegionType::Rectangle, ScreenshotRegionType::Polyline,
                      ScreenshotRegionType::Curve, ScreenshotRegionType::Freehand}) {
        ScreenshotInteractionState interaction;
        ScreenshotSelectionModel selection;
        interaction.beginCapture();
        selection.setRegionType(type);
        selection.setSelectionRect(QRectF(10, 20, 100, 80));
        interaction.returnToSelectionMode(true);
        require(makeScreenshotToolbarPresentationState(interaction, selection).selectionToolbarMode,
                "smart selection retains its size toolbar for every area tool");

        interaction.returnToSelectionMode(false);
        const bool rectangular = type == ScreenshotRegionType::Rectangle;
        require(
            makeScreenshotToolbarPresentationState(interaction, selection).selectionToolbarMode ==
                rectangular,
            "manual marquee selection only shows the editing toolbar for rectangles");
        require(interaction.enterSelectionDrag(ScreenshotSelectionDragMode::Marquee),
                "manual marquee drag must begin");
        require(
            makeScreenshotToolbarPresentationState(interaction, selection).selectionToolbarMode ==
                rectangular,
            "custom marquee drags keep the editing toolbar hidden");
        interaction.finishDrag();
        require(
            makeScreenshotToolbarPresentationState(interaction, selection).selectionToolbarMode ==
                rectangular,
            "custom selection keeps the toolbar hidden between construction clicks");

        interaction.confirmSelection();
        require(makeScreenshotToolbarPresentationState(interaction, selection).selectionToolbarMode,
                "confirming any area tool restores the editing toolbar");
        require(interaction.enterSelectionDrag(ScreenshotSelectionDragMode::All),
                "moving a confirmed selection must begin");
        require(makeScreenshotToolbarPresentationState(interaction, selection).selectionToolbarMode,
                "moving a selection retains the toolbar for every area tool");
    }
}

void confirmedSelectionPreservesRegionTypeInToolbarPresentation() {
    for (auto type : {ScreenshotRegionType::Rectangle, ScreenshotRegionType::Polyline,
                      ScreenshotRegionType::Curve, ScreenshotRegionType::Freehand}) {
        ScreenshotInteractionState interaction;
        ScreenshotSelectionModel selection;
        interaction.beginCapture();
        selection.setRegionType(type);
        selection.setSelectionRect(QRectF(10, 20, 100, 80));
        interaction.confirmSelection();
        const auto state = makeScreenshotToolbarPresentationState(interaction, selection);
        require(state.regionType == type,
                "confirmation passes the active area tool to the toolbar, independent of geometry");
    }
}

void captureRestoresSelectionPreferencesAfterReset() {
    for (const bool prewarm : {false, true}) {
        ScreenshotCaptureState state;
        ScreenshotDisplaySession displays;
        ScreenshotGeometryMapper geometry;
        ScreenshotInteractionState interaction;
        ScreenshotSelectionModel selection;
        ScreenshotIntelligentSelectionModel intelligentSelection;
        CaptureRuntime runtime;
        ScreenshotCaptureWorkflowContext context{
            state, runtime, geometry, displays, interaction, selection, intelligentSelection, {}};
        int radius = 24;
        int shadowWidth = 12;
        QColor shadowColor(12, 34, 56);
        bool aspectRatioLocked = true;
        auto aspectRatioPreset = ScreenshotSelectionAspectRatioPreset::Landscape16x9;
        auto regionType = ScreenshotRegionType::Polyline;
        context.restoreSelectionPreferences = [&]() {
            selection.setRegionType(regionType);
            static_cast<void>(selection.setCornerRadius(radius));
            static_cast<void>(selection.setShadowWidth(shadowWidth));
            selection.setShadowColor(shadowColor);
            static_cast<void>(selection.setAspectRatioPreset(aspectRatioPreset, {}, 5.0));
            static_cast<void>(selection.setAspectRatioLockEnabled(aspectRatioLocked, 5.0));
        };
        ScreenshotCaptureWorkflow workflow(std::move(context));
        if (prewarm) {
            workflow.prewarmResources();
        }
        workflow.startCapture({});
        require(selection.regionType() == regionType,
                "cold and prewarmed captures restore the saved region type");
        require(selection.cornerRadius() == 24 && selection.shadowWidth() == 12,
                "cold and prewarmed captures must restore effects after resetting the model");
        require(selection.shadowColor() == shadowColor,
                "cold and prewarmed captures must retain the restored shadow color");
        require(!selection.hasPixelSelection() && selection.aspectRatioLocked(),
                "capture startup must restore the lock preference without restoring geometry");
        require(selection.aspectRatioPreset() == aspectRatioPreset,
                "cold and prewarmed captures restore the explicit ratio before selection creation");
        selection.clearSelection();
        selection.beginMoveDrag(QPointF(20, 30));
        const QRectF firstMarquee = selection.selectionRectForDrag(
            ScreenshotSelectionDragMode::Marquee, QPointF(180, 100), QRectF(0, 0, 2000, 1000), 5.0);
        require(qFuzzyCompare(firstMarquee.height() / firstMarquee.width(), 9.0 / 16.0),
                "the first marquee after capture reset uses the remembered ratio");
        workflow.cancelCapture();
        radius = 32;
        shadowWidth = 16;
        shadowColor = QColor(90, 120, 150);
        aspectRatioPreset = ScreenshotSelectionAspectRatioPreset::Portrait3x4;
        regionType = ScreenshotRegionType::Curve;
        workflow.startCapture({});
        require(selection.regionType() == regionType,
                "captures after cancellation reload the latest region type");
        require(selection.cornerRadius() == 32 && selection.shadowWidth() == 16,
                "captures after cancellation must reload the latest saved effects");
        require(selection.shadowColor() == shadowColor,
                "captures after cancellation must reload the latest shadow color");
        require(selection.aspectRatioPreset() == aspectRatioPreset,
                "captures after cancellation reload the latest ratio preference");
        radius = 0;
        shadowWidth = 0;
        aspectRatioLocked = false;
        aspectRatioPreset = ScreenshotSelectionAspectRatioPreset::Free;
        regionType = ScreenshotRegionType::Freehand;
        workflow.startCapture({});
        require(selection.regionType() == regionType,
                "restarting an active capture reloads the latest region type");
        require(selection.cornerRadius() == 0 && selection.shadowWidth() == 0 &&
                    !selection.aspectRatioLocked(),
                "restarting an active capture must restore disabled selection preferences");
        require(selection.shadowColor() == shadowColor,
                "restarting an active capture with shadows disabled must retain their color");
    }
}

void idlePrewarmDoesNotInitializeSelector() {
    ScreenshotCaptureState state;
    ScreenshotDisplaySession displaySession;
    ScreenshotGeometryMapper geometry;
    ScreenshotInteractionState interaction;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligentSelection;
    CaptureRuntime runtime;
    auto workflow = makeWorkflow(state, displaySession, geometry, interaction, selection,
                                 intelligentSelection, runtime);

    workflow.prewarmResources();
    workflow.prewarmResources();
    require(runtime.createColorPickerCalls == 0 && runtime.prepareColorPickerCalls == 0,
            "idle prewarm must not create or prepare the color picker");
    require(runtime.prepareAsyncCalls == 1 && runtime.prewarmDisplayPoolCalls == 1,
            "idle kernel preparation must be idempotent once resources are prepared");
    require(runtime.releaseResourcesCalls == 0 && runtime.clearDocumentCalls == 1,
            "cold prewarm initializes the document without retiring a nonexistent session");
    require(state.sessionState == ScreenshotSessionState::IdlePrepared,
            "idle prewarm must leave the workflow prepared");
    require(runtime.startWorkflowRefreshCalls == 0 && !runtime.selectorRefreshActive,
            "idle prewarm must not initialize the selector cache");
    require(runtime.prewarmToolbarSurfaceCalls == 0,
            "idle prewarm must not create the editing toolbar surface");

    workflow.startCapture({});
    workflow.prewarmResources();
    require(runtime.startWorkflowRefreshCalls == 1 && runtime.selectorRefreshActive,
            "capture start must initialize the selector cache");
}

void endingScreenshotReprewarmsOverlaySurfaces() {
    ScreenshotCaptureState state;
    state.sessionState = ScreenshotSessionState::Editing;
    state.captureInProgress = true;
    ScreenshotDisplaySession displaySession;
    ScreenshotGeometryMapper geometry;
    ScreenshotInteractionState interaction;
    interaction.beginCapture();
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligentSelection;
    CaptureRuntime runtime;
    int captureTerminatedCalls = 0;

    ScreenshotCaptureWorkflow workflow({
        state,
        runtime,
        geometry,
        displaySession,
        interaction,
        selection,
        intelligentSelection,
        {},
        [&captureTerminatedCalls](ScreenshotCaptureEndReason) { ++captureTerminatedCalls; },
    });

    workflow.cancelCapture();
    workflow.cancelCapture();

    require(runtime.clearDocumentCalls == 1,
            "canceling a capture must clear the reusable canvas document");
    require(runtime.hideOverlayImmediatelyCalls == 1 && runtime.releaseResourcesCalls == 1,
            "canceling a capture must hide and release the display session once");
    require(runtime.releaseSelectorCacheCalls == 1,
            "canceling a capture must immediately release the selector cache");
    require(runtime.cancelActiveCaptureCalls == 1,
            "canceling a capture must signal the native cancellation token");
    require(runtime.prepareAsyncCalls == 0,
            "ending a screenshot must not prepare the native capture worker again");
    require(runtime.prewarmDisplayPoolCalls == 1 && runtime.prewarmAfterRelease,
            "ending a screenshot must re-prewarm overlay surfaces after runtime cleanup");
    require(captureTerminatedCalls == 1,
            "canceling a capture must stop active capture-scoped features before cleanup");
    require(state.sessionState == ScreenshotSessionState::IdlePrepared,
            "canceling a capture must return the workflow to its prepared idle state");
}

void cancelConcealsOverlayBeforeClearingVisibleFrame() {
    ScreenshotCaptureState state;
    state.sessionState = ScreenshotSessionState::Editing;
    state.captureInProgress = true;
    ScreenshotDisplaySession displaySession;
    ScreenshotGeometryMapper geometry;
    ScreenshotInteractionState interaction;
    interaction.beginCapture();
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligentSelection;
    CaptureRuntime runtime;

    ScreenshotCaptureWorkflow workflow({
        state,
        runtime,
        geometry,
        displaySession,
        interaction,
        selection,
        intelligentSelection,
        {},
        [&](ScreenshotCaptureEndReason) {
            require(runtime.hideOverlayImmediatelyCalls == 1,
                    "cancel must conceal overlays before capture termination callbacks run");
        },
    });
    workflow.cancelCapture();

    const qsizetype concealIndex =
        runtime.operations.indexOf(QStringLiteral("hide-overlays-immediately"));
    const qsizetype clearIndex = runtime.operations.indexOf(QStringLiteral("clear-document"));
    require(concealIndex >= 0 && clearIndex >= 0 && concealIndex < clearIndex,
            "canceling a capture must conceal the overlay before clearing its visible frame");
}

void exportCancellationDefersExpensiveCleanup() {
    ScreenshotCaptureState state;
    state.sessionState = ScreenshotSessionState::Editing;
    state.captureInProgress = true;
    ScreenshotDisplaySession displaySession;
    ScreenshotGeometryMapper geometry;
    ScreenshotInteractionState interaction;
    interaction.beginCapture();
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligentSelection;
    CaptureRuntime runtime;
    int captureTerminatedCalls = 0;

    ScreenshotCaptureWorkflow workflow({
        state,
        runtime,
        geometry,
        displaySession,
        interaction,
        selection,
        intelligentSelection,
        {},
        [&captureTerminatedCalls](ScreenshotCaptureEndReason) { ++captureTerminatedCalls; },
    });

    workflow.finishCaptureForExport(ScreenshotCaptureFocusDisposition::KeepCurrent, 1);
    workflow.cancelCapture();
    require(runtime.releaseColorPickerCalls == 1 && !runtime.colorPickerAlive,
            "export must release the picker before deferred cleanup");
    require(runtime.cancelActiveCaptureCalls == 1 && captureTerminatedCalls == 1,
            "export cancellation must stop the active capture before presenting the pin");
    require(runtime.hideOverlayImmediatelyCalls == 1 && runtime.clearDocumentCalls == 0,
            "export cancellation must use the immediate overlay hide path");
    require(runtime.releaseResourcesCalls == 0,
            "export cancellation must defer the expensive capture reset");
    require(runtime.prewarmDisplayPoolCalls == 0,
            "export cancellation must defer overlay surface prewarming with cleanup");
    require(state.idle() && state.sessionState == ScreenshotSessionState::IdlePendingExport &&
                !state.captureInProgress,
            "a detached export must admit a new capture without claiming a clean document");

    workflow.completeDeferredExportCleanup(1);
    require(runtime.releaseResourcesCalls == 1 && runtime.clearDocumentCalls == 1,
            "deferred export cleanup must reset the document and overlays once");
    require(runtime.prewarmDisplayPoolCalls == 1 && runtime.prewarmAfterRelease,
            "deferred export cleanup must re-prewarm overlay surfaces after runtime cleanup");
    workflow.completeDeferredExportCleanup(1);
    require(runtime.releaseResourcesCalls == 1 && runtime.prewarmDisplayPoolCalls == 1,
            "deferred export cleanup must be idempotent");
}

void reentrantCancellationCannotRetireOrReplaceTheSameSessionTwice() {
    ScreenshotCaptureState state;
    state.sessionState = ScreenshotSessionState::Editing;
    state.sessionId = 7;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotInteractionState interaction;
    interaction.beginCapture();
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    CaptureRuntime runtime;
    int endings = 0;
    int historyReleases = 0;
    ScreenshotCaptureWorkflowContext context{state,       runtime,   geometry,    displays,
                                             interaction, selection, intelligent, {}};
    ScreenshotCaptureWorkflow* current = nullptr;
    context.captureEnding = [&](ScreenshotCaptureFocusDisposition) {
        require(state.sessionState == ScreenshotSessionState::Releasing &&
                    !state.captureInProgress && state.sessionId != 7,
                "ending callbacks must observe a retired session");
        ++endings;
        current->cancelCapture();
        current->startCapture({});
    };
    context.captureTerminated = [&](ScreenshotCaptureEndReason reason) {
        require(reason == ScreenshotCaptureEndReason::Cancel, "cancellation owns the session");
        current->finishCaptureForExport(ScreenshotCaptureFocusDisposition::KeepCurrent, 82);
    };
    context.releaseCaptureHistory = [&] { ++historyReleases; };
    ScreenshotCaptureWorkflow workflow(std::move(context));
    current = &workflow;
    workflow.cancelCapture();
    workflow.completeDeferredExportCleanup(82);
    require(endings == 1 && historyReleases == 1 && runtime.captureAllAsyncCalls == 0 &&
                runtime.hideOverlayImmediatelyCalls == 1 && runtime.releaseResourcesCalls == 1 &&
                runtime.cancelActiveCaptureCalls == 1 && runtime.prewarmDisplayPoolCalls == 1,
            "nested terminal requests must not repeat cleanup or start a capture");
}

void exportCompletionDuringRetirementWaitsForConsumers() {
    ScreenshotCaptureState state;
    state.sessionState = ScreenshotSessionState::Editing;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotInteractionState interaction;
    interaction.beginCapture();
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    CaptureRuntime runtime;
    ScreenshotCaptureWorkflowContext context{state,       runtime,   geometry,    displays,
                                             interaction, selection, intelligent, {}};
    ScreenshotCaptureWorkflow* current = nullptr;
    context.captureEnding = [&](ScreenshotCaptureFocusDisposition) {
        current->completeDeferredExportCleanup(41);
    };
    context.captureTerminated = [&](ScreenshotCaptureEndReason) {
        current->completeDeferredExportCleanup(41);
        require(runtime.clearDocumentCalls == 0 && runtime.releaseResourcesCalls == 0,
                "nested completion must not clear a document still in use by consumers");
    };
    context.releaseCaptureHistory = [&] {
        require(runtime.releaseResourcesCalls == 0, "detach history before releasing overlays");
    };
    ScreenshotCaptureWorkflow workflow(std::move(context));
    current = &workflow;
    workflow.finishCaptureForExport(ScreenshotCaptureFocusDisposition::KeepCurrent, 41);
    require(state.sessionState == ScreenshotSessionState::IdlePrepared &&
                runtime.clearDocumentCalls == 1 && runtime.releaseResourcesCalls == 1 &&
                runtime.prewarmDisplayPoolCalls == 1,
            "the outer retirement must honor an export completed by a nested event loop");
    workflow.completeDeferredExportCleanup(41);
    require(runtime.releaseResourcesCalls == 1, "late duplicate completion is harmless");
}

void deferredCleanupBelongsToItsExport() {
    for (const bool olderFirst : {true, false}) {
        ScreenshotCaptureState state;
        state.sessionState = ScreenshotSessionState::Editing;
        ScreenshotDisplaySession displays;
        ScreenshotGeometryMapper geometry;
        ScreenshotInteractionState interaction;
        interaction.beginCapture();
        ScreenshotSelectionModel selection;
        ScreenshotIntelligentSelectionModel intelligent;
        CaptureRuntime runtime;
        auto workflow =
            makeWorkflow(state, displays, geometry, interaction, selection, intelligent, runtime);
        workflow.finishCaptureForExport(ScreenshotCaptureFocusDisposition::KeepCurrent, 19);
        workflow.startCapture({});
        require(runtime.releaseResourcesCalls == 1 && runtime.clearDocumentCalls == 1 &&
                    runtime.prewarmDisplayPoolCalls == 0 && state.captureInProgress,
                "a new capture must drain the prior export without preparing idle surfaces");
        workflow.finishCaptureForExport(ScreenshotCaptureFocusDisposition::KeepCurrent, 25);
        workflow.completeDeferredExportCleanup(olderFirst ? 19 : 25);
        require(runtime.releaseResourcesCalls == (olderFirst ? 1 : 2) &&
                    runtime.prewarmDisplayPoolCalls == (olderFirst ? 0 : 1),
                "only the current export may release its deferred presentation");
        workflow.completeDeferredExportCleanup(olderFirst ? 25 : 19);
        workflow.completeDeferredExportCleanup(25);
        require(runtime.releaseResourcesCalls == 2 && runtime.clearDocumentCalls == 2 &&
                    runtime.prewarmDisplayPoolCalls == 1 && runtime.releaseSelectorCacheCalls == 2,
                "each export must release its resources exactly once in either completion order");
    }
}

void shutdownDestroysResourcesWithoutPreparingAnotherCapture() {
    enum class Scenario { Cold, Warm, Active, Deferred };
    for (const auto scenario :
         {Scenario::Cold, Scenario::Warm, Scenario::Active, Scenario::Deferred}) {
        ScreenshotCaptureState state;
        ScreenshotDisplaySession displays;
        ScreenshotGeometryMapper geometry;
        ScreenshotInteractionState interaction;
        ScreenshotSelectionModel selection;
        ScreenshotIntelligentSelectionModel intelligent;
        CaptureRuntime runtime;
        auto workflow =
            makeWorkflow(state, displays, geometry, interaction, selection, intelligent, runtime);
        if (scenario == Scenario::Warm)
            workflow.prewarmResources();
        const bool started = scenario == Scenario::Active || scenario == Scenario::Deferred;
        if (started) {
            workflow.startCapture({});
            if (scenario == Scenario::Deferred)
                workflow.finishCaptureForExport(ScreenshotCaptureFocusDisposition::KeepCurrent, 2);
            else
                workflow.handleDisplayRecovery();
        }
        const int prewarms = runtime.prewarmDisplayPoolCalls;
        const int clears = runtime.clearDocumentCalls;
        workflow.shutdown();
        workflow.shutdown();
        workflow.cancelCapture();
        workflow.completeDeferredExportCleanup(2);
        workflow.startCapture({});
        workflow.prewarmResources();
        require(runtime.destroyPoolCalls == 1 && runtime.shutdownWorkerCalls == 1 &&
                    runtime.destroySelectorCalls == 1 && runtime.releaseResourcesCalls == 0 &&
                    runtime.prewarmDisplayPoolCalls == prewarms &&
                    runtime.clearDocumentCalls == clears && runtime.refreshLayoutCalls == 0 &&
                    !state.captureInProgress,
                "shutdown must only destroy owned resources, even with a pending export");
        require(runtime.cancelActiveCaptureCalls == (started ? 1 : 0) &&
                    runtime.releaseColorPickerCalls == (started ? 1 : 0) &&
                    runtime.hideOverlayImmediatelyCalls == (started ? 1 : 0),
                "shutdown must terminate active captures once and skip idle termination");
    }
}

void shutdownDuringResourceTransitionsIsTerminal() {
    enum class During { Cancellation, Restart, Export, Drain, Release, Prewarm };
    for (const auto during : {During::Cancellation, During::Restart, During::Export, During::Drain,
                              During::Release, During::Prewarm}) {
        ScreenshotCaptureState state;
        ScreenshotDisplaySession displays;
        ScreenshotGeometryMapper geometry;
        ScreenshotInteractionState interaction;
        ScreenshotSelectionModel selection;
        ScreenshotIntelligentSelectionModel intelligent;
        CaptureRuntime runtime;
        int ended = 0;
        ScreenshotCaptureWorkflowContext context{state,       runtime,   geometry,    displays,
                                                 interaction, selection, intelligent, {}};
        ScreenshotCaptureWorkflow* current = nullptr;
        const auto shutdown = [&] {
            current->shutdown();
            current->shutdown();
            current->startCapture({});
            require(runtime.destroyPoolCalls == 0 && runtime.shutdownWorkerCalls == 0,
                    "the runtime must outlive its own callback");
        };
        if (during == During::Prewarm)
            runtime.onPrewarm = shutdown;
        else if (during == During::Release || during == During::Drain)
            runtime.onReleaseResources = shutdown;
        else
            context.captureTerminated = [&](ScreenshotCaptureEndReason) { shutdown(); };
        context.captureEnded = [&] { ++ended; };
        ScreenshotCaptureWorkflow workflow(std::move(context));
        current = &workflow;
        if (during == During::Prewarm) {
            workflow.prewarmResources();
        } else {
            state.sessionState = ScreenshotSessionState::Editing;
            interaction.beginCapture();
            if (during == During::Restart)
                workflow.startCapture({});
            else if (during == During::Export || during == During::Drain)
                workflow.finishCaptureForExport(ScreenshotCaptureFocusDisposition::KeepCurrent, 42);
            else
                workflow.cancelCapture();
            if (during == During::Drain)
                workflow.startCapture({});
        }
        workflow.completeDeferredExportCleanup(42);
        workflow.startCapture({});
        workflow.prewarmResources();
        workflow.handleDisplayRecovery();
        workflow.shutdown();
        require(state.sessionState == ScreenshotSessionState::Shutdown &&
                    !state.captureInProgress && runtime.destroyPoolCalls == 1 &&
                    runtime.shutdownWorkerCalls == 1 && runtime.destroySelectorCalls == 1 &&
                    runtime.captureAllAsyncCalls == 0 && runtime.refreshLayoutCalls == 0 &&
                    runtime.prewarmDisplayPoolCalls == (during == During::Prewarm ? 1 : 0) &&
                    ended == (during == During::Drain ? 1 : 0),
                "shutdown must win once without resuming work on the destroyed runtime");
    }
}

void documentResetFallbackStillReleasesOverlaysOnce() {
    for (const bool resetSucceeds : {true, false}) {
        ScreenshotCaptureState state;
        state.sessionState = ScreenshotSessionState::Editing;
        ScreenshotDisplaySession displays;
        ScreenshotGeometryMapper geometry;
        ScreenshotInteractionState interaction;
        ScreenshotSelectionModel selection;
        ScreenshotIntelligentSelectionModel intelligent;
        CaptureRuntime runtime;
        runtime.documentClearFailures = 1;
        runtime.resetCanvasSucceeds = resetSucceeds;
        auto workflow =
            makeWorkflow(state, displays, geometry, interaction, selection, intelligent, runtime);
        workflow.cancelCapture();
        require(runtime.clearDocumentCalls == (resetSucceeds ? 1 : 2) &&
                    runtime.resetCanvasCalls == 1 && runtime.releaseResourcesCalls == 1 &&
                    runtime.prewarmAfterRelease,
                "document recovery must precede one overlay release and warmup");
    }
}

void documentResetFailureBlocksReuseUntilRecovery() {
    enum class Scenario { Prewarm, Cancel, PendingExport };
    for (const auto scenario : {Scenario::Prewarm, Scenario::Cancel, Scenario::PendingExport}) {
        ScreenshotCaptureState state;
        ScreenshotDisplaySession displays;
        ScreenshotGeometryMapper geometry;
        ScreenshotInteractionState interaction;
        ScreenshotSelectionModel selection;
        ScreenshotIntelligentSelectionModel intelligent;
        CaptureRuntime runtime;
        runtime.documentClearFailures = 100;
        runtime.resetCanvasSucceeds = false;
        int failures = 0;
        int ended = 0;
        int terminations = 0;
        ScreenshotCaptureWorkflowContext context{state,       runtime,   geometry,    displays,
                                                 interaction, selection, intelligent, {}};
        context.captureFailed = [&](ScreenshotCaptureFailureReason) { ++failures; };
        context.captureTerminated = [&](ScreenshotCaptureEndReason) { ++terminations; };
        context.captureEnded = [&] { ++ended; };
        ScreenshotCaptureWorkflow workflow(std::move(context));
        if (scenario == Scenario::Prewarm) {
            workflow.prewarmResources();
        } else {
            state.sessionState = ScreenshotSessionState::Editing;
            interaction.beginCapture();
            if (scenario == Scenario::PendingExport)
                workflow.finishCaptureForExport(ScreenshotCaptureFocusDisposition::KeepCurrent, 18);
            else
                workflow.cancelCapture();
        }
        const int expectedReleases = scenario == Scenario::Prewarm ? 0 : 1;
        if (scenario != Scenario::PendingExport) {
            require(state.sessionState == ScreenshotSessionState::IdleCold &&
                        runtime.releaseResourcesCalls == expectedReleases &&
                        runtime.clearDocumentCalls == 2 && runtime.prewarmDisplayPoolCalls == 0,
                    "a failed reset must leave the canvas cold and release any previous overlays");
        }
        const int priorAttempts = runtime.resetCanvasCalls;
        const int priorTerminations = terminations;
        workflow.startCapture({});
        workflow.completeDeferredExportCleanup(18);
        require(
            state.sessionState == ScreenshotSessionState::IdleCold && !state.captureInProgress &&
                interaction.inactive() && failures == 1 && terminations == priorTerminations + 1 &&
                ended == terminations && runtime.resetCanvasCalls == priorAttempts + 1 &&
                runtime.clearDocumentCalls == 2 * runtime.resetCanvasCalls &&
                runtime.releaseResourcesCalls == expectedReleases &&
                runtime.preparePreCaptureOverlayCalls == 0 && runtime.captureAllAsyncCalls == 0 &&
                runtime.createColorPickerCalls == 0 && runtime.prewarmDisplayPoolCalls == 0,
            "a failed cold start cannot expose the previous document");
        const int previousAttempts = runtime.clearDocumentCalls;
        runtime.documentClearFailures = 0;
        workflow.startCapture({});
        require(runtime.clearDocumentCalls == previousAttempts + 1 && state.captureInProgress &&
                    runtime.captureAllAsyncCalls == 1,
                "a later capture can start after a successful document reset");
    }
}

void captureCompletionReleasesHistoryBeforeExportsFinish() {
    const auto trackedImage = [](int& releases) {
        struct Pixels {
            std::array<uchar, 8 * 8 * 4> data{};
            int* releases;
        };
        auto* pixels = new Pixels{{}, &releases};
        return QImage(
            pixels->data.data(), 8, 8, QImage::Format_RGBA8888,
            [](void* info) {
                auto* released = static_cast<Pixels*>(info);
                ++*released->releases;
                delete released;
            },
            pixels);
    };
    for (const bool deferred : {false, true}) {
        ScreenshotCaptureState state;
        state.sessionState = ScreenshotSessionState::Editing;
        state.captureInProgress = true;
        ScreenshotDisplaySession displays;
        ScreenshotGeometryMapper geometry;
        ScreenshotInteractionState interaction;
        interaction.beginCapture();
        ScreenshotSelectionModel selection;
        ScreenshotIntelligentSelectionModel intelligentSelection;
        CaptureRuntime runtime;
        int liveHistoryReleases = 0;
        int exportReleases = 0;
        int nextHistoryReleases = 0;
        QImage liveHistory = trackedImage(liveHistoryReleases);
        QImage pendingExport = trackedImage(exportReleases);
        int historyCleanupCalls = 0;
        ScreenshotCaptureWorkflowContext context{
            state, runtime, geometry, displays, interaction, selection, intelligentSelection, {}};
        context.releaseCaptureHistory = [&]() {
            ++historyCleanupCalls;
            liveHistory = {};
        };
        ScreenshotCaptureWorkflow workflow(std::move(context));
        if (deferred) {
            workflow.finishCaptureForExport(ScreenshotCaptureFocusDisposition::KeepCurrent, 1);
        } else {
            workflow.cancelCapture();
        }
        require(state.idle(), "capture must become idle without waiting for a save or pin result");
        require(liveHistoryReleases == 1 && historyCleanupCalls == 1,
                "the live history backup must be released before export success or failure");
        require(exportReleases == 0 && !pendingExport.isNull(),
                "capture history cleanup must preserve independently owned export pixels");

        // A delayed export/maintenance pass must not clear a later capture's navigation.
        liveHistory = trackedImage(nextHistoryReleases);
        workflow.completeDeferredExportCleanup(1);
        workflow.completeDeferredExportCleanup(1);
        require(historyCleanupCalls == 1 && nextHistoryReleases == 0,
                "deferred export cleanup must not reset a newer live history endpoint");
    }
}

void captureOverlapsSelectorInitialization() {
    const auto runScenario = [](bool selectorReady, bool selectorRefreshActive) {
        ScreenshotCaptureState state;
        state.sessionState = ScreenshotSessionState::IdlePrepared;
        ScreenshotDisplaySession displaySession;
        ScreenshotGeometryMapper geometry;
        ScreenshotInteractionState interaction;
        ScreenshotSelectionModel selection;
        ScreenshotIntelligentSelectionModel intelligentSelection;
        CaptureRuntime runtime;
        runtime.selectorIsReady = selectorReady;
        runtime.selectorRefreshActive = selectorRefreshActive;

        auto workflow = makeWorkflow(state, displaySession, geometry, interaction, selection,
                                     intelligentSelection, runtime);

        workflow.startCapture({});

        require(runtime.startWorkflowRefreshCalls == 1,
                "capture must initialize the selector snapshot");
        require(runtime.captureAllAsyncCalls == 1 &&
                    runtime.captureWasQueuedBeforeSelectorRefresh && runtime.selectorRefreshActive,
                "desktop capture must overlap selector initialization after overlay exclusion");
    };

    runScenario(false, false);
}

void synchronousCaptureFailureDoesNotRestartSelectorRefresh() {
    ScreenshotCaptureState state;
    state.sessionState = ScreenshotSessionState::IdlePrepared;
    ScreenshotDisplaySession displaySession;
    ScreenshotGeometryMapper geometry;
    ScreenshotInteractionState interaction;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligentSelection;
    CaptureRuntime runtime;
    runtime.failCaptureSynchronously = true;

    auto workflow = makeWorkflow(state, displaySession, geometry, interaction, selection,
                                 intelligentSelection, runtime);
    workflow.startCapture({});

    require(runtime.createColorPickerCalls == 1 && runtime.releaseColorPickerCalls == 1 &&
                runtime.prepareColorPickerCalls == 0 && !runtime.colorPickerAlive,
            "synchronous failure must destroy the picker and skip subsequent preparation");
    require(!state.captureInProgress && state.sessionState == ScreenshotSessionState::IdlePrepared,
            "synchronous capture failure must return the workflow to idle");
    require(runtime.startWorkflowRefreshCalls == 0 && !runtime.selectorRefreshActive,
            "synchronous capture failure must not restart selector refresh after cleanup");
    require(runtime.prepareAsyncCalls == 0,
            "synchronous failure cleanup must not prepare the native capture worker again");
    require(runtime.prewarmDisplayPoolCalls == 1 && runtime.prewarmAfterRelease,
            "synchronous failure cleanup must restore the prepared overlay surface state");
}

void failureCallbackCanReplaceCapture() {
    ScreenshotCaptureState state;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotInteractionState interaction;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    CaptureRuntime runtime;
    ScreenshotCaptureWorkflowContext context{state,       runtime,   geometry,    displays,
                                             interaction, selection, intelligent, {}};
    ScreenshotCaptureWorkflow* current = nullptr;
    context.captureFailed = [&](ScreenshotCaptureFailureReason) {
        runtime.failCaptureSynchronously = false;
        current->startCapture({});
    };
    ScreenshotCaptureWorkflow workflow(std::move(context));
    current = &workflow;
    runtime.failCaptureSynchronously = true;
    workflow.startCapture({});
    require(runtime.captureAllAsyncCalls == 2 && runtime.cancelActiveCaptureCalls == 1 &&
                runtime.releaseResourcesCalls == 1 && state.captureInProgress &&
                runtime.lastCaptureRequest.requestId == state.sessionId,
            "a failed acquisition must not cancel its replacement from the failure handler");
    workflow.cancelCapture();
}

void restartingCaptureReleasesPreviousSelectorCache() {
    ScreenshotCaptureState state;
    state.sessionState = ScreenshotSessionState::Editing;
    state.captureInProgress = true;
    ScreenshotDisplaySession displaySession;
    ScreenshotGeometryMapper geometry;
    ScreenshotInteractionState interaction;
    interaction.beginCapture();
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligentSelection;
    CaptureRuntime runtime;
    runtime.selectorIsReady = true;
    int captureTerminatedCalls = 0;
    ScreenshotCaptureWorkflow workflow({
        state,
        runtime,
        geometry,
        displaySession,
        interaction,
        selection,
        intelligentSelection,
        {},
        [&captureTerminatedCalls](ScreenshotCaptureEndReason) { ++captureTerminatedCalls; },
    });

    workflow.startCapture({});

    require(runtime.releaseSelectorCacheCalls == 1,
            "starting a new capture must release the previous selector cache");
    require(runtime.releaseResourcesCalls == 1 && runtime.prewarmDisplayPoolCalls == 0,
            "restart must release previous displays without an intermediate idle prewarm");
    require(runtime.startWorkflowRefreshCalls == 1,
            "the restarted capture must initialize a fresh selector snapshot");
    require(captureTerminatedCalls == 1,
            "restarting a capture must stop features owned by the previous capture");
}

void captureEndResetsPresentationBeforeDeferredCleanup() {
    enum class Ending { Cancel, Export, Restart };
    for (const auto ending : {Ending::Cancel, Ending::Export, Ending::Restart}) {
        ScreenshotCaptureState state;
        state.sessionId = 41;
        state.sessionState = ScreenshotSessionState::Editing;
        ScreenshotDisplaySession displays;
        ScreenshotGeometryMapper geometry;
        ScreenshotInteractionState interaction;
        interaction.enterOverlayVisible(false);
        ScreenshotSelectionModel selection;
        selection.setSelectionRect(QRectF(10, 20, 100, 80));
        ScreenshotIntelligentSelectionModel intelligent;
        CaptureRuntime runtime;
        int resets = 0;
        int interactionStops = 0;
        ScreenshotCaptureWorkflowContext context{state,       runtime,   geometry,    displays,
                                                 interaction, selection, intelligent, {}};
        context.presentation.endInteractions = [&]() {
            require(runtime.hideOverlayImmediatelyCalls == interactionStops,
                    "interactions must stop before concealing each capture");
            ++interactionStops;
        };
        context.presentation.resetPresentation = [&]() {
            ++resets;
            require(state.sessionId != 41 && interaction.inactive() &&
                        !selection.hasPixelSelection(),
                    "presentation retirement must observe the ended epoch and cleared models");
            require(runtime.releaseColorPickerCalls == resets - 1,
                    "presentation snapshots must be retired before session resource cleanup");
        };
        context.captureTerminated = [&](ScreenshotCaptureEndReason) {
            require(interactionStops > 0 && runtime.hideOverlayImmediatelyCalls == interactionStops,
                    "every terminal path must close popups before retiring capture features");
        };
        ScreenshotCaptureWorkflow workflow(std::move(context));
        switch (ending) {
        case Ending::Cancel:
            workflow.cancelCapture();
            break;
        case Ending::Export:
            workflow.finishCaptureForExport(ScreenshotCaptureFocusDisposition::KeepCurrent, 1);
            break;
        case Ending::Restart:
            workflow.startCapture({});
            break;
        }
        require(resets == 1 && interactionStops == 1 && runtime.hideOverlayImmediatelyCalls == 1,
                "cancel, export and active restart must each retire presentation once");
        if (ending == Ending::Export) {
            require(runtime.releaseResourcesCalls == 0,
                    "export presentation retirement must not force deferred native cleanup");
            workflow.completeDeferredExportCleanup(1);
            require(resets == 1,
                    "completing deferred exports must not retire the same presentation twice");
        }
        if (ending == Ending::Restart) {
            workflow.cancelCapture();
            require(interactionStops == 2 && runtime.hideOverlayImmediatelyCalls == 2,
                    "a restarted capture must own a fresh presentation");
        }
    }
}

void capturePresentedRunsAfterCapturedOverlayIsShown() {
    ScreenshotCaptureState state;
    state.sessionState = ScreenshotSessionState::IdlePrepared;
    ScreenshotDisplaySession displaySession;
    ScreenshotGeometryMapper geometry;
    ScreenshotInteractionState interaction;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligentSelection;
    CaptureRuntime runtime;
    int capturePresentedCalls = 0;
    int showCallsObservedByCallback = 0;
    ScreenshotCaptureWorkflow workflow({
        state,
        runtime,
        geometry,
        displaySession,
        interaction,
        selection,
        intelligentSelection,
        ScreenshotCapturePresentationCallbacks{
            {},
            {},
            [&capturePresentedCalls, &showCallsObservedByCallback, &runtime]() {
                ++capturePresentedCalls;
                showCallsObservedByCallback = runtime.showOverlayCalls;
            },
        },
    });

    CapturedDisplayModel snapshot;
    snapshot.stableId = QStringLiteral("primary");
    snapshot.name = QStringLiteral("Primary");
    snapshot.physicalRect = QRect(0, 0, 64, 48);
    snapshot.logicalRect = snapshot.physicalRect;
    snapshot.image = QImage(snapshot.physicalRect.size(), QImage::Format_RGBA8888);
    snapshot.image.fill(Qt::blue);

    workflow.startCapture({});
    require(runtime.eventSink != nullptr, "capture workflow did not register its event sink");
    const ScreenshotCaptureResult result = successfulResult(state.sessionId, snapshot);
    runtime.deliverResult(result);
    runtime.deliverResult(result);

    require(runtime.prepareColorPickerCalls == 1 &&
                runtime.operations.lastIndexOf(QStringLiteral("prepare-picker")) <
                    runtime.operations.indexOf(QStringLiteral("show-overlays")),
            "displays supplied by the capture result must prepare the picker before presentation");
    require(runtime.showOverlayCalls == 1 && runtime.capturedImageShowCalls == 1 &&
                runtime.warmSurfaceShowCalls == 0 && capturePresentedCalls == 1 &&
                showCallsObservedByCallback == 1,
            "capture-presented callback must run once after the captured overlay is shown");
}

void presentationCallbacksCannotContinueIntoAnotherSession() {
    enum class Boundary { Apply, OverlayState, BeforeShow, Show, Picker, Presented };
    for (const auto boundary : {Boundary::Apply, Boundary::OverlayState, Boundary::BeforeShow,
                                Boundary::Show, Boundary::Picker, Boundary::Presented}) {
        for (const bool replace : {false, true}) {
            ScreenshotCaptureState state;
            ScreenshotDisplaySession displays;
            ScreenshotGeometryMapper geometry;
            ScreenshotInteractionState interaction;
            ScreenshotSelectionModel selection;
            ScreenshotIntelligentSelectionModel intelligent;
            CaptureRuntime runtime;
            ScreenshotCaptureWorkflow* active = nullptr;
            int pickerCalls = 0;
            int presentedCalls = 0;
            int pickerAfterReentry = 0;
            int presentedAfterReentry = 0;
            int refreshAfterReentry = 0;
            bool reentered = false;
            ScreenshotStartupContext::Phase phaseAfterReentry{};
            const auto reenter = [&](Boundary point) {
                if (point != boundary || reentered || state.captureInProgress)
                    return;
                reentered = true;
                if (replace)
                    active->startCapture({});
                else
                    active->cancelCapture();
                // Leave a selector refresh eligible so an obsolete continuation is visible.
                runtime.selectorIsReady = false;
                runtime.selectorRefreshActive = false;
                pickerAfterReentry = pickerCalls;
                presentedAfterReentry = presentedCalls;
                refreshAfterReentry = runtime.startWorkflowRefreshCalls;
                phaseAfterReentry = displays.startup->phase;
            };
            ScreenshotCaptureWorkflowContext context{state,       runtime,   geometry,    displays,
                                                     interaction, selection, intelligent, {}};
            runtime.onApplyDisplayModels = [&] { reenter(Boundary::Apply); };
            runtime.onShowOverlayWindows = [&] { reenter(Boundary::Show); };
            context.presentation.updateOverlayState = [&] { reenter(Boundary::OverlayState); };
            context.presentation.beforeCapturePresented = [&] { reenter(Boundary::BeforeShow); };
            context.presentation.updateColorPicker = [&] {
                ++pickerCalls;
                reenter(Boundary::Picker);
            };
            context.presentation.capturePresented = [&] {
                ++presentedCalls;
                reenter(Boundary::Presented);
            };
            ScreenshotCaptureWorkflow workflow(std::move(context));
            active = &workflow;
            workflow.startCapture({});
            const auto oldSession = state.sessionId;
            CapturedDisplayModel snapshot;
            snapshot.stableId = QStringLiteral("primary");
            snapshot.physicalRect = QRect(0, 0, 64, 48);
            snapshot.logicalRect = snapshot.physicalRect;
            snapshot.image = QImage(snapshot.physicalRect.size(), QImage::Format_RGB32);
            snapshot.image.fill(Qt::blue);
            runtime.deliverResult(successfulResult(oldSession, snapshot));
            require(reentered && state.sessionId != oldSession,
                    "presentation fixture must cancel or replace the publishing session");
            require(displays.startup->phase == phaseAfterReentry &&
                        pickerCalls == pickerAfterReentry &&
                        presentedCalls == presentedAfterReentry &&
                        runtime.startWorkflowRefreshCalls == refreshAfterReentry,
                    "obsolete publication cannot reveal, notify or refresh another session");
            if (replace) {
                require(state.captureInProgress &&
                            displays.startup->phase == ScreenshotStartupContext::Phase::Preparing,
                        "replacement must retain its own acquisition and preparation phase");
            } else {
                require(!state.captureInProgress && interaction.inactive(),
                        "cancelled presentation remains retired after callback returns");
                workflow.startCapture({});
            }
            runtime.deliverResult(successfulResult(state.sessionId, snapshot));
            require(displays.startup->phase == ScreenshotStartupContext::Phase::Revealed &&
                        presentedCalls == presentedAfterReentry + 1,
                    "fresh session still publishes readiness once after obsolete work retires");
        }
    }
}

void capturedOverlayWaitsForImageAndSelectionInEitherOrder() {
    for (bool selectionFirst : {false, true}) {
        ScreenshotCaptureState state;
        state.sessionState = ScreenshotSessionState::IdlePrepared;
        ScreenshotDisplaySession displaySession;
        ScreenshotGeometryMapper geometry;
        ScreenshotInteractionState interaction;
        ScreenshotSelectionModel selection;
        ScreenshotIntelligentSelectionModel intelligentSelection;
        CaptureRuntime runtime;
        runtime.seedActiveDisplayOnPrepare = true;
        runtime.acceptSelectorHitTest = true;
        auto workflow = makeWorkflow(state, displaySession, geometry, interaction, selection,
                                     intelligentSelection, runtime);

        workflow.startCapture({});
        require(runtime.showOverlayCalls == 0,
                "capture preparation must not show or warm overlays during initial selection");
        CapturedDisplayModel snapshot;
        snapshot.stableId = QStringLiteral("primary");
        snapshot.physicalRect = QRect(0, 0, 64, 48);
        snapshot.logicalRect = snapshot.physicalRect;
        snapshot.image = QImage(snapshot.physicalRect.size(), QImage::Format_RGB32);
        snapshot.image.fill(Qt::blue);
        const ScreenshotCaptureResult result = successfulResult(state.sessionId, snapshot);

        if (selectionFirst) {
            workflow.handleInitialSmartSelectionResolved(state.sessionId);
        } else {
            runtime.deliverResult(result);
        }
        require(runtime.showOverlayCalls == 0,
                "before the deadline both the image and the selection are required");
        workflow.handleInitialSmartSelectionResolved(state.sessionId + 1);
        require(runtime.showOverlayCalls == 0,
                "a different session's selection must not release the reveal gate");

        if (selectionFirst) {
            runtime.deliverResult(result);
        } else {
            workflow.handleInitialSmartSelectionResolved(state.sessionId);
        }
        require(runtime.showOverlayCalls == 1 && runtime.capturedImageShowCalls == 1 &&
                    runtime.applyDisplayModelsCalls == 1,
                "image and selection readiness must reveal the prepared overlay once");
        workflow.handleInitialSmartSelectionResolved(state.sessionId);
        runtime.deliverResult(result);
        require(runtime.showOverlayCalls == 1 && runtime.capturedImageShowCalls == 1,
                "duplicate readiness callbacks must not reveal or repaint the frame again");
    }
}

void initialSelectionWaitIsBounded() {
    ScreenshotCaptureState state;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotInteractionState interaction;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    CaptureRuntime runtime;
    runtime.acceptSelectorHitTest = true;
    int presentations = 0;
    QEventLoop loop;
    ScreenshotCaptureWorkflowContext context{state,       runtime,   geometry,    displays,
                                             interaction, selection, intelligent, {}};
    context.presentation.capturePresented = [&] {
        ++presentations;
        loop.quit();
    };
    ScreenshotCaptureWorkflow workflow(std::move(context));
    workflow.startCapture({});
    const auto firstSession = state.sessionId;
    auto frame = displays.displayAt(0);
    frame.image = QImage(64, 48, QImage::Format_RGB32);
    frame.image.fill(Qt::blue);
    runtime.deliverResult(successfulResult(firstSession, frame));
    require(runtime.showOverlayCalls == 0, "a pending selector gets time to complete");
    QTimer::singleShot(2000, &loop, &QEventLoop::quit);
    loop.exec();
    require(runtime.capturedImageShowCalls == 1 && presentations == 1 &&
                displays.startup->phase == ScreenshotStartupContext::Phase::Revealed &&
                interaction.intelligentSelecting(),
            "a stalled selector must allow a captured frame while keeping smart selection active");
    workflow.handleInitialSmartSelectionResolved(firstSession);
    require(runtime.showOverlayCalls == 1 && presentations == 1,
            "a late selection must not repeat presentation");

    workflow.startCapture({});
    const auto cancelledSession = state.sessionId;
    runtime.deliverResult(successfulResult(cancelledSession, frame));
    workflow.cancelCapture();
    workflow.startCapture({});
    workflow.handleInitialSmartSelectionResolved(cancelledSession);
    // Let the initial wait expire while the new desktop image is still outstanding.
    QTimer::singleShot(250, Qt::PreciseTimer, &loop, &QEventLoop::quit);
    loop.exec();
    require(runtime.showOverlayCalls == 1 && presentations == 1 && state.captureInProgress,
            "expiry must neither revive a cancelled capture nor show a blank overlay");
    runtime.deliverResult(successfulResult(state.sessionId, frame));
    require(runtime.capturedImageShowCalls == 2 && presentations == 2,
            "late pixels must reveal immediately without a second selection wait");
}

void overlayCaptureDispatchesSelectionBeforePreparingToolbar() {
    ScreenshotCaptureState state;
    state.sessionState = ScreenshotSessionState::IdlePrepared;
    ScreenshotDisplaySession displaySession;
    ScreenshotGeometryMapper geometry;
    ScreenshotInteractionState interaction;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligentSelection;
    CaptureRuntime runtime;
    ScreenshotCaptureWorkflowContext context{
        state, runtime, geometry, displaySession, interaction, selection, intelligentSelection, {}};
    context.refreshCanvasCreationStyles = [&runtime] {
        runtime.operations.push_back(QStringLiteral("refresh-styles"));
    };
    ScreenshotCaptureWorkflow workflow(std::move(context));

    for (int capture = 1; capture <= 2; ++capture) {
        runtime.seedActiveDisplayOnPrepare = capture == 2;
        runtime.operations.clear();
        workflow.startCapture({});
        if (!runtime.seedActiveDisplayOnPrepare) {
            require(runtime.prewarmToolbarSurfaceCalls == 0 &&
                        !runtime.operations.contains(QStringLiteral("refresh-styles")),
                    "styles and toolbar must wait for the initial display layout");
        }
        runtime.deliverLayout();
        const qsizetype dispatch = runtime.operations.indexOf(QStringLiteral("capture-dispatched"));
        const qsizetype styles = runtime.operations.indexOf(QStringLiteral("refresh-styles"));
        const qsizetype models = runtime.operations.indexOf(QStringLiteral("prepare-models"));
        require(dispatch >= 0 && dispatch < styles && styles < models &&
                    runtime.operations.count(QStringLiteral("refresh-styles")) == 1,
                "even a synchronous or duplicate layout must refresh styles once after dispatch");
        const qsizetype hitTest = runtime.operations.indexOf(QStringLiteral("selector-hit-test"));
        const qsizetype toolbar = runtime.operations.indexOf(QStringLiteral("prewarm-toolbar"));
        require(
            runtime.prewarmToolbarSurfaceCalls == capture &&
                runtime.prewarmToolbarSawDispatchedCapture && hitTest >= 0 && hitTest < toolbar,
            "each normal capture must dispatch its initial hit test before preparing the toolbar");
    }
}

void overlayCaptureDoesNotShowWarmSurfaceAfterCaptureDispatch() {
    ScreenshotCaptureState state;
    state.sessionState = ScreenshotSessionState::IdlePrepared;
    ScreenshotDisplaySession displaySession;
    ScreenshotGeometryMapper geometry;
    ScreenshotInteractionState interaction;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligentSelection;
    CaptureRuntime runtime;
    runtime.seedActiveDisplayOnPrepare = true;
    int capturePresentedCalls = 0;
    ScreenshotCaptureWorkflow workflow({
        state,
        runtime,
        geometry,
        displaySession,
        interaction,
        selection,
        intelligentSelection,
        ScreenshotCapturePresentationCallbacks{
            {},
            {},
            [&capturePresentedCalls]() { ++capturePresentedCalls; },
        },
    });

    workflow.startCapture({});
    require(runtime.captureAllAsyncCalls == 1 && runtime.showOverlayCalls == 0 &&
                runtime.showOverlayModes.isEmpty(),
            "an overlay capture must not show a warmup surface after capture is dispatched");
    require(runtime.prewarmToolbarSawDispatchedCapture,
            "hidden toolbar preparation must still overlap the dispatched capture");

    CapturedDisplayModel snapshot;
    snapshot.stableId = QStringLiteral("primary");
    snapshot.name = QStringLiteral("Primary");
    snapshot.physicalRect = QRect(0, 0, 64, 48);
    snapshot.logicalRect = snapshot.physicalRect;
    snapshot.image = QImage(snapshot.physicalRect.size(), QImage::Format_RGB32);
    snapshot.image.fill(Qt::blue);

    require(runtime.eventSink != nullptr, "capture workflow did not register its event sink");
    runtime.deliverResult(successfulResult(state.sessionId, snapshot));

    require(runtime.capturedImageShowCalls == 1 && runtime.warmSurfaceShowCalls == 0 &&
                runtime.showOverlayCalls == 1 && capturePresentedCalls == 1 &&
                runtime.showOverlayModes.size() == 1 &&
                runtime.showOverlayModes.constLast() == ScreenshotOverlayShowMode::CapturedImage,
            "reveal must present the captured overlay once without an earlier warmup show");
}

void backingStorePreparationRequiresValidatedVisibleCapture() {
    using Workflow = ScreenshotCaptureWorkflow;
    for (const auto mode : {Workflow::StartMode::Normal, Workflow::StartMode::ExternalDrag}) {
        for (const auto presentation :
             {Workflow::PresentationMode::Visible, Workflow::PresentationMode::Silent}) {
            ScreenshotCaptureState state;
            ScreenshotDisplaySession displays;
            ScreenshotGeometryMapper geometry;
            ScreenshotInteractionState interaction;
            ScreenshotSelectionModel selection;
            ScreenshotIntelligentSelectionModel intelligent;
            CaptureRuntime runtime;
            runtime.seedActiveDisplayOnPrepare = false;
            auto workflow = makeWorkflow(state, displays, geometry, interaction, selection,
                                         intelligent, runtime);
            workflow.prewarmResources();
            workflow.startCapture({.mode = mode,
                                   .toolbarPreparation = Workflow::ToolbarPreparation::OnDemand,
                                   .presentation = presentation});
            require(runtime.captureAllAsyncCalls == 1 &&
                        runtime.prepareOverlayBackingStoreCalls == 0,
                    "idle preparation and capture dispatch must not allocate backing pixels "
                    "before layout validation");
            const quint64 session = state.sessionId;
            runtime.eventSink->handleLayoutReady({session - 1, session - 1, {}});
            require(runtime.prepareOverlayBackingStoreCalls == 0,
                    "stale layouts must not start backing-store preparation");
            runtime.deliverLayout();
            const int expectedPreparations = presentation == Workflow::PresentationMode::Visible;
            require(runtime.prepareOverlayBackingStoreCalls == expectedPreparations &&
                        runtime.showOverlayCalls == 0 && state.captureInProgress,
                    "only a visible capture with a validated layout may prepare hidden pixels");
            if (expectedPreparations != 0) {
                require(runtime.backingStoreSawResolvedLayout &&
                            runtime.operations.indexOf(QStringLiteral("capture-dispatched")) <
                                runtime.operations.indexOf(QStringLiteral("prepare-models")) &&
                            runtime.operations.indexOf(QStringLiteral("prepare-models")) <
                                runtime.operations.indexOf(QStringLiteral("prepare-backing-store")),
                        "backing pixels must prepare during acquisition after final geometry");
            }
            runtime.deliverLayout();
            require(runtime.prepareOverlayBackingStoreCalls == expectedPreparations,
                    "duplicate layouts must not restart preparation");
            workflow.cancelCapture();
            runtime.eventSink->handleLayoutReady({session, session, {}});
            require(runtime.prepareOverlayBackingStoreCalls == expectedPreparations,
                    "canceled startup must not prepare pixels for a retired session");
        }
    }
}

void displayChangesRefreshWithoutCancelingIdleOrActiveCapture() {
    ScreenshotCaptureState idleState;
    idleState.sessionState = ScreenshotSessionState::IdlePrepared;
    ScreenshotDisplaySession idleDisplays;
    ScreenshotGeometryMapper idleGeometry;
    ScreenshotInteractionState idleInteraction;
    ScreenshotSelectionModel idleSelection;
    ScreenshotIntelligentSelectionModel idleSmartSelection;
    CaptureRuntime idleRuntime;
    auto idleWorkflow = makeWorkflow(idleState, idleDisplays, idleGeometry, idleInteraction,
                                     idleSelection, idleSmartSelection, idleRuntime);

    idleWorkflow.handleDisplayConfigurationChanged();
    require(idleRuntime.lastRefreshRequestId != 0 && idleRuntime.refreshLayoutCalls == 1 &&
                idleRuntime.cancelActiveCaptureCalls == 0,
            "idle display changes must schedule a refined refresh without cancellation or release");

    ScreenshotCaptureState activeState;
    activeState.sessionState = ScreenshotSessionState::IdlePrepared;
    ScreenshotDisplaySession activeDisplays;
    ScreenshotGeometryMapper activeGeometry;
    ScreenshotInteractionState activeInteraction;
    ScreenshotSelectionModel activeSelection;
    ScreenshotIntelligentSelectionModel activeSmartSelection;
    CaptureRuntime activeRuntime;
    auto activeWorkflow =
        makeWorkflow(activeState, activeDisplays, activeGeometry, activeInteraction,
                     activeSelection, activeSmartSelection, activeRuntime);
    activeWorkflow.startCapture({});
    activeWorkflow.handleDisplayConfigurationChanged();
    require(!activeState.captureInProgress && activeRuntime.refreshLayoutCalls == 1 &&
                activeRuntime.cancelActiveCaptureCalls == 1,
            "display changes during startup must cancel capture and refresh layout");

    CapturedDisplayModel snapshot;
    snapshot.stableId = QStringLiteral("primary");
    snapshot.name = QStringLiteral("Primary");
    snapshot.physicalRect = QRect(0, 0, 64, 48);
    snapshot.image = QImage(snapshot.physicalRect.size(), QImage::Format_RGBA8888);
    activeRuntime.deliverResult(successfulResult(activeState.sessionId, snapshot));
    require(activeRuntime.refreshLayoutCalls == 1 && activeRuntime.lastRefreshRequestId != 0,
            "a display change during capture must refresh after capture completion");
}

void recoveryRefreshesCoalesceAndLeaveActiveCaptureAlone() {
    ScreenshotCaptureState state;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotInteractionState interaction;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    CaptureRuntime runtime;
    auto workflow =
        makeWorkflow(state, displays, geometry, interaction, selection, intelligent, runtime);

    workflow.setCaptureSuspended(true);
    workflow.handleDisplayRecovery();
    require(runtime.refreshLayoutCalls == 0,
            "suspended capture must retain recovery intent without starting work");
    workflow.setCaptureSuspended(false);
    const auto first = runtime.lastRefreshRequestId;
    workflow.handleDisplayRecovery();
    workflow.handleDisplayRecovery();
    require(runtime.refreshLayoutCalls == 1 && first != 0,
            "overlapping recovery notifications must share the in-flight refresh");
    runtime.eventSink->handleLayoutRefreshed(first, false);
    const auto latest = runtime.lastRefreshRequestId;
    require(runtime.refreshLayoutCalls == 2 && latest > first,
            "a failed superseded refresh must still dispatch the latest configuration");
    workflow.startCapture({});
    require(runtime.lastCaptureRequest.layoutRevision == latest,
            "an immediate hotkey must let its worker reuse the matching queued refresh");
    runtime.eventSink->handleLayoutRefreshed(latest, true);
    workflow.handleDisplayRecovery();
    require(state.captureInProgress && runtime.cancelActiveCaptureCalls == 0 &&
                runtime.refreshLayoutCalls == 2,
            "a wake notification during capture must defer recovery without canceling startup");
    auto frame = displays.displayAt(0);
    frame.image = QImage(frame.physicalRect.size(), QImage::Format_RGB32);
    runtime.deliverResult(successfulResult(state.sessionId, frame));
    require(runtime.refreshLayoutCalls == 3 && runtime.lastRefreshRequestId > latest,
            "a recovery received during capture must survive presentation");
    runtime.eventSink->handleLayoutRefreshed(runtime.lastRefreshRequestId, false);
    require(runtime.refreshLayoutCalls == 3,
            "a failed recovery must leave refresh pending without spinning");
    workflow.startCapture({});
    require(runtime.lastCaptureRequest.layoutRevision == runtime.lastRefreshRequestId,
            "the next capture must retry a failed background refresh");
    frame = displays.displayAt(0);
    frame.image = QImage(frame.physicalRect.size(), QImage::Format_RGB32);
    runtime.deliverResult(successfulResult(state.sessionId, frame));
    workflow.handleDisplayRecovery();
    const auto inFlight = runtime.lastRefreshRequestId;
    workflow.handleDisplayRecovery();
    workflow.startCapture({});
    require(runtime.lastCaptureRequest.layoutRevision > inFlight,
            "a hotkey behind an older refresh must request the newest display revision");
    runtime.eventSink->handleLayoutRefreshed(inFlight, true);
    const int refreshes = runtime.refreshLayoutCalls;
    frame = displays.displayAt(0);
    frame.image = QImage(frame.physicalRect.size(), QImage::Format_RGB32);
    runtime.deliverResult(successfulResult(state.sessionId, frame));
    require(runtime.refreshLayoutCalls == refreshes,
            "a capture of the newest revision satisfies the superseded background refresh");
}

void capturedImagePlacementFollowsNormalizedCanvasGeometry() {
    CapturedDisplayModel snapshot;
    snapshot.stableId = QStringLiteral("secondary-display");
    snapshot.name = QStringLiteral("Secondary");
    snapshot.physicalRect = QRect(1920, 240, 320, 180);
    snapshot.image = QImage(snapshot.physicalRect.size(), QImage::Format_RGBA8888);
    snapshot.image.fill(Qt::red);

    ScreenshotDisplaySession displaySession;
    ScreenshotCaptureDisplayModelReconciler::applySnapshots(displaySession, {snapshot});

    ScreenshotGeometryMapper geometry;
    geometry.rebuild(displaySession);

    const CapturedDisplayModel& display = displaySession.displayAt(0);
    require(ScreenshotGeometryMapper::displayCanvasRect(display) == QRectF(0, 0, 320, 180),
            "capture geometry must normalize a non-zero physical monitor origin");
    require(ScreenshotGeometryMapper::displayImageSourceCanvasRect(display) ==
                ScreenshotGeometryMapper::displayCanvasRect(display),
            "captured image placement must follow normalized canvas geometry");
}

void selectorRefreshOnlyBorrowsDisplayGeometry() {
    class Service final : public ScreenshotSelectorServicePort {
      public:
        void resetHitTestState() override {}
        void discardInitialResult() override {}
        QVector<CapturedDisplayModel> snapshot;
        bool startRefreshWithDisplays(const QVector<std::uintptr_t>& excluded,
                                      const QVector<CapturedDisplayModel>& displays) override {
            require(excluded == QVector<std::uintptr_t>{123},
                    "geometry refresh must preserve excluded overlays");
            snapshot = displays;
            return true;
        }
        bool ready() const override {
            return false;
        }
        bool refreshInFlight() const override {
            return false;
        }
        bool startRefresh(const QVector<std::uintptr_t>&) override {
            require(false, "frozen display refresh must not enumerate displays");
            return false;
        }
        bool requestHitTest(const QPoint&, ScreenshotSelectorHitTestMode) override {
            return false;
        }
    } service;
    class Exclusions final : public ScreenshotOverlayExclusionPort {
      public:
        QVector<std::uintptr_t> excludedHwnds(const ScreenshotDisplaySession&) const override {
            return {123};
        }
    } exclusions;
    const auto trackedImage = [](int& released) {
        struct Storage {
            uchar pixels[16]{};
            int* released;
        };
        auto* storage = new Storage{{}, &released};
        return QImage(
            storage->pixels, 2, 2, 8, QImage::Format_ARGB32,
            [](void* data) {
                auto* image = static_cast<Storage*>(data);
                ++*image->released;
                delete image;
            },
            storage);
    };
    int imagesReleased = 0;
    int cursorsReleased = 0;
    ScreenshotCaptureState state;
    ScreenshotDisplaySession displays;
    CapturedDisplayModel display;
    display.active = true;
    display.physicalRect = QRect(-200, 40, 400, 300);
    display.capturedLogicalRect = QRect(-100, 20, 200, 150);
    display.nativeDisplayId = 17;
    display.canvasUsesPoints = true;
    display.image = trackedImage(imagesReleased);
    display.cursorPatch = trackedImage(cursorsReleased);
    displays.appendDisplay(std::move(display));
    ScreenshotGeometryMapper geometry;
    ScreenshotInteractionState interaction;
    interaction.beginCapture();
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    intelligent.beginCaptureSession(snow_shot::SmartSelectionMode::WindowSubElement);
    ScreenshotSelectorWorkflow workflow(
        {state, service, exclusions, displays, geometry, interaction, selection, intelligent, {}});
    workflow.startRefresh();
    require(service.snapshot.size() == 1 && service.snapshot.first().nativeDisplayId == 17 &&
                service.snapshot.first().canvasUsesPoints &&
                service.snapshot.first().physicalRect == QRect(-200, 40, 400, 300) &&
                service.snapshot.first().capturedLogicalRect == QRect(-100, 20, 200, 150),
            "selector refresh must preserve captured display coordinate mapping");
    displays.clear();
    require(imagesReleased == 1 && cursorsReleased == 1,
            "selector refresh must not retain capture or cursor pixels after display cleanup");
}

void phasedWorkflowOnlySignalsInitialReadinessOnce() {
    class Service final : public ScreenshotSelectorServicePort {
      public:
        bool hasTarget = false;
        int targets = 0;
        QPoint target;
        void resetHitTestState() override {
            hasTarget = false;
        }
        void discardInitialResult() override {}
        bool ready() const override {
            return true;
        }
        bool refreshInFlight() const override {
            return false;
        }
        bool startRefresh(const QVector<std::uintptr_t>&) override {
            return true;
        }
        bool requestHitTestOnDisplay(const QPoint& point, ScreenshotSelectorHitTestMode mode,
                                     quint32) override {
            return requestHitTest(point, mode);
        }
        bool requestHitTest(const QPoint& point, ScreenshotSelectorHitTestMode) override {
            if (!hasTarget || target != point) {
                ++targets;
                target = point;
                hasTarget = true;
            }
            return true;
        }
    } service;
    class Exclusions final : public ScreenshotOverlayExclusionPort {
      public:
        QVector<std::uintptr_t> excludedHwnds(const ScreenshotDisplaySession&) const override {
            return {};
        }
    } exclusions;
    ScreenshotCaptureState state;
    state.sessionId = 10;
    ScreenshotDisplaySession displays;
    CapturedDisplayModel display;
    display.stableId = QStringLiteral("display:1");
    display.physicalRect = QRect(0, 0, 200, 200);
    display.capturedLogicalRect = QRect(0, 0, 100, 100);
    display.nativeDisplayId = 1;
    display.backingScale = 2;
    display.canvasUsesPoints = true;
    display.active = true;
    displays.appendDisplay(display);
    ScreenshotGeometryMapper geometry;
    geometry.rebuild(displays);
    ScreenshotInteractionState interaction;
    interaction.beginCapture();
    interaction.enterOverlayVisible(true);
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    intelligent.beginCaptureSession(snow_shot::SmartSelectionMode::WindowSubElement);
    int readyCount = 0, updates = 0;
    ScreenshotSelectorPresentationCallbacks callbacks;
    callbacks.updateOverlayState = [&]() { ++updates; };
    callbacks.smartSelectionResultReady = [&](quint64 session) {
        require(session == state.sessionId, "wrong readiness session");
        ++readyCount;
    };
    ScreenshotSelectorWorkflow workflow({state, service, exclusions, displays, geometry,
                                         interaction, selection, intelligent, callbacks});
    const QRectF bounds(0, 0, 100, 100), parent(0, 0, 80, 80), child(0, 0, 40, 40),
        leaf(0, 0, 20, 20);
    const auto physical = [](const QRectF& rect) {
        return QRectF(rect.topLeft() * 2, rect.size() * 2);
    };
    selection.setRegionType(ScreenshotRegionType::Curve);
    workflow.handleInitialResult(true, {physical(bounds)}, 1);
    workflow.handleRefreshFinished(true);
    workflow.handleRefinement({physical(bounds)}, 1, true);
    require(!workflow.requestHitTest(QPoint(10, 10), 1) && selection.pixelSelection().isEmpty() &&
                readyCount == 0 && updates == 0,
            "custom mode suppresses requests and stale selector replies");
    selection.setRegionType(ScreenshotRegionType::Rectangle);
    workflow.handleInitialResult(true, {physical(bounds)}, 1);
    require(intelligent.currentSelection() == bounds,
            "permission fallback must apply the window on the queried display");
    workflow.handleInitialResult(true, {physical(bounds)}, 1);
    workflow.handleInitialResult(false, {}, 1);
    require(readyCount == 1 && updates == 1 && selection.normalizedSelection() == bounds,
            "identical and failed initial results must preserve selection without preparing "
            "another frame");
    intelligent.beginCaptureSession(snow_shot::SmartSelectionMode::Window);
    workflow.handleInitialResult(true, {physical(child), physical(parent), physical(bounds)}, 1);
    require(updates == 1 && intelligent.toggleSelectionTarget() &&
                intelligent.currentSelection() == child,
            "an unchanged window marquee must still retain the newly returned child hierarchy");
    intelligent.beginCaptureSession(snow_shot::SmartSelectionMode::WindowSubElement);
    // The first result arrives while the image is still being acquired and the
    // pointer remains stationary. Image arrival must preserve that selection.
    display.image = QImage(200, 200, QImage::Format_RGBA8888);
    ScreenshotCaptureDisplayModelReconciler::applySnapshots(displays, {display});
    geometry.rebuild(displays);
    require(selection.normalizedSelection() == bounds,
            "image arrival must preserve the selection resolved on the prepared Retina canvas");
    workflow.handleInitialResult(true, {physical(parent), physical(bounds)}, 1);
    workflow.handleRefinement({physical(child), physical(parent), physical(bounds)}, 1);
    require(readyCount == 1 && updates == 3 && intelligent.currentSelection() == child,
            "refinement must update presentation without repeating initial readiness");
    require(intelligent.selectIndex(0), "explicit child selection failed");
    workflow.handleRefinement({physical(leaf), physical(child), physical(parent), physical(bounds)},
                              1);
    require(updates == 3 && intelligent.currentSelection() == child && intelligent.index() == 1,
            "refinement must retain new levels without preparing an unchanged explicit selection");
    intelligent.beginPress(QPointF(5, 5), child);
    workflow.handleInitialResult(true, {physical(bounds)}, 1);
    workflow.handleRefinement(
        {physical(leaf), physical(child), physical(parent), physical(bounds)});
    workflow.handleRefinement({physical(bounds)}, 1, true);
    require(updates == 3 && intelligent.currentSelection() == child &&
                intelligent.takePressSelection() == child,
            "press must suppress late initial results and refinement");
    interaction.confirmSelection();
    workflow.handleRefinement(
        {physical(leaf), physical(child), physical(parent), physical(bounds)});
    require(updates == 3, "editing must suppress late refinement");
    ++state.sessionId;
    interaction.returnToSelectionMode(true);
    workflow.handleInitialResult(true, {physical(parent), physical(bounds)});
    require(readyCount == 2, "a new capture must notify readiness again");
    workflow.handleRefinement({physical(bounds)}, 1, true);
    require(intelligent.currentSelection() == bounds && readyCount == 2,
            "permission revocation during refinement must replace children with the window");
    ++state.sessionId;
    interaction.returnToSelectionMode(true);
    workflow.handleRefreshFinished(false);
    require(interaction.manualSelecting() && readyCount == 3,
            "failed selector refresh must switch to manual selection and unblock initial reveal");
    workflow.handleRefreshFinished(false);
    require(readyCount == 3, "failed refresh must resolve initial readiness only once");

    ++state.sessionId;
    interaction.returnToSelectionMode(true);
    const int updatesBeforeUnchangedSession = updates;
    workflow.handleInitialResult(true, {physical(bounds)}, 1);
    require(readyCount == 4 && updates == updatesBeforeUnchangedSession,
            "an unchanged selection must still resolve the new capture's first result");
    workflow.handleInitialResult(true, {QRectF(500, 500, 20, 20)}, 1);
    require(selection.normalizedSelection().isEmpty() && !intelligent.hasCurrentSelection() &&
                updates == updatesBeforeUnchangedSession + 1,
            "an invalid path must clear the displayed selection and hierarchy once");
    workflow.handleInitialResult(true, {}, 1);
    require(updates == updatesBeforeUnchangedSession + 1 && readyCount == 4,
            "repeated empty paths must not prepare another frame");

    workflow.updateSmartSelectionMode(snow_shot::SmartSelectionMode::Disabled);
    require(interaction.manualSelecting() && selection.normalizedSelection().isEmpty() &&
                !intelligent.hasCurrentSelection() && readyCount == 5,
            "disabling hover selection must clear candidates and resolve pending presentation");
    workflow.handleRefreshFinished(true);
    workflow.handleInitialResult(true, {physical(bounds)}, 1);
    workflow.handleRefinement({physical(child), physical(bounds)}, 1, true);
    require(interaction.manualSelecting() && selection.normalizedSelection().isEmpty() &&
                readyCount == 5 && !workflow.returnToSelection(QPoint(10, 10)),
            "Disabled must ignore late results and remain manual when returning from editing");
    displays.startup = std::make_shared<ScreenshotStartupContext>();
    displays.startup->phase = ScreenshotStartupContext::Phase::Revealed;
    displays.startup->nativeDisplayId = 1;
    displays.startup->physicalPosition = QPoint(50, 50);
    workflow.updateSmartSelectionMode(snow_shot::SmartSelectionMode::Window);
    require(interaction.intelligentSelecting(),
            "reenabling an empty manual selection must restore lookup");
    workflow.handleInitialResult(true, {physical(child), physical(bounds)}, 1);
    require(selection.normalizedSelection() == bounds, "Window must select the enclosing frame");
    const auto firstTarget = service.target;
    const int firstCount = service.targets;
    workflow.updateSmartSelectionMode(snow_shot::SmartSelectionMode::Disabled);
    workflow.updateSmartSelectionMode(snow_shot::SmartSelectionMode::Window);
    require(firstCount > 0 && service.targets == firstCount + 1 && service.target == firstTarget,
            "returning to Window must query the stationary pointer again");
    workflow.handleInitialResult(true, {physical(bounds)}, 1);
    require(selection.normalizedSelection() == bounds && intelligent.hasCurrentSelection(),
            "returning to Window must restore a confirmable preview");
    interaction.confirmSelection();
    workflow.updateSmartSelectionMode(snow_shot::SmartSelectionMode::Disabled);
    require(selection.normalizedSelection() == bounds && interaction.movingSelection(),
            "live changes must preserve a confirmed selection");
    interaction.returnToSelectionMode(false);
    require(interaction.enterSelectionDrag(ScreenshotSelectionDragMode::Marquee),
            "start manual drag");
    workflow.updateSmartSelectionMode(snow_shot::SmartSelectionMode::WindowSubElement);
    require(interaction.dragging() && selection.normalizedSelection() == bounds,
            "live changes must preserve an in-progress manual drag");
}

void phasedSelectionPreservesUserIntent() {
    ScreenshotIntelligentSelectionModel model;
    const QRectF bounds(0, 0, 100, 100), parent(0, 0, 80, 80), child(0, 0, 40, 40),
        leaf(0, 0, 20, 20);
    model.beginCaptureSession(snow_shot::SmartSelectionMode::WindowSubElement);
    require(model.applyCanvasHitPath({parent, bounds}, bounds, 1), "initial path failed");
    require(model.applyCanvasRefinementPath({child, parent, bounds}, bounds, 1) &&
                model.currentSelection() == child,
            "stationary refinement must automatically deepen the marquee");
    require(!model.applyCanvasRefinementPath({child, parent, bounds}, bounds, 1),
            "duplicate refinement must not repaint");
    require(
        !model.applyCanvasRefinementPath({leaf, child, QRectF(0, 0, 90, 90), bounds}, bounds, 1),
        "a different ancestry must not replace the displayed path");
    require(model.selectIndex(1), "ancestor selection failed");
    require(model.applyCanvasRefinementPath({leaf, child, parent, bounds}, bounds, 1) &&
                model.currentSelection() == parent && model.index() == 2,
            "refinement must preserve an explicitly chosen rectangle by geometry");
    model.beginPress(QPointF(5, 5), parent);
    require(!model.applyCanvasRefinementPath({QRectF(0, 0, 10, 10), leaf, child, parent, bounds},
                                             bounds, 1) &&
                model.takePressSelection() == parent,
            "press must freeze refinement and confirmation geometry");
    model.resetTargetPreference();
    require(model.applyCanvasRefinementPath({QRectF(0, 0, 10, 10), leaf, child, parent, bounds},
                                            bounds, 1) &&
                model.index() == 0,
            "a target change must restore automatic selection");
    require(
        !model.applyCanvasRefinementPath(
            {QRectF(0, 0, 0.5, 0.5), QRectF(0, 0, 10, 10), leaf, child, parent, bounds}, bounds, 1),
        "minimum-size filtering must happen before extension comparison");
    const QRectF deeper(0, 0, 5, 5);
    require(model.selectIndex(2) &&
                model.updateSmartSelectionMode(snow_shot::SmartSelectionMode::Window) &&
                model.updateSmartSelectionMode(snow_shot::SmartSelectionMode::WindowSubElement) &&
                model.applyCanvasRefinementPath(
                    {deeper, QRectF(0, 0, 10, 10), leaf, child, parent, bounds}, bounds, 1) &&
                model.currentSelection() == deeper,
            "changing modes must restore automatic child refinement after explicit hierarchy "
            "navigation");
}

void intelligentSelectionTargetsPreserveElementPathBehavior() {
#ifdef Q_OS_MACOS
    {
        ScreenshotIntelligentSelectionModel model;
        const QRectF window(0, 0, 100, 100), pane(0, 0, 80, 80), text(10, 10, 20, 20);
        model.beginCaptureSession(snow_shot::SmartSelectionMode::WindowSubElement);
        require(model.applyCanvasHitPath({text, window}, window, 1), "initial AX path failed");
        require(model.selectIndex(1), "explicit AX window selection failed");
        require(model.applyCanvasRefinementPath({text, pane, window}, window, 1) &&
                    model.currentSelection() == window,
                "new AX containers must preserve an explicitly chosen enclosing frame");
    }
#endif
    ScreenshotIntelligentSelectionModel selection;
    const QRectF nestedElement(30, 30, 20, 10);
    const QRectF childElement(20, 20, 60, 40);
    const QRectF window(10, 10, 100, 80);
    const QRectF bounds(0, 0, 200, 160);

    selection.beginCaptureSession(snow_shot::SmartSelectionMode::WindowSubElement);
    require(selection.smartSelectionEnabled() &&
                selection.selectionTarget() ==
                    ScreenshotIntelligentSelectionTarget::WindowSubElement &&
                selection.applyCanvasHitPath({nestedElement, childElement, window}, bounds, 1.0) &&
                selection.index() == 0 && selection.currentSelection() == nestedElement,
            "enabled Smart selection must initially capture the deepest child element");
    require(selection.setIndex(1) && selection.currentSelection() == childElement &&
                selection.applyCanvasHitPath({nestedElement, childElement, window}, bounds, 1.0) &&
                selection.index() == 1,
            "an unchanged element hit path must preserve its selected level");

    const QRectF nextElement(130, 30, 20, 10);
    const QRectF nextWindow(120, 10, 70, 80);
    require(selection.applyCanvasHitPath({nextElement, nextWindow}, bounds, 1.0) &&
                selection.index() == 0 && selection.currentSelection() == nextElement,
            "a changed element hit path must restart at its deepest hit");
    require(selection.setIndex(99) && selection.index() == 1 &&
                selection.currentSelection() == nextWindow,
            "element selection must retain the original full-path navigation");
    require(selection.applyCanvasHitPath({nextWindow}, bounds, 1.0) && selection.index() == 0 &&
                selection.currentSelection() == nextWindow,
            "element selection must retain the original window fallback");

    require(selection.toggleSelectionTarget() &&
                selection.selectionTarget() == ScreenshotIntelligentSelectionTarget::Window &&
                selection.currentSelection() == nextWindow && selection.setIndex(0) &&
                selection.index() == 0,
            "window mode must lock an element path to its outermost window");

    selection.beginCaptureSession(snow_shot::SmartSelectionMode::WindowSubElement);
    require(selection.selectionTarget() == ScreenshotIntelligentSelectionTarget::WindowSubElement,
            "capture without a supplied preference must retain the default child-element mode");

    selection.beginCaptureSession(snow_shot::SmartSelectionMode::Disabled);
    require(!selection.smartSelectionEnabled() &&
                selection.selectionTarget() == ScreenshotIntelligentSelectionTarget::Window &&
                !selection.toggleSelectionTarget() &&
                !selection.applyCanvasHitPath({nestedElement, childElement, window}, bounds, 1.0) &&
                !selection.hasCurrentSelection(),
            "disabled Smart selection must reject automatic selection");
    selection.beginCaptureSession(snow_shot::SmartSelectionMode::Window);
    require(selection.applyCanvasHitPath({nestedElement, childElement, window}, bounds, 1.0) &&
                selection.currentSelection() == window,
            "window mode must select the enclosing window");

    require(selection.updateSmartSelectionMode(snow_shot::SmartSelectionMode::WindowSubElement) &&
                selection.selectionTarget() ==
                    ScreenshotIntelligentSelectionTarget::WindowSubElement &&
                selection.index() == 0 && selection.currentSelection() == nestedElement &&
                selection.updateSmartSelectionMode(snow_shot::SmartSelectionMode::Window) &&
                selection.selectionTarget() == ScreenshotIntelligentSelectionTarget::Window &&
                selection.index() == 2 && selection.currentSelection() == window,
            "a live Smart selection setting change must immediately enforce its target policy");
}

void captureSessionsApplyTheCurrentSmartSelectionSetting() {
    ScreenshotCaptureState enabledState;
    enabledState.sessionState = ScreenshotSessionState::IdlePrepared;
    ScreenshotDisplaySession enabledDisplays;
    ScreenshotGeometryMapper enabledGeometry;
    ScreenshotInteractionState enabledInteraction;
    ScreenshotSelectionModel enabledSelection;
    ScreenshotIntelligentSelectionModel enabledIntelligentSelection;
    CaptureRuntime enabledRuntime;
    auto enabledWorkflow =
        makeWorkflow(enabledState, enabledDisplays, enabledGeometry, enabledInteraction,
                     enabledSelection, enabledIntelligentSelection, enabledRuntime,
                     snow_shot::SmartSelectionMode::WindowSubElement);

    enabledWorkflow.startCapture({});
    require(enabledIntelligentSelection.selectionTarget() ==
                ScreenshotIntelligentSelectionTarget::WindowSubElement,
            "an enabled capture session must begin in child-element mode");
    require(enabledIntelligentSelection.toggleSelectionTarget(),
            "enabled capture session must allow the target mode to switch");
    enabledWorkflow.startCapture({});
    require(enabledIntelligentSelection.selectionTarget() ==
                ScreenshotIntelligentSelectionTarget::WindowSubElement,
            "a new capture session must use the configured child-element mode");

    ScreenshotCaptureState disabledState;
    disabledState.sessionState = ScreenshotSessionState::IdlePrepared;
    ScreenshotDisplaySession disabledDisplays;
    ScreenshotGeometryMapper disabledGeometry;
    ScreenshotInteractionState disabledInteraction;
    ScreenshotSelectionModel disabledSelection;
    ScreenshotIntelligentSelectionModel disabledIntelligentSelection;
    CaptureRuntime disabledRuntime;
    auto disabledWorkflow = makeWorkflow(
        disabledState, disabledDisplays, disabledGeometry, disabledInteraction, disabledSelection,
        disabledIntelligentSelection, disabledRuntime, snow_shot::SmartSelectionMode::Disabled);

    disabledWorkflow.startCapture({});
    require(disabledIntelligentSelection.selectionTarget() ==
                    ScreenshotIntelligentSelectionTarget::Window &&
                !disabledIntelligentSelection.toggleSelectionTarget(),
            "a disabled capture session must reject target switching");
}
} // namespace

void initialCaptureSnapshotsScreenshotSettings() {
    ScreenshotCaptureState state;
    state.sessionState = ScreenshotSessionState::IdlePrepared;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotInteractionState interaction;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligentSelection;
    CaptureRuntime runtime;
    bool enabled = false;
    bool captureCursor = false;
    ScreenshotCaptureWorkflowContext context{
        state, runtime, geometry, displays, interaction, selection, intelligentSelection, {}};
    context.restoreOriginalScreenColors = [&enabled]() { return enabled; };
    context.showCursor = [&captureCursor]() { return captureCursor; };
    ScreenshotCaptureWorkflow workflow(context);
    workflow.startCapture({});
    require(!runtime.lastCaptureRequest.restoreOriginalScreenColors &&
                !state.restoreOriginalScreenColors && runtime.lastCaptureRequest.captureCursor &&
                state.captureCursor && !displays.cursorVisible,
            "capture must propagate disabled screenshot settings");
    enabled = true;
    captureCursor = true;
    require(!state.restoreOriginalScreenColors && state.captureCursor && !displays.cursorVisible,
            "active capture must retain its setting snapshot");
    workflow.startCapture({});
    require(runtime.lastCaptureRequest.restoreOriginalScreenColors &&
                state.restoreOriginalScreenColors && runtime.lastCaptureRequest.captureCursor &&
                state.captureCursor && displays.cursorVisible,
            "normal capture must honor the enabled cursor setting with smart selection");
    using Workflow = ScreenshotCaptureWorkflow;
    int waits = 0;
    const auto startWithWait = [&] {
        workflow.startCapture({.mode = Workflow::StartMode::ExternalDrag,
                               .beforeAcquisition = [&waits] { ++waits; }});
    };
    startWithWait();
    require(!waits && bool(runtime.lastCaptureRequest.beforeAcquisition),
            "dispatch must transfer the compositor wait without blocking the caller");
    runtime.lastCaptureRequest.beforeAcquisition();
    require(waits == 1, "the acquisition worker receives the toolbar fence");
    const int dispatches = runtime.captureAllAsyncCalls;
    workflow.setCaptureSuspended(true);
    startWithWait();
    require(runtime.captureAllAsyncCalls == dispatches && waits == 1,
            "a suspended start must drop its compositor wait without dispatch");
    workflow.setCaptureSuspended(false);
    workflow.startCapture({.mode = Workflow::StartMode::ExternalDrag});
    require(!runtime.lastCaptureRequest.beforeAcquisition, "a hide fence belongs to one capture");
    require(runtime.lastCaptureRequest.restoreOriginalScreenColors &&
                runtime.lastCaptureRequest.captureCursor && state.captureCursor,
            "external region drags must also observe the cursor setting");
}

void toolbarVisibilityIsIndependentOfInputAndPreparation() {
    using Mode = ScreenshotCaptureWorkflow::StartMode;
    using Preparation = ScreenshotCaptureWorkflow::ToolbarPreparation;
    using Visibility = ScreenshotCaptureWorkflow::ToolbarVisibility;
    for (const auto mode : {Mode::Normal, Mode::ExternalDrag}) {
        for (const auto preparation : {Preparation::Prewarm, Preparation::OnDemand}) {
            ScreenshotCaptureState state;
            ScreenshotDisplaySession displays;
            ScreenshotGeometryMapper geometry;
            ScreenshotInteractionState interaction;
            ScreenshotSelectionModel selection;
            ScreenshotIntelligentSelectionModel intelligent;
            CaptureRuntime runtime;
            auto workflow = makeWorkflow(state, displays, geometry, interaction, selection,
                                         intelligent, runtime);
            for (const auto visibility : {Visibility::Suppressed, Visibility::ShowAfterSelection,
                                          Visibility::Suppressed, Visibility::ShowAfterSelection}) {
                workflow.startCapture({.mode = mode,
                                       .toolbarPreparation = preparation,
                                       .toolbarVisibility = visibility});
                CapturedDisplayModel snapshot;
                snapshot.stableId = QStringLiteral("primary");
                snapshot.physicalRect = QRect(0, 0, 64, 48);
                snapshot.logicalRect = snapshot.physicalRect;
                snapshot.image = QImage(64, 48, QImage::Format_RGBA8888);
                snapshot.image.fill(Qt::blue);
                runtime.deliverResult(successfulResult(state.sessionId, snapshot));
                selection.setSelectionStartEnd({10, 10}, {30, 20});
                interaction.finishDrag();
                interaction.confirmSelection();
                state.sessionState = ScreenshotSessionState::Editing;
                require(workflow.suppressCaptureToolbar() == (visibility == Visibility::Suppressed),
                        "confirmed selection must use this request's toolbar visibility regardless "
                        "of input mode, preparation strategy, or previous capture");
                workflow.cancelCapture();
            }
        }
    }
}

void explicitToolCommandEnablesOnlyVisibleCaptureToolbar() {
    using Mode = ScreenshotCaptureWorkflow::StartMode;
    using Preparation = ScreenshotCaptureWorkflow::ToolbarPreparation;
    using Visibility = ScreenshotCaptureWorkflow::ToolbarVisibility;
    using Presentation = ScreenshotCaptureWorkflow::PresentationMode;
    for (const auto mode : {Mode::Normal, Mode::ExternalDrag}) {
        for (const auto presentation :
             {Presentation::Visible, Presentation::Minimal, Presentation::Silent}) {
            ScreenshotCaptureState state;
            ScreenshotDisplaySession displays;
            ScreenshotGeometryMapper geometry;
            ScreenshotInteractionState interaction;
            ScreenshotSelectionModel selection;
            ScreenshotIntelligentSelectionModel intelligent;
            CaptureRuntime runtime;
            auto workflow = makeWorkflow(state, displays, geometry, interaction, selection,
                                         intelligent, runtime);
            workflow.startCapture({.mode = mode,
                                   .toolbarPreparation = Preparation::OnDemand,
                                   .toolbarVisibility = Visibility::Suppressed,
                                   .presentation = presentation});
            require(displays.minimalMode == (presentation == Presentation::Minimal),
                    "capture startup latches minimal mode for the requested session");
            const quint64 sessionId = state.sessionId;
            const int captureRequests = runtime.captureAllAsyncCalls;
            workflow.enableCaptureToolbar();
            workflow.enableCaptureToolbar();
            require(workflow.suppressCaptureToolbar() == (presentation == Presentation::Silent) &&
                        state.presentationSuppressed == (presentation == Presentation::Silent),
                    "explicit tools must enable quick capture's toolbar while keeping silent "
                    "sessions hidden");
            require(state.sessionId == sessionId &&
                        runtime.captureAllAsyncCalls == captureRequests &&
                        runtime.showOverlayCalls == 0 && runtime.prewarmToolbarSurfaceCalls == 0,
                    "enabling the toolbar must preserve capture and defer presentation until the "
                    "requested tool is active");
            workflow.cancelCapture();
            workflow.startCapture({.mode = mode,
                                   .toolbarPreparation = Preparation::OnDemand,
                                   .toolbarVisibility = Visibility::Suppressed});
            require(!displays.minimalMode && workflow.suppressCaptureToolbar(),
                    "the next quick capture restores its ordinary presentation and toolbar policy");
        }
    }
}

void normalCaptureRestoresToolbarAfterSuppressedCapture() {
    using Mode = ScreenshotCaptureWorkflow::StartMode;
    for (const auto mode : {Mode::ExternalDrag, Mode::Normal}) {
        for (const bool exportCleanup : {false, true}) {
            ScreenshotCaptureState state;
            ScreenshotDisplaySession displays;
            ScreenshotGeometryMapper geometry;
            ScreenshotInteractionState interaction;
            ScreenshotSelectionModel selection;
            ScreenshotIntelligentSelectionModel intelligent;
            CaptureRuntime runtime;
            auto workflow = makeWorkflow(state, displays, geometry, interaction, selection,
                                         intelligent, runtime);
            workflow.startCapture(
                {.mode = mode,
                 .toolbarPreparation = ScreenshotCaptureWorkflow::ToolbarPreparation::OnDemand,
                 .toolbarVisibility = ScreenshotCaptureWorkflow::ToolbarVisibility::Suppressed});
            require(runtime.prewarmToolbarSurfaceCalls == 0,
                    "on-demand captures must not prepare an unused editing toolbar");
            require(workflow.suppressCaptureToolbar(),
                    "explicit suppression must hide the toolbar for either input mode");
            if (exportCleanup) {
                workflow.finishCaptureForExport(ScreenshotCaptureFocusDisposition::KeepCurrent, 1);
            } else {
                workflow.cancelCapture();
            }
            // History editing starts the workflow directly with its default mode.
            workflow.startCapture({});
            require(!workflow.suppressCaptureToolbar(),
                    "a history edit must restore the toolbar after any suppressed capture");
            require(runtime.prewarmToolbarSurfaceCalls == 1,
                    "normal capture must restore toolbar prewarming after on-demand capture");
        }
    }
}

void noToolbarCaptureWaitsForUserSelection() {
    for (const bool preparedDisplay : {false, true}) {
        for (const auto mode :
             {snow_shot::SmartSelectionMode::Disabled, snow_shot::SmartSelectionMode::Window,
              snow_shot::SmartSelectionMode::WindowSubElement}) {
            ScreenshotCaptureState state;
            ScreenshotDisplaySession displays;
            ScreenshotGeometryMapper geometry;
            ScreenshotInteractionState interaction;
            ScreenshotSelectionModel selection;
            ScreenshotIntelligentSelectionModel intelligent;
            CaptureRuntime runtime;
            runtime.seedActiveDisplayOnPrepare = preparedDisplay;
            runtime.acceptSelectorHitTest = mode == snow_shot::SmartSelectionMode::Disabled;
            auto workflow = makeWorkflow(state, displays, geometry, interaction, selection,
                                         intelligent, runtime, mode);
            workflow.startCapture(
                {.toolbarPreparation = ScreenshotCaptureWorkflow::ToolbarPreparation::OnDemand,
                 .toolbarVisibility = ScreenshotCaptureWorkflow::ToolbarVisibility::Suppressed});

            CapturedDisplayModel snapshot;
            snapshot.stableId = QStringLiteral("primary");
            snapshot.physicalRect = QRect(0, 0, 64, 48);
            snapshot.logicalRect = snapshot.physicalRect;
            snapshot.image = QImage(64, 48, QImage::Format_RGBA8888);
            snapshot.image.fill(Qt::blue);
            runtime.deliverResult(successfulResult(state.sessionId, snapshot));

            require(runtime.capturedImageShowCalls == 1 && !interaction.inactive(),
                    "no-toolbar hotkey capture must present the selection overlay");
            require(!interaction.dragging() && !selection.hasPixelSelection(),
                    "no-toolbar hotkey capture must wait for a press before starting a drag");
            require(intelligent.smartSelectionMode() == mode,
                    "hiding the toolbar must preserve the configured smart-selection behavior");
            require(
                mode != snow_shot::SmartSelectionMode::Disabled || interaction.manualSelecting(),
                "Disabled must present manual selection without waiting for an accepted hit test");
            require((runtime.startWorkflowRefreshCalls > 0) ==
                        (mode != snow_shot::SmartSelectionMode::Disabled),
                    "only enabled modes may initialize automatic selection");
            require(runtime.prewarmToolbarSurfaceCalls == 0,
                    "on-demand capture must not prepare the toolbar during presentation");
        }
    }
}

void externalDragBypassesSelectorAndPreparesBeforeReveal() {
    for (const bool cancelBeforeReveal : {false, true}) {
        ScreenshotCaptureState state;
        state.sessionState = ScreenshotSessionState::IdlePrepared;
        ScreenshotDisplaySession displays;
        ScreenshotGeometryMapper geometry;
        ScreenshotInteractionState interaction;
        ScreenshotSelectionModel selection;
        ScreenshotIntelligentSelectionModel intelligent;
        CaptureRuntime runtime;
        runtime.seedActiveDisplayOnPrepare = true;
        runtime.acceptSelectorHitTest = true;
        ScreenshotCaptureWorkflowContext context{state,       runtime,   geometry,    displays,
                                                 interaction, selection, intelligent, {}};
        ScreenshotCaptureWorkflow* active = nullptr;
        int prepared = 0;
        int presented = 0;
        int hoverPickerSamples = 0;
        context.presentation.updateColorPicker = [&] { ++hoverPickerSamples; };
        context.presentation.beforeCapturePresented = [&]() {
            require(runtime.showOverlayCalls == 0 && !geometry.isEmpty(),
                    "external selection must prepare against final geometry before reveal");
            ++prepared;
            selection.setSelectionStartEnd({10, 10}, {30, 20});
            if (cancelBeforeReveal)
                active->cancelCapture();
        };
        context.presentation.capturePresented = [&]() {
            ++presented;
            require(prepared == 1 && selection.pixelSelection() == QRect(10, 10, 21, 11),
                    "first presentation must retain the supplied drag rectangle");
        };
        ScreenshotCaptureWorkflow workflow(context);
        active = &workflow;
        workflow.startCapture({.mode = ScreenshotCaptureWorkflow::StartMode::ExternalDrag});
        require(runtime.prewarmToolbarSurfaceCalls == 1,
                "external drags entering editing must retain toolbar prewarming");
        require(runtime.startWorkflowRefreshCalls == 0 && interaction.manualSelecting(),
                "global mouse capture must not initialize or wait on smart selection");
        CapturedDisplayModel snapshot;
        snapshot.stableId = QStringLiteral("primary");
        snapshot.name = QStringLiteral("Primary");
        snapshot.physicalRect = QRect(0, 0, 64, 48);
        snapshot.logicalRect = snapshot.physicalRect;
        snapshot.image = QImage(64, 48, QImage::Format_RGBA8888);
        snapshot.image.fill(Qt::blue);
        const auto result = successfulResult(state.sessionId, snapshot);
        runtime.deliverResult(result);
        runtime.deliverResult(result);
        const bool framePacedReveal =
            !cancelBeforeReveal && runtime.showOverlayModes.size() == 1 &&
            runtime.showOverlayModes.first() == ScreenshotOverlayShowMode::CapturedImageFramePaced;
        require(prepared == 1 && presented == (cancelBeforeReveal ? 0 : 1) &&
                    runtime.showOverlayCalls == (cancelBeforeReveal ? 0 : 1) &&
                    (cancelBeforeReveal || framePacedReveal),
                "external capture must present once frame-paced, or stay hidden after cancel");
        require(hoverPickerSamples == 0, "external reveal uses the drag endpoint for its picker");
        require(runtime.capturedImageShowCalls == 0,
                "frame-paced external reveals must not take the synchronous reveal path");
        require(runtime.startWorkflowRefreshCalls == 0,
                "external capture presentation must not launch a late selector refresh");
        if (!cancelBeforeReveal) {
            interaction.finishDrag();
            interaction.confirmSelection();
            state.sessionState = ScreenshotSessionState::Editing;
            require(!workflow.suppressCaptureToolbar(),
                    "external drags entering editing must allow the screenshot toolbar");
            const quint64 completedSession = state.sessionId;
            workflow.handleDisplayConfigurationChanged();
            require(
                state.sessionId == completedSession && !interaction.inactive(),
                "completed global selections must retain normal editing display-change behavior");
        }
    }
}

void nativeDisplayChangeRefreshesTheLayoutAndCancelsStartup() {
    ScreenshotCaptureState state;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotInteractionState interaction;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    CaptureRuntime runtime;
    ScreenshotCaptureWorkflowContext context{state,       runtime,   geometry,    displays,
                                             interaction, selection, intelligent, {}};
    QList<ScreenshotCaptureFailureReason> failures;
    context.captureFailed = [&](ScreenshotCaptureFailureReason reason) { failures.append(reason); };
    ScreenshotCaptureWorkflow workflow(std::move(context));
    workflow.startCapture({});
    const auto revision = runtime.lastCaptureRequest.layoutRevision;
    ScreenshotCaptureResult failed;
    failed.requestId = runtime.lastCaptureRequest.requestId;
    failed.failure = {QStringLiteral("Injected geometry mismatch"),
                      snow_shot::CaptureFailure::Kind::DisplayChange};
    runtime.deliverResult(failed);
    require(failures == QList{ScreenshotCaptureFailureReason::DisplayChange} &&
                !state.captureInProgress && runtime.lastRefreshRequestId > revision,
            "a native layout mismatch must cancel startup and schedule a fresh revision");
    workflow.startCapture({});
    require(runtime.lastCaptureRequest.layoutRevision == runtime.lastRefreshRequestId,
            "a shortcut during layout recovery must use the new revision");
    workflow.cancelCapture();
}

void externalDragDisplayChangesInvalidatePendingCapture() {
    ScreenshotCaptureState state;
    state.sessionState = ScreenshotSessionState::IdlePrepared;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotInteractionState interaction;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    CaptureRuntime runtime;
    int terminated = 0;
    ScreenshotCaptureWorkflowContext context{state,       runtime,   geometry,    displays,
                                             interaction, selection, intelligent, {}};
    context.captureTerminated = [&](ScreenshotCaptureEndReason) { ++terminated; };
    ScreenshotCaptureWorkflow workflow(context);
    workflow.startCapture({.mode = ScreenshotCaptureWorkflow::StartMode::ExternalDrag});
    const quint64 pending = state.sessionId;
    workflow.handleDisplayConfigurationChanged();
    require(terminated == 1 && state.sessionId != pending && interaction.inactive(),
            "display changes must cancel a global drag before its geometry becomes stale");
    CapturedDisplayModel snapshot;
    snapshot.physicalRect = QRect(0, 0, 100, 100);
    snapshot.image = QImage(100, 100, QImage::Format_RGBA8888);
    snapshot.image.fill(Qt::red);
    runtime.deliverResult(successfulResult(pending, snapshot));
    require(runtime.capturedImageShowCalls == 0 && interaction.inactive(),
            "cancelled global capture results must never reopen the overlay");
}

void globalDragCoordinatesStayPhysicalAcrossDifferentDisplayScales() {
    ScreenshotDisplaySession displays;
    CapturedDisplayModel left;
    left.active = true;
    left.physicalRect = QRect(-1920, -200, 1920, 1080);
    left.canvasRect = QRect(0, 0, 1920, 1080);
    left.logicalRect = QRect(-1536, -160, 1536, 864);
    CapturedDisplayModel right;
    right.active = true;
    right.physicalRect = QRect(0, 0, 2560, 1440);
    right.canvasRect = QRect(1920, 200, 2560, 1440);
    right.logicalRect = QRect(0, 0, 1707, 960);
    displays.appendDisplay(left);
    displays.appendDisplay(right);
    ScreenshotGeometryMapper geometry;
    const QPointF start = geometry.canvasPositionForPhysicalPoint(displays, {-100, -100});
    const QPointF end = geometry.canvasPositionForPhysicalPoint(displays, {1500, 900});
    require(start == QPointF(1820, 100) && end == QPointF(3420, 1100) &&
                QRectF(start, end).size() == QSizeF(1600, 1000),
            "mixed-DPI drags must retain physical pixel dimensions and negative monitor origins");
}

void recapturePreservesEditingStateAndRollsBackFailures() {
    ScreenshotCaptureState state;
    state.sessionState = ScreenshotSessionState::Editing;
    ScreenshotDisplaySession displays;
    CapturedDisplayModel original;
    original.stableId = QStringLiteral("primary");
    original.name = QStringLiteral("Primary");
    original.physicalRect = QRect(0, 0, 64, 48);
    original.logicalRect = original.physicalRect;
    original.image = QImage(64, 48, QImage::Format_RGBA8888);
    original.image.fill(Qt::red);
    original.active = true;
    original.cursorPatch = QImage(3, 4, QImage::Format_RGBA8888);
    original.cursorPatch.fill(Qt::green);
    original.cursorPixelRect = QRect(5, 6, 3, 4);
    displays.appendDisplay(original);
    displays.cursorVisible = true;
    displays.cursorAvailable = true;
    ScreenshotGeometryMapper geometry;
    geometry.rebuild(displays);
    ScreenshotInteractionState interaction;
    interaction.setMoveTool(true, false);
    ScreenshotSelectionModel selection;
    selection.setSelectionStartEnd({10, 8}, {30, 20});
    ScreenshotIntelligentSelectionModel intelligent;
    CaptureRuntime runtime;
    bool captureCursor = true;
    int completions = 0;
    bool lastSucceeded = false;
    ScreenshotCaptureWorkflowContext context{state,       runtime,   geometry,    displays,
                                             interaction, selection, intelligent, {}};
    context.showCursor = [&captureCursor]() { return captureCursor; };
    context.recaptureCompleted = [&](bool succeeded, const QString&) {
        ++completions;
        lastSucceeded = succeeded;
    };
    int sessionTransitions = 0;
    context.captureStarting = [&](bool) { ++sessionTransitions; };
    context.captureEnding = [&](ScreenshotCaptureFocusDisposition) { ++sessionTransitions; };
    context.captureEnded = [&] { ++sessionTransitions; };
    ScreenshotCaptureWorkflow workflow(context);

    QVector<std::uint32_t> excludedWindowIds{101, 202};
    require(workflow.startRecapture(excludedWindowIds) && workflow.recaptureInProgress() &&
                runtime.lastCaptureRequest.purpose == ScreenshotCapturePurpose::Recapture &&
                runtime.lastCaptureRequest.captureCursor,
            "recapture must dispatch a distinct request with the current cursor setting");
    excludedWindowIds.clear();
    require(runtime.lastCaptureRequest.excludedWindowIds == QVector<std::uint32_t>{101, 202},
            "recapture must own both overlay and toolbar exclusions after dispatch");
    const QRect selectionBefore = selection.pixelSelection();
    const ScreenshotCaptureMode modeBefore = interaction.mode();
    CapturedDisplayModel replacement = original;
    replacement.image.fill(Qt::blue);
    replacement.cursorPatch.fill(Qt::yellow);
    replacement.cursorPixelRect.moveTopLeft(QPoint(7, 8));
    auto cursorResult =
        successfulRecaptureResult(runtime.lastCaptureRequest.requestId, replacement);
    cursorResult.cursorAvailable = true;
    runtime.deliverResult(cursorResult);
    require(displays.cursorVisible && displays.cursorAvailable &&
                displays.displayAt(0).cursorPatch == replacement.cursorPatch &&
                displays.displayAt(0).cursorPixelRect == replacement.cursorPixelRect,
            "recapture must replace cursor pixels while retaining session visibility");
    require(runtime.createColorPickerCalls == 0 && runtime.releaseColorPickerCalls == 0,
            "recapture must leave the existing session picker lifetime unchanged");
    require(completions == 1 && lastSucceeded && !workflow.recaptureInProgress() &&
                displays.displayAt(0).image.pixelColor(0, 0) == QColor(Qt::blue),
            "successful recapture must replace the desktop image exactly once");
    require(selection.pixelSelection() == selectionBefore && interaction.mode() == modeBefore &&
                interaction.moveToolActive() && runtime.clearDocumentCalls == 0 &&
                runtime.applyDisplayModelsCalls == 1,
            "successful recapture must preserve selection, interaction, and canvas state");

    captureCursor = false;
    require(workflow.startRecapture() && runtime.lastCaptureRequest.captureCursor &&
                runtime.lastCaptureRequest.excludedWindowIds.isEmpty(),
            "recapture must retain acquisition independently of the visibility default");
    ScreenshotCaptureResult failed;
    failed.requestId = runtime.lastCaptureRequest.requestId;
    failed.purpose = ScreenshotCapturePurpose::Recapture;
    failed.failure = QStringLiteral("capture failed");
    runtime.deliverResult(failed);
    require(completions == 2 && !lastSucceeded &&
                displays.displayAt(0).image.pixelColor(0, 0) == QColor(Qt::blue) &&
                state.sessionState == ScreenshotSessionState::Editing &&
                selection.pixelSelection() == selectionBefore &&
                runtime.applyDisplayModelsCalls == 1,
            "failed recapture must retain the previous image and complete editing state");

    require(workflow.startRecapture(), "recapture must recover after a failure");
    ScreenshotCaptureResult empty;
    empty.requestId = runtime.lastCaptureRequest.requestId;
    empty.purpose = ScreenshotCapturePurpose::Recapture;
    empty.succeeded = true;
    runtime.deliverResult(empty);
    require(completions == 3 && !lastSucceeded && runtime.refreshLayoutCalls == 1 &&
                displays.displayAt(0).image.pixelColor(0, 0) == QColor(Qt::blue),
            "empty successful results must refresh the layout and preserve the old image");

    require(workflow.startRecapture(), "recapture must resume after an empty result");
    const auto previousRevision = runtime.lastCaptureRequest.layoutRevision;
    failed.requestId = runtime.lastCaptureRequest.requestId;
    failed.failure = {QStringLiteral("native display mismatch"),
                      snow_shot::CaptureFailure::Kind::DisplayChange};
    runtime.deliverResult(failed);
    require(completions == 4 && !lastSucceeded && selection.pixelSelection() == selectionBefore &&
                displays.displayAt(0).image.pixelColor(0, 0) == QColor(Qt::blue),
            "a native layout change must preserve the selection and previous image");

    require(workflow.startRecapture() &&
                runtime.lastCaptureRequest.layoutRevision > previousRevision,
            "recapture must use a fresh layout revision after a native mismatch");
    const quint64 pendingRequestId = runtime.lastCaptureRequest.requestId;
    ScreenshotCaptureResult wrongPurpose = successfulRecaptureResult(pendingRequestId, replacement);
    wrongPurpose.purpose = ScreenshotCapturePurpose::Initial;
    runtime.deliverResult(wrongPurpose);
    require(workflow.recaptureInProgress() && completions == 4,
            "an initial-capture result must not complete a pending recapture");
    workflow.shutdownCaptureWorker();
    require(!workflow.recaptureInProgress() && completions == 5 && !lastSucceeded &&
                displays.displayAt(0).image.pixelColor(0, 0) == QColor(Qt::blue),
            "worker teardown must cancel recapture without changing the current image");
    runtime.deliverResult(successfulRecaptureResult(pendingRequestId, replacement));
    require(completions == 5 && displays.displayAt(0).image.pixelColor(0, 0) == QColor(Qt::blue),
            "a stale recapture callback after teardown must be ignored");
    require(sessionTransitions == 0,
            "recapture success, failure, and cancellation must retain the session's focus and "
            "background-window lease");
}

void colorPickerFollowsCaptureSessionLifetime() {
    ScreenshotCaptureState state;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotInteractionState interaction;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligentSelection;
    CaptureRuntime runtime;
    runtime.seedActiveDisplayOnPrepare = true;
    ScreenshotCaptureWorkflowContext context{
        state, runtime, geometry, displays, interaction, selection, intelligentSelection, {}};
    QList<ScreenshotCaptureFailureReason> failures;
    context.captureFailed = [&](ScreenshotCaptureFailureReason reason) { failures.append(reason); };
    ScreenshotCaptureWorkflow workflow(std::move(context));
    workflow.startCapture(
        {.mode = ScreenshotCaptureWorkflow::StartMode::ExternalDrag,
         .toolbarPreparation = ScreenshotCaptureWorkflow::ToolbarPreparation::OnDemand});
    require(runtime.colorPickerAlive && runtime.createColorPickerCalls == 1 &&
                runtime.prepareColorPickerCalls == 1 && runtime.prewarmToolbarSurfaceCalls == 0,
            "every capture must create and prepare a picker independently of the toolbar");
    const auto index = [&](const char* operation) {
        return runtime.operations.indexOf(QString::fromLatin1(operation));
    };
    require(index("create-picker") < index("prepare-overlays") &&
                index("capture-dispatched") < index("prepare-picker"),
            "picker creation must precede preparation and native preparation must follow dispatch");
    if (index("show-overlays") >= 0) {
        require(index("prepare-picker") < index("show-overlays"),
                "the picker must be prepared before overlay presentation");
    }
    workflow.startCapture({});
    require(runtime.createColorPickerCalls == 2 && runtime.releaseColorPickerCalls == 1 &&
                runtime.colorPickerAlive,
            "restarting must release the previous picker and create a replacement");
    workflow.cancelCapture();
    require(!runtime.colorPickerAlive && runtime.releaseColorPickerCalls == 2,
            "cancellation must release the session picker");
    workflow.prewarmResources();
    require(runtime.createColorPickerCalls == 2 && !runtime.colorPickerAlive,
            "cleanup and idle prewarm must leave the picker absent");
    int settled = 0;
    workflow.startCapture(
        {.firstPresentation = snow_shot::presentation::FirstPresentation([&] { ++settled; })});
    ScreenshotCaptureResult failed;
    failed.requestId = runtime.lastCaptureRequest.requestId;
    failed.purpose = ScreenshotCapturePurpose::Initial;
    failed.failure = QStringLiteral("Frame acquisition failed");
    runtime.deliverResult(failed);
    require(failures == QList{ScreenshotCaptureFailureReason::Acquisition},
            "a native capture error must report acquisition failure");
    require(!runtime.colorPickerAlive && runtime.releaseColorPickerCalls == 3,
            "asynchronous capture failure must release the picker");
    const int preparations = runtime.prepareColorPickerCalls;
    runtime.deliverResult(failed);
    require(settled == 1 && failures.size() == 1,
            "a stale failure must not settle or report twice");
    require(runtime.createColorPickerCalls == 3 && runtime.prepareColorPickerCalls == preparations,
            "stale capture results must not recreate or prepare the picker");
    workflow.startCapture({});
    failed.requestId = runtime.lastCaptureRequest.requestId;
    failed.failure.kind = snow_shot::CaptureFailure::Kind::BlockingFirstFrameTimeout;
    runtime.deliverResult(failed);
    require(failures.size() == 1 && !state.captureInProgress,
            "an intentionally silent timeout must end the session without feedback");
}

void invocationSnapshotIsSharedUntilInput() {
    ScreenshotCaptureState state;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotInteractionState interaction;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    CaptureRuntime runtime;
    runtime.seedActiveDisplayOnPrepare = false;
    runtime.acceptSelectorHitTest = true;
    int cursorReads = 0;
    QPoint liveCursor(17, 11);
    ScreenshotCaptureWorkflowContext context{state,       runtime,   geometry,    displays,
                                             interaction, selection, intelligent, {}};
    context.cursorPosition = [&] {
        ++cursorReads;
        return liveCursor;
    };
    ScreenshotCaptureWorkflow workflow(context);
    int settled = 0;
    workflow.startCapture(
        {.firstPresentation = snow_shot::presentation::FirstPresentation([&] { ++settled; })});
    require(cursorReads == 1 && runtime.startWorkflowRefreshCalls == 0 && geometry.isEmpty(),
            "startup must sample invocation once and wait for native layout before mapping or "
            "selection");
    liveCursor = QPoint(50, 40);
    require(displays.startup->suppressesInput() &&
                displays.startup->phase == ScreenshotStartupContext::Phase::Preparing,
            "normal startup must reject input before first reveal");
    displays.startup->resumeLiveInput();
    require(displays.startup->phase == ScreenshotStartupContext::Phase::Preparing,
            "resuming before reveal must not release the invocation anchor");
    runtime.deliverLayout();
    require(
        runtime.queriedPoint == QPoint(17, 11) && cursorReads == 1,
        "initial selector query must use the invocation position despite later cursor movement");
    const auto immutableLayout = displays.startup->displays;
    require(immutableLayout && displays.startup->layoutGeneration == state.sessionId,
            "native geometry must be retained with the session generation");
    const QRect originalCanvas = displays.displayAt(0).canvasRect;
    auto frame = displays.displayAt(0);
    frame.image = QImage(64, 48, QImage::Format_RGB32);
    frame.image.fill(Qt::red);
    runtime.deliverResult(successfulResult(state.sessionId, frame));
    require(settled == 0 && runtime.showOverlayCalls == 0,
            "frames must wait for the invocation selection result");
    workflow.handleInitialSmartSelectionResolved(state.sessionId);
    require(settled == 1 && runtime.showOverlayCalls == 1 && displays.startup->anchored() &&
                displays.anchoredCursorPosition() == std::optional<QPoint>(QPoint(17, 11)),
            "first reveal must retain the invocation cursor context");
    require(displays.startup->displays == immutableLayout &&
                displays.displayAt(0).canvasRect == originalCanvas &&
                runtime.prepareColorPickerCalls == 1,
            "image attachment must preserve geometry and picker preparation");
    require(displays.startup->suppressesInput() && displays.startup->anchored(),
            "reveal must keep the invocation anchor until real input");
    displays.startup->resumeLiveInput();
    require(!displays.startup->anchored() && !displays.anchoredCursorPosition(),
            "the next real input must release the invocation anchor");
    workflow.cancelCapture();
    require(!displays.startup->displays && !displays.anchoredCursorPosition(),
            "cancel must release geometry and cursor state");
}

void startupMapsMixedDpiAndRejectsChangedLayouts() {
    for (const QPoint invocation : {QPoint(-1, 10), QPoint(0, 10), QPoint(400, 200)}) {
        ScreenshotCaptureState state;
        ScreenshotDisplaySession displays;
        ScreenshotGeometryMapper geometry;
        ScreenshotInteractionState interaction;
        ScreenshotSelectionModel selection;
        ScreenshotIntelligentSelectionModel intelligent;
        CaptureRuntime runtime;
        runtime.seedActiveDisplayOnPrepare = false;
        ScreenshotCaptureWorkflowContext context{state,       runtime,   geometry,    displays,
                                                 interaction, selection, intelligent, {}};
        context.cursorPosition = [=] { return invocation; };
        ScreenshotCaptureWorkflow workflow(context);
        workflow.startCapture({});
        CapturedDisplayModel left;
        left.name = QStringLiteral("Left");
        left.stableId = QStringLiteral("left");
        left.logicalRect = QRect(-100, 0, 100, 100);
        left.physicalRect = QRect(-100, 0, 200, 200);
        left.active = true;
        CapturedDisplayModel right;
        right.name = QStringLiteral("Right");
        right.stableId = QStringLiteral("right");
        right.logicalRect = QRect(0, 0, 100, 100);
        right.physicalRect = right.logicalRect;
        right.active = true;
        right.primary = true;
        displays.clear();
        displays.appendDisplay(left);
        displays.appendDisplay(right);
        displays.startup->qtDisplays = {left, right};
        displays.startup->qtDisplaySlots = {0, 1};
        runtime.eventSink->handleLayoutReady({state.sessionId, state.sessionId, {right, left}});
        require(displays.startup->displays && !geometry.isEmpty(),
                "reordered native geometry must match saved screens");
        const QPoint expected = invocation.x() < 0    ? QPoint(98, 20)
                                : invocation.x() == 0 ? QPoint(0, 10)
                                                      : QPoint(99, 99);
        require(displays.startup->physicalPosition == expected,
                "DPI mapping, half-open edges, and gap clamping must agree");
        auto frame = left;
        frame.physicalRect.setWidth(201);
        frame.image = QImage(201, 200, QImage::Format_RGB32);
        auto other = right;
        other.image = QImage(100, 100, QImage::Format_RGB32);
        ScreenshotCaptureResult result;
        result.requestId = state.sessionId;
        result.succeeded = true;
        result.displays = {frame, other};
        runtime.deliverResult(result);
        require(!state.captureInProgress && runtime.showOverlayCalls == 0 &&
                    runtime.refreshLayoutCalls == 1,
                "changed capture geometry must cancel without revealing mismatched pixels");
    }
}

void topologyInvalidatesEveryStartupStage() {
    for (int stage = 0; stage < 3; ++stage) {
        ScreenshotCaptureState state;
        ScreenshotDisplaySession displays;
        ScreenshotGeometryMapper geometry;
        ScreenshotInteractionState interaction;
        ScreenshotSelectionModel selection;
        ScreenshotIntelligentSelectionModel intelligent;
        CaptureRuntime runtime;
        runtime.seedActiveDisplayOnPrepare = false;
        runtime.acceptSelectorHitTest = true;
        auto workflow =
            makeWorkflow(state, displays, geometry, interaction, selection, intelligent, runtime);
        workflow.startCapture({});
        const quint64 oldSession = state.sessionId;
        if (stage > 0)
            runtime.deliverLayout();
        if (stage > 1) {
            auto frame = displays.displayAt(0);
            frame.image = QImage(64, 48, QImage::Format_RGB32);
            runtime.deliverResult(successfulResult(oldSession, frame));
        }
        workflow.handleDisplayConfigurationChanged();
        runtime.eventSink->handleLayoutReady({oldSession, oldSession, {}});
        workflow.handleInitialSmartSelectionResolved(oldSession);
        require(state.sessionId != oldSession && runtime.showOverlayCalls == 0 &&
                    !displays.startup->displays,
                "topology changes must invalidate layout, pixels, and selector readiness before "
                "reveal");
        require(runtime.refreshLayoutCalls == 1,
                "invalidated startup must refresh idle layout once");
        workflow.startCapture({});
        runtime.deliverLayout();
        require(displays.startup->displays && state.sessionId != oldSession,
                "the next explicit capture must establish a new snapshot");
    }
}

void startupMatchesNativeDisplayIdentityInLogicalCoordinateSpace() {
    ScreenshotCaptureState state;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotInteractionState interaction;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    CaptureRuntime runtime;
    runtime.seedActiveDisplayOnPrepare = false;
    ScreenshotCaptureWorkflowContext context{state,       runtime,   geometry,    displays,
                                             interaction, selection, intelligent, {}};
    context.cursorPosition = [] { return QPoint(-25, 10); };
    ScreenshotCaptureWorkflow workflow(context);
    workflow.startCapture({});
    CapturedDisplayModel qt;
    qt.name = QStringLiteral("Qt display name");
    qt.nativeDisplayId = 42;
    qt.logicalRect = QRect(-100, 0, 100, 80);
    qt.physicalRect = QRect(-100, 0, 200, 160);
    qt.active = true;
    displays.clear();
    displays.appendDisplay(qt);
    displays.startup->qtDisplays = {qt};
    displays.startup->qtDisplaySlots = {0};
    auto native = qt;
    native.name = QStringLiteral("Different native display name");
    native.stableId = QStringLiteral("display:42");
    native.canvasUsesPoints = true;
    native.capturedLogicalRect = qt.logicalRect;
    native.backingScale = 2;
    runtime.eventSink->handleLayoutReady({state.sessionId, state.sessionId, {native}});
    require(displays.startup->displays && displays.startup->nativeDisplayId == 42 &&
                displays.startup->physicalPosition == QPoint(50, 20) &&
                displays.displayAt(0).canvasUsesPoints,
            "logical native geometry must match by display ID and retain backing pixels");
    auto frame = native;
    frame.nativeDisplayId = 43;
    frame.image = QImage(200, 160, QImage::Format_RGB32);
    runtime.deliverResult(successfulResult(state.sessionId, frame));
    require(!displays.startup->displays && runtime.showOverlayCalls == 0,
            "a frame from a different native display must invalidate startup");
}

void startupDisplayIdentityMatchesByNameRectOrNativeId() {
    const auto alwaysCurrent = [](const CapturedDisplayModel&) { return true; };
    const auto display = [](const char* name, const QRect& rect, quint32 id, bool points) {
        CapturedDisplayModel model;
        model.name = QString::fromUtf8(name);
        model.stableId = QString::fromUtf8(name);
        model.physicalRect = rect;
        model.logicalRect = rect;
        model.capturedLogicalRect = rect;
        model.nativeDisplayId = id;
        model.canvasUsesPoints = points;
        model.active = true;
        return model;
    };
    const CapturedDisplayModel left = display("Left", QRect(-100, 0, 200, 200), 0, false);
    const CapturedDisplayModel right = display("Right", QRect(0, 0, 100, 100), 0, false);
    const auto matched = matchStartupDisplays({left, right}, {0, 1}, {right, left}, alwaysCurrent);
    require(matched && matched->size() == 2 && (*matched)[0].slot == 1 &&
                (*matched)[0].identity.sameDeviceName(StartupDisplayIdentity::fromDisplay(right)),
            "reordered monitors must bind by device name");

    for (const QSize pixels : {QSize(2240, 1440), QSize(2560, 1600)}) {
        auto qtScaled = display("Scaled", QRect(QPoint(-2560, -1600), pixels), 0, false);
        qtScaled.logicalRect.setSize(
            QSize(qRound(pixels.width() / 1.5), qRound(pixels.height() / 1.5)));
        qtScaled.logicalToPhysicalScale = 1.5;
        auto nativeScaled = qtScaled;
        nativeScaled.logicalToPhysicalScale = 0;
        nativeScaled.logicalRect = {};
        const auto scaled = matchStartupDisplays({qtScaled}, {0}, {nativeScaled}, alwaysCurrent);
        require(scaled && scaled->first().display.logicalToPhysicalScale == 1.5,
                "native startup matching must retain Qt DPI independently of rounded extents");
        auto resolved = scaled->first().display;
        resolved.active = true;
        ScreenshotDisplaySession displays;
        displays.appendDisplay(resolved);
        ScreenshotGeometryMapper mapper;
        const QPoint logical = resolved.logicalRect.topLeft() + QPoint(1200, 800);
        const QPoint expected = resolved.physicalRect.topLeft() + QPoint(1800, 1200);
        require(mapper.physicalPositionForLogicalPoint(displays, logical) == expected,
                "startup cursor must use exact DPI before canvas geometry is normalized");
        mapper.rebuild(displays);
        require(mapper.physicalPositionForLogicalPoint(displays, logical) == expected,
                "normalizing the canvas must preserve startup cursor pixels");
    }

    CapturedDisplayModel renamed = left;
    renamed.name = QStringLiteral("Other");
    renamed.stableId = QStringLiteral("native-left");
    const auto byRect = matchStartupDisplays({left}, {0}, {renamed}, alwaysCurrent);
    require(
        byRect && byRect->size() == 1 && byRect->first().slot == 0 &&
            byRect->first().identity.samePhysicalRect(StartupDisplayIdentity::fromDisplay(left)),
        "Windows monitors with different names must bind by physical rect");

    const CapturedDisplayModel qt = display("Qt", QRect(0, 0, 200, 160), 42, false);
    CapturedDisplayModel native = display("Native", qt.physicalRect, 42, true);
    native.stableId = QStringLiteral("display:42");
    const auto byId = matchStartupDisplays({qt}, {3}, {native}, alwaysCurrent);
    require(byId && byId->size() == 1 && byId->first().slot == 3 &&
                byId->first().display.geometryResolved && byId->first().identity.usesNativeId,
            "logical displays must bind by native display id");

    CapturedDisplayModel wrongId = native;
    wrongId.nativeDisplayId = 43;
    wrongId.stableId = QStringLiteral("display:43");
    require(!matchStartupDisplays({qt}, {3}, {wrongId}, alwaysCurrent),
            "a different native display id must not fall through to the same rect");

    CapturedDisplayModel duplicate = left;
    duplicate.stableId = QStringLiteral("duplicate");
    require(!matchStartupDisplays({left, left}, {0, 1}, {duplicate}, alwaysCurrent),
            "two Qt displays with the same device name are ambiguous");
}

void injectedLayoutRefreshDoesNotFallBackToEnumeration() {
    class Service final : public ScreenshotSelectorServicePort {
      public:
        void resetHitTestState() override {}
        void discardInitialResult() override {}
        int enumerated = 0;
        bool ready() const override {
            return false;
        }
        bool refreshInFlight() const override {
            return false;
        }
        bool startRefresh(const QVector<std::uintptr_t>&) override {
            ++enumerated;
            return true;
        }
        bool requestHitTest(const QPoint&, ScreenshotSelectorHitTestMode) override {
            return false;
        }
    } service;
    require(!service.startRefreshWithDisplays({}, {}),
            "a layout refresh with no displays must fail");
    require(service.enumerated == 0, "failed layout refresh must not enumerate monitors");
    require(service.startRefresh({}), "explicit refresh may enumerate");
    require(service.enumerated == 1, "explicit refresh must be the enumeration path");
    require(
        !service.requestHitTestOnDisplay(QPoint(1, 1), ScreenshotSelectorHitTestMode::Window, 7),
        "a hit test with a display id must not drop that id");
}

void customCaptureDoesNotWaitForSelector() {
    for (auto type : {ScreenshotRegionType::Polyline, ScreenshotRegionType::Curve,
                      ScreenshotRegionType::Freehand}) {
        ScreenshotCaptureState state;
        ScreenshotDisplaySession displays;
        ScreenshotGeometryMapper geometry;
        ScreenshotInteractionState interaction;
        ScreenshotSelectionModel selection;
        selection.setRegionType(type);
        ScreenshotIntelligentSelectionModel intelligent;
        CaptureRuntime runtime;
        runtime.seedActiveDisplayOnPrepare = true;
        runtime.acceptSelectorHitTest = true;
        auto workflow =
            makeWorkflow(state, displays, geometry, interaction, selection, intelligent, runtime);
        workflow.startCapture({});
        CapturedDisplayModel snapshot;
        snapshot.stableId = QStringLiteral("primary");
        snapshot.physicalRect = QRect(0, 0, 64, 48);
        snapshot.logicalRect = snapshot.physicalRect;
        snapshot.image = QImage(snapshot.physicalRect.size(), QImage::Format_RGB32);
        snapshot.image.fill(Qt::blue);
        runtime.deliverResult(successfulResult(state.sessionId, snapshot));
        require(runtime.showOverlayCalls == 1 && runtime.startWorkflowRefreshCalls == 0 &&
                    interaction.manualSelecting() && intelligent.currentSelection().isEmpty(),
                "custom capture reveals immediately without selector readiness or highlighting");
    }
}

void silentCaptureSuppressesAllPresentationAndRestoresVisibleMode() {
    ScreenshotCaptureState state;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotInteractionState interaction;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    CaptureRuntime runtime;
    runtime.seedActiveDisplayOnPrepare = true;
    auto workflow =
        makeWorkflow(state, displays, geometry, interaction, selection, intelligent, runtime);
    workflow.startCapture(
        {.toolbarPreparation = ScreenshotCaptureWorkflow::ToolbarPreparation::OnDemand,
         .toolbarVisibility = ScreenshotCaptureWorkflow::ToolbarVisibility::Suppressed,
         .presentation = ScreenshotCaptureWorkflow::PresentationMode::Silent});
    CapturedDisplayModel snapshot;
    snapshot.stableId = QStringLiteral("primary");
    snapshot.physicalRect = QRect(0, 0, 64, 48);
    snapshot.logicalRect = snapshot.physicalRect;
    snapshot.image = QImage(snapshot.physicalRect.size(), QImage::Format_RGB32);
    snapshot.image.fill(Qt::blue);
    runtime.deliverResult(successfulResult(state.sessionId, snapshot));
    require(
        state.presentationSuppressed && runtime.showOverlayCalls == 0 &&
            runtime.createColorPickerCalls == 0 && runtime.startWorkflowRefreshCalls == 0 &&
            runtime.prewarmToolbarSurfaceCalls == 0,
        "silent capture must acquire images without exposing overlay, picker, toolbar or selector");
    require(!geometry.isEmpty(), "silent capture retains the native display session");
    workflow.startCapture({});
    require(!state.presentationSuppressed && runtime.createColorPickerCalls == 1,
            "normal capture after a silent session restores presentation");
}

void suspendedCaptureDoesNotStartAndRestoresAfterFailedHandoff() {
    ScreenshotCaptureState state;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotInteractionState interaction;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    CaptureRuntime runtime;
    auto workflow =
        makeWorkflow(state, displays, geometry, interaction, selection, intelligent, runtime);

    workflow.setCaptureSuspended(true);
    for (const auto mode : {ScreenshotCaptureWorkflow::StartMode::Normal,
                            ScreenshotCaptureWorkflow::StartMode::ExternalDrag}) {
        workflow.startCapture({.mode = mode});
        require(workflow.captureSuspended() && !state.captureInProgress &&
                    runtime.prepareAsyncCalls == 0 && runtime.captureAllAsyncCalls == 0 &&
                    runtime.createColorPickerCalls == 0 && interaction.inactive(),
                "queued capture during handoff must leave native acquisition and UI idle");
    }

    workflow.setCaptureSuspended(false);
    workflow.startCapture({});
    require(!workflow.captureSuspended() && state.captureInProgress &&
                runtime.captureAllAsyncCalls == 1,
            "failed handoff must allow capture again");
    workflow.cancelCapture();
    state.sessionState = ScreenshotSessionState::Editing;
    interaction.setMoveTool(true, false);
    workflow.setCaptureSuspended(true);
    require(!workflow.startRecapture() && runtime.captureAllAsyncCalls == 1,
            "suspended recapture must not enter native acquisition");
    workflow.setCaptureSuspended(false);
    require(workflow.startRecapture() && runtime.captureAllAsyncCalls == 2,
            "resuming capture must also restore recapture acquisition");
}

void focusLifecycleBracketsPresentation() {
    using Focus = ScreenshotCaptureFocusDisposition;
    for (const auto disposition : {Focus::RestorePrevious, Focus::KeepCurrent}) {
        ScreenshotCaptureState state;
        ScreenshotDisplaySession displays;
        ScreenshotGeometryMapper geometry;
        ScreenshotInteractionState interaction;
        ScreenshotSelectionModel selection;
        ScreenshotIntelligentSelectionModel intelligent;
        CaptureRuntime runtime;
        int starts = 0;
        int endings = 0;
        int ended = 0;
        ScreenshotCaptureWorkflowContext context{state,       runtime,   geometry,    displays,
                                                 interaction, selection, intelligent, {}};
        context.captureStarting = [&](bool visible) {
            require(visible && runtime.createColorPickerCalls == 0 &&
                        runtime.captureAllAsyncCalls == 0,
                    "focus snapshot must precede acquisition and presentation");
            ++starts;
        };
        context.captureEnding = [&](Focus focus) {
            require(focus == disposition && runtime.releaseResourcesCalls == 0 &&
                        runtime.hideOverlayImmediatelyCalls == 0,
                    "foreground ownership must be checked before hiding any presentation");
            ++endings;
        };
        context.captureTerminated = [&](ScreenshotCaptureEndReason) {
            require(endings == 1 && ended == 0,
                    "existing termination hook must precede final focus restoration");
        };
        context.captureEnded = [&] {
            require(runtime.releaseResourcesCalls == 1 &&
                        state.sessionState == ScreenshotSessionState::IdlePrepared,
                    "focus restoration must follow toolbar and overlay teardown");
            ++ended;
        };
        ScreenshotCaptureWorkflow workflow(std::move(context));
        workflow.setCaptureSuspended(true);
        workflow.startCapture({});
        require(starts == 0, "rejected starts must not record foreground state");
        workflow.setCaptureSuspended(false);
        workflow.startCapture({});
        workflow.cancelCapture(disposition);
        require(starts == 1 && endings == 1 && ended == 1,
                "accepted capture must deliver one complete focus lifecycle");
    }
}

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    focusLifecycleBracketsPresentation();
    reentrantCancellationCannotRetireOrReplaceTheSameSessionTwice();
    exportCompletionDuringRetirementWaitsForConsumers();
    deferredCleanupBelongsToItsExport();
    shutdownDestroysResourcesWithoutPreparingAnotherCapture();
    shutdownDuringResourceTransitionsIsTerminal();
    documentResetFallbackStillReleasesOverlaysOnce();
    documentResetFailureBlocksReuseUntilRecovery();
    captureStartSoundDefaultsToDisabled();
    captureStartSoundFollowsSessionLifetime();
    suspendedCaptureDoesNotStartAndRestoresAfterFailedHandoff();
    captureCompletionReleasesHistoryBeforeExportsFinish();
    silentCaptureSuppressesAllPresentationAndRestoresVisibleMode();
    toolbarPresentationTracksSelectionDragLifetime();
    manualCustomSelectionHidesEditingToolbar();
    confirmedSelectionPreservesRegionTypeInToolbarPresentation();
    customCaptureDoesNotWaitForSelector();
    startupDisplayIdentityMatchesByNameRectOrNativeId();
    injectedLayoutRefreshDoesNotFallBackToEnumeration();
    startupMatchesNativeDisplayIdentityInLogicalCoordinateSpace();
    invocationSnapshotIsSharedUntilInput();
    startupMapsMixedDpiAndRejectsChangedLayouts();
    topologyInvalidatesEveryStartupStage();
    colorPickerFollowsCaptureSessionLifetime();
    recapturePreservesEditingStateAndRollsBackFailures();
    toolbarVisibilityIsIndependentOfInputAndPreparation();
    explicitToolCommandEnablesOnlyVisibleCaptureToolbar();
    noToolbarCaptureWaitsForUserSelection();
    normalCaptureRestoresToolbarAfterSuppressedCapture();
    nativeDisplayChangeRefreshesTheLayoutAndCancelsStartup();
    externalDragDisplayChangesInvalidatePendingCapture();
    globalDragCoordinatesStayPhysicalAcrossDifferentDisplayScales();
    externalDragBypassesSelectorAndPreparesBeforeReveal();
    initialCaptureSnapshotsScreenshotSettings();
    captureRestoresSelectionPreferencesAfterReset();
    idlePrewarmDoesNotInitializeSelector();
    endingScreenshotReprewarmsOverlaySurfaces();
    cancelConcealsOverlayBeforeClearingVisibleFrame();
    exportCancellationDefersExpensiveCleanup();
    captureOverlapsSelectorInitialization();
    synchronousCaptureFailureDoesNotRestartSelectorRefresh();
    failureCallbackCanReplaceCapture();
    restartingCaptureReleasesPreviousSelectorCache();
    captureEndResetsPresentationBeforeDeferredCleanup();
    capturePresentedRunsAfterCapturedOverlayIsShown();
    presentationCallbacksCannotContinueIntoAnotherSession();
    capturedOverlayWaitsForImageAndSelectionInEitherOrder();
    initialSelectionWaitIsBounded();
    overlayCaptureDispatchesSelectionBeforePreparingToolbar();
    overlayCaptureDoesNotShowWarmSurfaceAfterCaptureDispatch();
    backingStorePreparationRequiresValidatedVisibleCapture();
    displayChangesRefreshWithoutCancelingIdleOrActiveCapture();
    recoveryRefreshesCoalesceAndLeaveActiveCaptureAlone();
    capturedImagePlacementFollowsNormalizedCanvasGeometry();
    intelligentSelectionTargetsPreserveElementPathBehavior();
    phasedSelectionPreservesUserIntent();
    selectorRefreshOnlyBorrowsDisplayGeometry();
    phasedWorkflowOnlySignalsInitialReadinessOnce();
    captureSessionsApplyTheCurrentSmartSelectionSetting();
    return 0;
}
