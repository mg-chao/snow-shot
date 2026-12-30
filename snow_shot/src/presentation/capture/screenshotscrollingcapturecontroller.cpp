#include "snow_shot/presentation/screenshotscrollingcapturecontroller.h"
#ifdef SNOW_SHOT_CONTROLLER_LIFETIME_TESTS
#include "../../../tests/screenshot_controller_test_access.h"
#endif
#include "snow_shot/diagnostics/diagnostics.h"

#include "snow_shot/presentation/screenshotdisplaysession.h"
#include "snow_shot/presentation/screenshotgeometry.h"
#include "snow_shot/presentation/screenshotoverlaycoordinator.h"
#include "snow_shot/presentation/screenshotoverlaywindow.h"
#include "snow_shot/presentation/screenshottoolpalettehost.h"
#include "snow_shot/presentation/screenshottoolbarwindow.h"

#if defined(Q_OS_WIN) || defined(_WIN32) || defined(Q_OS_MACOS)
#include "snow_shot/platform/windowcaptureexclusion.h"
#if defined(Q_OS_WIN) || defined(_WIN32)
#include "snow_shot/platform/windows/windowchrome.h"
#include <qt_windows.h>
#endif
#endif

#include "adaptivescrollingcapturecadence.h"
#include "screenshotscrollingautoscroller.h"
#include "scrollingselectionmovement.h"
#include "scrollingstepinput.h"
#include "scrollingsnapshotrequest.h"
#include "scrollinghoverpreview.h"
#include "snow_shot/platform/screenshotnative.h"
#include "screenshotscrollingpipeline.h"
#include "screenshotscrollingdiagnostics.h"
#include <QElapsedTimer>
#include "windowcaptureexclusion.h"
#include "../pinned/screenshotpintoperfinstrumentation.h"

#include <QCoreApplication>
#include <QLoggingCategory>
#include <QMetaObject>
#include <QPointer>
#include <QRegion>
#include <QTimer>
#include <QJsonArray>

#include <algorithm>
#include <functional>
#include <memory>
#include <optional>
#include <utility>

namespace {
using snow_shot::capture_detail::logScrollingEvent;
using snow_shot::capture_detail::nativeScrollingSource;
using snow_shot::capture_detail::ScreenshotScrollingPipeline;
using snow_shot::capture_detail::ScrollingPipelineFrame;
using snow_shot::capture_detail::scrollingRect;
using snow_shot::capture_detail::ScrollingSourceFactory;
using AdaptiveScrollCadence = snow_shot::capture_detail::AdaptiveScrollingCaptureCadence;
QRect logicalSelectionRect(const ScreenshotGeometryMapper& geometry,
                           const CapturedDisplayModel& display, const QRect& canvasSelection) {
    const ScreenshotHalfOpenRect selection = ScreenshotHalfOpenRect::fromRect(canvasSelection);
    const QPointF topLeft = geometry.logicalPositionForCanvasPoint(display, selection.topLeft());
    const QPointF bottomRight =
        geometry.logicalPositionForCanvasPoint(display, selection.bottomRight());
    return ScreenshotHalfOpenRect::fromEdges(topLeft.x(), topLeft.y(), bottomRight.x(),
                                             bottomRight.y())
        .toAlignedQRect();
}
} // namespace

struct ScreenshotScrollingCaptureController::Impl {
    Impl(ScreenshotScrollingCaptureController& ownerValue,
         ScreenshotScrollingCaptureControllerContext contextValue)
        : owner(ownerValue), context(contextValue),
          hoverPreview({
              [this](std::function<void()> acknowledged) {
                  hoverPaused = true;
                  updatePausedState(std::move(acknowledged));
              },
              [this](const QRect& rect, std::function<void(QImage)> completed) {
                  if (!active || !pipeline || rect.size() != viewportPixelSize)
                      return false;
                  const bool horizontal = mode == ScreenshotScrollingRecognitionMode::Horizontal;
                  if ((horizontal ? rect.y() : rect.x()) != 0)
                      return false;
                  const int start = horizontal ? rect.x() : rect.y();
                  const int extent = horizontal ? rect.width() : rect.height();
                  return pipeline->requestViewportPreview(start, start + extent, &owner,
                                                          std::move(completed));
              },
              [this](const QImage& image, const QRect& rect, std::optional<int> draggedBoundary) {
                  context.overlayCoordinator.setScrollingResultPreview(
                      context.displaySession, image, QRectF(canvasSelection),
                      ScreenshotScrollingCropGuides::forPreview(mode, rect, latestOutputSize,
                                                                trimRange, draggedBoundary));
                  hoverPreviewVisible = true;
              },
              [this] { clearHoverPresentation(); },
              [this] {
                  hoverPaused = false;
                  updatePausedState();
              },
          }) {
        previewWatchdog.setSingleShot(true);
        QObject::connect(&previewWatchdog, &QTimer::timeout, &owner, [this] {
            if (active && !exportPaused && !movement.active() && !sourceReady) {
                logScrollingEvent(
                    "scrolling.preview_timeout", generation,
                    {{QStringLiteral("duration_ms"), previewClock.elapsed()},
                     {QStringLiteral("stage"), latestOutputSize.isEmpty()
                                                   ? QStringLiteral("waiting_for_first_preview")
                                                   : QStringLiteral("waiting_for_resumed_source")}},
                    QtWarningMsg);
                logPreparation();
            }
        });
    }

    void logPreparation() const {
#if defined(Q_OS_WIN) || defined(_WIN32)
        const QPoint center = canvasSelection.translated(context.geometry.canvasOrigin()).center();
        const HWND target = WindowFromPoint(POINT{center.x(), center.y()});
        DWORD targetProcess = 0;
        GetWindowThreadProcessId(target, &targetProcess);
        DWORD foregroundProcess = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &foregroundProcess);
        logScrollingEvent(
            "scrolling.input_target", generation,
            {{QStringLiteral("target_found"), target != nullptr},
             {QStringLiteral("target_is_self"), targetProcess == GetCurrentProcessId()},
             {QStringLiteral("foreground_is_self"), foregroundProcess == GetCurrentProcessId()}});
#endif
        context.displaySession.forEachActiveOverlay(
            [this](qsizetype index, const CapturedDisplayModel&, ScreenshotOverlayWindow* overlay) {
                if (overlay == nullptr)
                    return;
                auto fields = overlay->scrollingDiagnostics();
                fields.insert(QStringLiteral("display_index"), static_cast<qint64>(index));
                logScrollingEvent("scrolling.input_state", generation, fields);
            });
    }

    void watchPreview() {
        sourceReady = false;
        previewClock.start();
        previewWatchdog.start(5000);
    }

    struct StartLayout {
        ScreenshotOverlayWindow* overlay;
        ScreenshotSelectionRenderSpec renderSpec;
        QRect localSelection;
    };

    std::optional<StartLayout> startLayout(QRect selection) const {
        if (selection.isEmpty())
            return std::nullopt;
        const CapturedDisplayModel* anchorDisplay = context.geometry.displayForCanvasPoint(
            context.displaySession, ScreenshotHalfOpenRect::fromRect(selection).center());
        if (anchorDisplay == nullptr) {
            anchorDisplay =
                context.geometry.displayForCanvasRect(context.displaySession, QRectF(selection));
        }
        ScreenshotOverlayWindow* anchorOverlay =
            context.displaySession.overlayForDisplay(anchorDisplay);
        if (!anchorDisplay || !anchorOverlay)
            return std::nullopt;
        auto renderSpec = screenshotSelectionRenderSpec(context.displaySession, selection);
        if (!renderSpec.isValid())
            return std::nullopt;
        return StartLayout{anchorOverlay, std::move(renderSpec),
                           logicalSelectionRect(context.geometry, *anchorDisplay, selection)
                               .translated(-anchorOverlay->captureGeometry().topLeft())};
    }

    bool initialUiOverlapsSelection(QRect selection,
                                    ScreenshotScrollingRecognitionMode axis) const {
        if (context.presentationSuppressed())
            return false;
        const auto layout = startLayout(selection);
        if (!layout)
            return false;

        QRegion toolbarPanels;
        if (const auto* toolbar = context.overlayCoordinator.toolbar();
            toolbar && toolbar->isVisible()) {
            if (const auto* host = toolbar->paletteHost())
                toolbarPanels = host->surfaceHostRegion().translated(host->mapToGlobal(QPoint()));
        }
        const QRectF thumbnail =
            layout->overlay->isVisible()
                ? QRectF(layout->overlay->initialScrollingThumbnailGeometry(
                      layout->localSelection, axis, layout->renderSpec.pixelSize))
                : QRectF();
        bool overlaps = false;
        context.displaySession.forEachActiveDisplay([&](qsizetype,
                                                        const CapturedDisplayModel& display) {
            if (overlaps)
                return;
            const auto part =
                QRectF(selection).intersected(ScreenshotGeometryMapper::displayCanvasRect(display));
            if (part.isEmpty())
                return;
            const QRectF logical(
                context.geometry.logicalPositionForCanvasPoint(display, part.topLeft()),
                context.geometry.logicalPositionForCanvasPoint(display, part.bottomRight()));
            overlaps = logical.intersects(thumbnail) ||
                       std::any_of(toolbarPanels.begin(), toolbarPanels.end(),
                                   [&logical](const QRect& panel) {
                                       return logical.intersects(QRectF(panel));
                                   });
        });
        return overlaps;
    }

    bool start(QRect selection, ScreenshotScrollingRecognitionMode requestedMode,
               bool presentationJustHidden) {
        const auto layout = startLayout(selection);
        if (!layout) {
            logScrollingEvent("scrolling.start_rejected", generation,
                              {{QStringLiteral("reason"),
                                selection.isEmpty() ? QStringLiteral("empty_selection")
                                                    : QStringLiteral("invalid_capture_layout")}},
                              QtWarningMsg);
            return false;
        }

        if (active)
            stop(false);
        if (!context.presentationSuppressed())
            layout->overlay->beginScrollingThumbnail(layout->localSelection, requestedMode,
                                                     layout->renderSpec.pixelSize, cropMapper());

        viewportPixelSize = layout->renderSpec.pixelSize;
        sourceScale = layout->renderSpec.scale;
        canvasSelection = selection;
        restoreOriginalColors = context.restoreOriginalScreenColors();
        mode = requestedMode;
        thumbnailHost = layout->overlay;
        hoverConnection = QObject::connect(
            thumbnailHost, &ScreenshotOverlayWindow::scrollingThumbnailHoverChanged, &owner,
            [this](const QRect& rect, std::optional<int> draggedBoundary) {
                hoverPreview.setHoverRect(rect, draggedBoundary);
            });
        trimConnection = QObject::connect(
            thumbnailHost, &ScreenshotOverlayWindow::scrollingThumbnailTrimBoundaryMoved, &owner,
            [this](ScreenshotScrollingTrimEdge edge, int position) {
                setTrimRange(trimRange.withBoundary(edge, position, sourceExtent()));
            });
        active = true;
        ++generation;
        snow_shot::diagnostics::logEvent(
            QStringLiteral("snow_shot.scrolling"), QStringLiteral("scrolling.started"),
            {{QStringLiteral("operation"), QString::number(generation)}});
        logScrollingEvent("scrolling.preparing", generation,
                          {{QStringLiteral("selection"), scrollingRect(selection)},
                           {QStringLiteral("physical_selection"),
                            scrollingRect(selection.translated(context.geometry.canvasOrigin()))},
                           {QStringLiteral("mode"), static_cast<int>(mode)},
                           {QStringLiteral("restore_colors"), restoreOriginalColors}});
        context.overlayCoordinator.setScrollingCaptureMode(context.displaySession, canvasSelection);

        logPreparation();
        logScrollingEvent("scrolling.prepared", generation);
        const QRect requestPhysicalSelection =
            canvasSelection.translated(context.geometry.canvasOrigin());
        autoScroller.start(requestPhysicalSelection, mode);
        autoScroller.setPaused(true);
        presentationFlushPending |= presentationJustHidden;
        startWorkerWhenReady();
        refreshHoverEligibility();
        emit owner.stateChanged();
        return true;
    }

    bool switchMode(ScreenshotScrollingRecognitionMode requestedMode) {
        if (!active || mode == requestedMode || canvasSelection.isEmpty() ||
            thumbnailHost == nullptr) {
            return false;
        }

        // A direction change invalidates the axis-specific capture and stitch state, but the
        // selection, overlay presentation, and window exclusion must remain active. Advancing
        // the generation drops work from the previous axis without briefly restoring the canvas.
        clearSelectionMove();
        hoverPreview.reset();
        mode = requestedMode;
        ++generation;
        logScrollingEvent("scrolling.mode_changed", generation,
                          {{QStringLiteral("mode"), static_cast<int>(mode)}});
        autoScroller.setMode(mode);
        if (pipeline)
            pipeline->reset(generation);
        resetResult();
        resetThumbnail();
        beginPipelineAfterPresentationClear();
        refreshHoverEligibility();
        emit owner.stateChanged();
        return true;
    }

    bool restart() {
        if (!active)
            return false;

        ++generation;
        // Retire delivery and native sharing together. Keep the viewport and its pause
        // reasons alive while the worker drains a previously accepted export.
        shutdownWorker();
        hoverPreview.reset();
        resetResult();
        resetThumbnail();
        presentationFlushPending = true;
        startWorkerWhenReady();
        refreshHoverEligibility();
        emit owner.stateChanged();
        return true;
    }

    ScreenshotScrollingCropMapper cropMapper() const {
        if (!context.preciseScrollingCrop())
            return {};
        return [&geometry = context.geometry,
                &displays = context.displaySession](const QPointF& from, const QPointF& to) {
            return geometry.physicalDeltaForLogicalSegment(displays, from, to);
        };
    }

    void resetThumbnail() {
        if (!thumbnailHost || context.presentationSuppressed())
            return;
        if (const auto* display =
                context.geometry.displayForOverlay(context.displaySession, thumbnailHost)) {
            thumbnailHost->beginScrollingThumbnail(
                logicalSelectionRect(context.geometry, *display, canvasSelection)
                    .translated(-thumbnailHost->captureGeometry().topLeft()),
                mode, viewportPixelSize, cropMapper());
        }
    }

    void resetResult() {
        previewWatchdog.stop();
        sourceReady = false;
        autoScroller.setPaused(true);
        ++pauseTransition;
        capturePaused = false;
        pipelineInitialized = false;
        if (!latestOutputSize.isEmpty())
            ++contentRevision;
        latestOutputSize = {};
        trimRange = {};
        cachedSnapshot = {};
        cachedSnapshotTop = -1;
        cachedSnapshotBottom = -1;
        cachedSnapshotGeneration = 0;
        snapshotRequest.cancel();
    }

    void stop(bool restoreScreenshotPresentation) {
        autoScrollEnabled = false;
        const bool wasActive = active;
        if (wasActive) {
            snow_shot::diagnostics::logEvent(
                QStringLiteral("snow_shot.scrolling"), QStringLiteral("scrolling.stopped"),
                {{QStringLiteral("operation"), QString::number(generation)},
                 {QStringLiteral("preview_received"), !latestOutputSize.isEmpty()},
                 {QStringLiteral("duration_ms"),
                  previewClock.isValid() ? previewClock.elapsed() : 0},
                 {QStringLiteral("width"), latestOutputSize.width()},
                 {QStringLiteral("height"), latestOutputSize.height()},
                 {QStringLiteral("restore_presentation"), restoreScreenshotPresentation}});
        }
        active = false;
        QObject::disconnect(hoverConnection);
        QObject::disconnect(trimConnection);
        hoverPreview.reset();
        clearHoverPresentation();
        clearSelectionMove();
        exportPaused = false;
        imageEditingPaused = false;
        ++generation;
        resetResult();
        autoScroller.stop();
        canvasSelection = {};

        if (wasActive) {
            context.overlayCoordinator.setScrollingCaptureMode(context.displaySession,
                                                               std::nullopt);
            if (restoreScreenshotPresentation) {
                context.overlayCoordinator.applyDisplayModels(context.displaySession);
            }
        } else if (thumbnailHost != nullptr) {
            thumbnailHost->clearScrollingThumbnail();
        }
        thumbnailHost = nullptr;

        // Retire the session after invalidating UI delivery. Native shutdown and accepted
        // exports drain asynchronously; their window exclusion leases survive until then.
        shutdownWorker();
        emit owner.stateChanged();
    }

    void detachPendingResultRequest() {
        snapshotRequest.detach();
    }

    void excludeScrollingWindowsFromCapture(ScreenshotOverlayWindow* overlay) {
#if defined(Q_OS_WIN) || defined(_WIN32) || defined(Q_OS_MACOS)
        if (!snow_shot::platform::supportsWindowCaptureExclusion() ||
            context.captureUiInScrollingScreenshot() ||
            QCoreApplication::arguments().contains(QStringLiteral("--e2e-allow-overlay-capture")))
            return;
        captureExclusion = std::make_shared<snow_shot::presentation::WindowCaptureExclusion>(
            [operation = generation](QWidget* window, bool excluded) {
#if defined(Q_OS_WIN) || defined(_WIN32)
                SetLastError(ERROR_SUCCESS);
                const bool succeeded =
                    snow_shot::platform::setWindowExcludedFromCapture(window, excluded);
                const DWORD error = succeeded ? ERROR_SUCCESS : GetLastError();
#else
                const bool succeeded =
                    snow_shot::platform::setWindowExcludedFromCapture(window, excluded);
                const qint64 error = 0;
#endif
                logScrollingEvent(
                    "scrolling.window_exclusion", operation,
                    {{QStringLiteral("status"), excluded},
                     {QStringLiteral("outcome"),
                      succeeded ? QStringLiteral("succeeded") : QStringLiteral("failed")},
                     {QStringLiteral("code"), static_cast<qint64>(error)}},
                    succeeded ? QtInfoMsg : QtWarningMsg);
                return succeeded;
            });
        captureExclusion->exclude(overlay);
        captureExclusion->exclude(overlay->scrollingThumbnailWindow());
        captureExclusion->exclude(context.overlayCoordinator.toolbar());
        exclusionWindowIds = captureExclusion->windowIds(snow_shot::platform::captureWindowId);
#else
        Q_UNUSED(overlay);
#endif
    }

    void ensureWorker() {
        if (pipeline)
            return;
        pipeline = std::make_unique<ScreenshotScrollingPipeline>(
            [this](ScrollingPipelineFrame frame) { handleFrame(std::move(frame)); },
            [this](quint64 value, snow_shot::CaptureFailure error) {
                handleCaptureError(value, std::move(error));
            },
            nullptr, context.maxOutputPixels);
    }

    void startWorkerWhenReady() {
        if (!active || !thumbnailHost || pipeline || retiringWorkers > 0)
            return;
        ensureWorker();
        excludeScrollingWindowsFromCapture(thumbnailHost);
        beginPipelineAfterPresentationClear();
    }

    void shutdownWorker() {
        auto exclusion = std::exchange(captureExclusion, {});
        exclusionWindowIds.clear();
        if (pipeline) {
            ++retiringWorkers;
            const QPointer<ScreenshotScrollingCaptureController> receiver(&owner);
            pipeline->shutdown(QCoreApplication::instance(),
                               [receiver, exclusion = std::move(exclusion)] {
                                   if (exclusion)
                                       exclusion->restore();
                                   if (receiver) {
                                       auto& state = *receiver->m_impl;
                                       --state.retiringWorkers;
                                       state.startWorkerWhenReady();
                                   }
                               });
        } else if (exclusion) {
            exclusion->restore();
        }
        pipeline.reset();
    }

    void handleCaptureError(quint64 value, snow_shot::CaptureFailure error) {
        if (!active || exportPaused || value != generation)
            return;
        previewWatchdog.stop();
        logScrollingEvent("scrolling.failed", generation,
                          {{QStringLiteral("stage"), QStringLiteral("capture_or_stitch")},
                           {QStringLiteral("preview_received"), !latestOutputSize.isEmpty()}},
                          QtWarningMsg);
        if (!error.silent())
            qWarning("Scrolling capture stream failed: %s", qUtf8Printable(error.detail));
        sourceReady = false;
        autoScroller.setPaused(true);
        ++generation;
        snapshotRequest.cancel();
        pipeline->reset(generation);
        // Leave the pipeline's error callback before retiring it. Native cleanup retains
        // sharing policies until the source has stopped, including failed starts.
        QMetaObject::invokeMethod(
            &owner,
            [this, failedGeneration = generation, error = std::move(error)] {
                if (active && generation == failedGeneration) {
                    stop(true);
                    if (context.captureFailed)
                        context.captureFailed(error);
                }
            },
            Qt::QueuedConnection);
    }

    void handleFrame(ScrollingPipelineFrame result) {
        if (!active || result.generation != generation)
            return;
        if (result.fatalError) {
            handleCaptureError(result.generation,
                               {QStringLiteral("scrolling stitching failed"), result.failureKind});
            return;
        }
        const bool changed = result.preview && result.preview->patch;
        if (result.preview)
            applyPreview(*result.preview);

        // A covered or duplicate observation can confirm the replacement
        // source without changing the stitched image or its cached export.
        const bool becameReady = !sourceReady && result.confirmsCurrentSource &&
                                 !shouldPauseCapture() && !trimmedSize().isEmpty();
        if (becameReady) {
            sourceReady = true;
            previewWatchdog.stop();
            autoScroller.setPaused(false);
        }
        if (changed || becameReady) {
            refreshHoverEligibility();
            emit owner.stateChanged();
        }
    }

    void applyPreview(const ScreenshotScrollingPreviewUpdate& preview) {
        const bool firstPreview = latestOutputSize.isEmpty();
        if (preview.patch) {
            ++contentRevision;
            trimRange = trimRange.afterStitch(mode, latestOutputSize, preview,
                                              hoverPreview.draggedBoundary());
            latestOutputSize = preview.sourceSize;
            hoverPreview.sourceChanged();
        }
        if (thumbnailHost && !context.presentationSuppressed())
            thumbnailHost->updateScrollingThumbnail(preview, trimRange);
        if (!preview.patch)
            return;

        if (firstPreview) {
            auto fields = thumbnailHost ? thumbnailHost->scrollingDiagnostics() : QJsonObject{};
            fields.insert(QStringLiteral("duration_ms"), previewClock.elapsed());
            fields.insert(QStringLiteral("width"), preview.sourceSize.width());
            fields.insert(QStringLiteral("height"), preview.sourceSize.height());
            logScrollingEvent("scrolling.first_preview", generation, fields);
        }
        cachedSnapshot = {};
        cachedSnapshotTop = -1;
        cachedSnapshotBottom = -1;
        cachedSnapshotGeneration = 0;
    }

    int sourceExtent() const {
        return mode == ScreenshotScrollingRecognitionMode::Horizontal ? latestOutputSize.width()
                                                                      : latestOutputSize.height();
    }

    bool setTrimRange(ScreenshotScrollingTrimRange trim) {
        if (!active || exportPaused || !trim.isValid() || trim.bottom > sourceExtent())
            return false;
        if (trim == trimRange)
            return true;

        trimRange = trim;
        ++contentRevision;
        if (thumbnailHost)
            thumbnailHost->setScrollingTrimRange(trimRange);
        hoverPreview.refreshPresentation();
        emit owner.stateChanged();
        return true;
    }

    QSize trimmedSize() const {
        if (!active || thumbnailHost == nullptr || latestOutputSize.isEmpty() ||
            !trimRange.isValid()) {
            return {};
        }
        const int extent = trimRange.bottom - trimRange.top;
        return mode == ScreenshotScrollingRecognitionMode::Horizontal
                   ? QSize(extent, latestOutputSize.height())
                   : QSize(latestOutputSize.width(), extent);
    }

    bool requestTrimmedSnapshot(
        ScreenshotScrollingCaptureController::SnapshotResultCallback callback,
        ScreenshotScrollingCaptureController::SnapshotCancellationCallback cancelled) {
        if (!active || pipeline == nullptr || thumbnailHost == nullptr ||
            latestOutputSize.isEmpty() || !callback || snapshotRequest.pending()) {
            return false;
        }
        const ScreenshotScrollingTrimRange trim = trimRange;
        if (!trim.isValid()) {
            return false;
        }
        const quint64 requestGeneration = generation;
        const QPointer<ScreenshotScrollingCaptureController> receiver(&owner);
        auto completion = snapshotRequest.begin(
            [receiver, requestGeneration, trim,
             callback = std::move(callback)](ScreenshotScrollingSnapshot result) mutable {
                if (receiver.isNull() || receiver->m_impl == nullptr)
                    return;
                auto& impl = *receiver->m_impl;
                if (result.isValid() && impl.active && impl.generation == requestGeneration) {
                    impl.cachedSnapshot = result;
                    impl.cachedSnapshotTop = trim.top;
                    impl.cachedSnapshotBottom = trim.bottom;
                    impl.cachedSnapshotGeneration = requestGeneration;
                }
                callback(std::move(result));
            },
            std::move(cancelled));
        if (cachedSnapshot.isValid() && cachedSnapshotGeneration == generation &&
            cachedSnapshotTop == trim.top && cachedSnapshotBottom == trim.bottom) {
            SNOW_SHOT_PIN_PERF_COUNTER("scrolling.snapshot_cache_hit", 1);
            QTimer::singleShot(
                0, &owner, [cached = cachedSnapshot, completion = std::move(completion)]() mutable {
                    completion(std::move(cached));
                });
            return true;
        }
        const bool invoked =
            pipeline->requestSnapshot(trim.top, trim.bottom, &owner, std::move(completion));
        if (!invoked)
            snapshotRequest.cancel();
        return invoked;
    }

    bool beginSelectionMove(ScreenshotScrollingRecognitionMode axis, QPointF pointer,
                            bool showHint) {
        if (!active || exportPaused || !movement.begin(axis, mode, canvasSelection, pointer))
            return false;
        refreshHoverEligibility();
        if (showHint && !context.presentationSuppressed()) {
            const auto show = [this] {
                if (!movement.active())
                    return;
                moveHintVisible = true;
                context.overlayCoordinator.setScrollingSelectionMoveHint(context.displaySession,
                                                                         canvasSelection);
            };
            // A live source can still be draining its last frame on the capture thread.
            if (pipeline && pipelineInitialized)
                updatePausedState(show);
            else
                show();
        } else {
            updatePausedState();
        }
        return true;
    }

    bool updateSelectionMove(QPointF pointer) {
        if (!active || !movement.active())
            return false;
        const QRect moved =
            movement.update(pointer, context.geometry.canvasBounds().toAlignedRect());
        if (moved == canvasSelection)
            return false;
        canvasSelection = moved;
        if (moveHintVisible)
            context.overlayCoordinator.setScrollingSelectionMoveHint(context.displaySession, moved);
        autoScroller.setSelection(canvasSelection.translated(context.geometry.canvasOrigin()));
        if (thumbnailHost) {
            if (const auto* display =
                    context.geometry.displayForOverlay(context.displaySession, thumbnailHost)) {
                thumbnailHost->reanchorScrollingThumbnail(
                    logicalSelectionRect(context.geometry, *display, canvasSelection)
                        .translated(-thumbnailHost->captureGeometry().topLeft()));
            }
        }
        emit owner.viewportMoved();
        return true;
    }

    void refreshToolbarExclusion() {
#if defined(Q_OS_WIN) || defined(_WIN32) || defined(Q_OS_MACOS)
        if (!captureExclusion)
            return;
        auto* toolbar = context.overlayCoordinator.toolbar();
        const bool excluded = captureExclusion->exclude(toolbar, true);
        exclusionWindowIds = captureExclusion->windowIds([toolbar, excluded](QWidget* widget) {
            return widget == toolbar && !excluded ? std::nullopt
                                                  : snow_shot::platform::captureWindowId(widget);
        });
        presentationFlushPending = true;
#endif
    }

    void clearSelectionMove() {
        movement.end();
        if (std::exchange(moveHintVisible, false)) {
            context.overlayCoordinator.setScrollingSelectionMoveHint(context.displaySession, {});
            presentationFlushPending = true;
        }
    }

    void endSelectionMove() {
        if (!movement.active())
            return;
        clearSelectionMove();
        if (active) {
            refreshHoverEligibility();
            updatePausedState();
        }
    }

    void setExportPaused(bool paused) {
        if (!active || exportPaused == paused)
            return;
        exportPaused = paused;
        refreshHoverEligibility();
        logScrollingEvent("scrolling.export_pause", generation,
                          {{QStringLiteral("status"), paused}});
        updatePausedState();
    }

    bool exportCapturePaused() const {
        return exportPaused || imageEditingPaused;
    }

    bool shouldPauseCapture() const {
        return exportCapturePaused() || movement.active() || hoverPaused;
    }

    QString scrollBlockReason() const {
        if (trimmedSize().isEmpty())
            return QStringLiteral("scrolling_not_ready");
        if (autoScrollEnabled || shouldPauseCapture())
            return QStringLiteral("busy");
        return sourceReady ? QString{} : QStringLiteral("scrolling_not_ready");
    }

    void refreshHoverEligibility() {
        hoverPreview.setEnabled(active && !exportCapturePaused() && !movement.active() &&
                                    !latestOutputSize.isEmpty() &&
                                    !context.presentationSuppressed(),
                                !autoScrollEnabled);
    }

    void clearHoverPresentation() {
        if (!hoverPreviewVisible)
            return;
        context.overlayCoordinator.clearScrollingResultPreview(context.displaySession);
        hoverPreviewVisible = false;
        presentationFlushPending = true;
    }

    void afterPresentationClear(std::function<void()> action, std::function<bool()> valid,
                                int attempt = 0) {
        if (!valid())
            return;
#if defined(Q_OS_WIN) || defined(_WIN32)
        if (presentationFlushPending && !snow_shot::platform::windows::flushWindowComposition()) {
            if (attempt == 0)
                qWarning("Waiting for the scrolling capture presentation to clear");
            // Keep the stitched result and source stopped until native presentation catches up.
            // Back off without blocking input; a new hover or session cancels this continuation.
            QTimer::singleShot(
                std::min(1000, 50 * (1 << std::min(attempt, 5))), &owner,
                [this, action = std::move(action), valid = std::move(valid), attempt]() mutable {
                    afterPresentationClear(std::move(action), std::move(valid), attempt + 1);
                });
            return;
        }
#else
        Q_UNUSED(attempt);
#endif
        presentationFlushPending = false;
        action();
    }

    void beginPipelineAfterPresentationClear() {
        if (!active || !pipeline || pipelineInitialized || shouldPauseCapture())
            return;
        autoScroller.setPaused(true);
        afterPresentationClear(
            [this] {
                watchPreview();
                pipeline->begin(generation, viewportPixelSize, mode, sourceFactory(),
                                cadenceConfig);
                pipelineInitialized = true;
                capturePaused = false;
            },
            [this, session = generation] {
                return active && generation == session && !pipelineInitialized &&
                       !shouldPauseCapture();
            });
    }

    void updatePausedState(std::function<void()> acknowledged = {}) {
        if (!active || !pipeline)
            return;
        if (!pipelineInitialized) {
            beginPipelineAfterPresentationClear();
            return;
        }
        const bool paused = shouldPauseCapture();
        if (paused == capturePaused && !acknowledged)
            return;
        capturePaused = paused;
        const quint64 transition = ++pauseTransition;
        sourceReady = false;
        previewWatchdog.stop();
        autoScroller.setPaused(true);
        if (paused) {
            pipeline->pause(generation, std::move(acknowledged));
        } else {
            QTimer::singleShot(0, &owner, [this, transition, session = generation] {
                afterPresentationClear(
                    [this] {
                        watchPreview();
                        pipeline->resume(generation, viewportPixelSize, sourceFactory(),
                                         cadenceConfig);
                    },
                    [this, transition, session] {
                        return active && generation == session && pauseTransition == transition &&
                               !shouldPauseCapture();
                    });
            });
        }
    }

    ScrollingSourceFactory sourceFactory() const {
        const QRect selection = canvasSelection.translated(context.geometry.canvasOrigin());
#ifdef SNOW_SHOT_CONTROLLER_LIFETIME_TESTS
        if (testSource) {
            return
                [open = testSource, selection]() -> snow_shot::capture_detail::ScrollingSourceOpen {
                    return open(selection);
                };
        }
#endif
        return nativeScrollingSource(selection, restoreOriginalColors, exclusionWindowIds,
                                     generation);
    }

    snow_shot::capture_detail::ScrollingSelectionMovement movement;
    bool moveHintVisible = false;
    ScreenshotScrollingCaptureController& owner;
    snow_shot::capture_detail::ScreenshotScrollingAutoScroller autoScroller{
        [this](const QRect& selection, const QPoint& delta) {
            if (!snow_shot::platform::screenshotScrollPermission()) {
                autoScroller.setEnabled(false);
                return;
            }
            const auto result = snow_shot::platform::sendScreenshotScroll(selection, delta);
#ifdef Q_OS_MACOS
            if (result.status != snow_shot::platform::ScrollInputResult::Status::Posted) {
                handleCaptureError(generation, QStringLiteral("automatic scroll dispatch failed"));
            }
#endif
            const int status = static_cast<int>(result.status);
            if (status != lastScrollStatus || result.error != lastScrollError) {
                lastScrollStatus = status;
                lastScrollError = result.error;
                logScrollingEvent("scrolling.wheel_dispatch", generation,
                                  {{QStringLiteral("status"), status},
                                   {QStringLiteral("code"), static_cast<qint64>(result.error)}},
                                  result.status ==
                                          snow_shot::platform::ScrollInputResult::Status::Posted
                                      ? QtInfoMsg
                                      : QtWarningMsg);
            }
        }};
    int lastScrollStatus = -1;
    quint32 lastScrollError = 0;
    QTimer previewWatchdog;
    QElapsedTimer previewClock;
    bool sourceReady = false;
    bool exportPaused = false;
    bool imageEditingPaused = false;
    bool autoScrollEnabled = false;
    bool hoverPaused = false;
    bool capturePaused = false;
    bool pipelineInitialized = false;
    bool hoverPreviewVisible = false;
    bool presentationFlushPending = false;
    quint64 pauseTransition = 0;
    QMetaObject::Connection hoverConnection;
    QMetaObject::Connection trimConnection;
    ScreenshotScrollingTrimRange trimRange;
    quint64 contentRevision = 0;
    ScreenshotScrollingCaptureControllerContext context;
    AdaptiveScrollCadence::Config cadenceConfig;
    bool restoreOriginalColors = false;
    std::unique_ptr<ScreenshotScrollingPipeline> pipeline;
    QPointer<ScreenshotOverlayWindow> thumbnailHost;
    QVector<std::uint32_t> exclusionWindowIds;
    std::shared_ptr<snow_shot::presentation::WindowCaptureExclusion> captureExclusion;
    int retiringWorkers = 0;
    QSize latestOutputSize;
    ScreenshotScrollingSnapshot cachedSnapshot;
    int cachedSnapshotTop = -1;
    int cachedSnapshotBottom = -1;
    quint64 cachedSnapshotGeneration = 0;
    snow_shot::capture_detail::ScrollingSnapshotRequest snapshotRequest;
    QRect canvasSelection;
    QSize viewportPixelSize;
    qreal sourceScale = 1.;
    quint64 generation = 0;
    bool active = false;
    ScreenshotScrollingRecognitionMode mode = ScreenshotScrollingRecognitionMode::Vertical;
    snow_shot::capture_detail::ScrollingHoverPreview hoverPreview;
#ifdef SNOW_SHOT_CONTROLLER_LIFETIME_TESTS
    ScreenshotControllerTestAccess::ScrollingSource testSource;
#endif
};

ScreenshotScrollingCaptureController::ScreenshotScrollingCaptureController(
    ScreenshotScrollingCaptureControllerContext context, QObject* parent)
    : QObject(parent), m_impl(std::make_unique<Impl>(*this, context)) {}

ScreenshotScrollingCaptureController::~ScreenshotScrollingCaptureController() {
    // stop() publishes stateChanged; observers can query this controller while it retires.
    m_impl->stop(false);
}

#ifdef SNOW_SHOT_CONTROLLER_LIFETIME_TESTS
void ScreenshotControllerTestAccess::prepareScrollingSnapshot(
    ScreenshotScrollingCaptureController& controller, ScreenshotScrollingSnapshot snapshot,
    QRect selection, ScreenshotOverlayWindow* overlay, ScreenshotScrollingRecognitionMode mode) {
    auto& state = *controller.m_impl;
    state.ensureWorker();
    state.active = true;
    state.mode = mode;
    state.canvasSelection = selection;
    state.thumbnailHost = overlay;
    state.latestOutputSize = snapshot.pixelSize();
    state.trimRange = {0, state.sourceExtent()};
    state.cachedSnapshot = std::move(snapshot);
    state.cachedSnapshotTop = state.trimRange.top;
    state.cachedSnapshotBottom = state.trimRange.bottom;
    state.cachedSnapshotGeneration = state.generation;
    emit controller.stateChanged();
}

void ScreenshotControllerTestAccess::setScrollingSource(
    ScreenshotScrollingCaptureController& controller, ScrollingSource source) {
    controller.m_impl->testSource = std::move(source);
}

bool ScreenshotControllerTestAccess::scrollingCapturePausedForExport(
    const ScreenshotScrollingCaptureController& controller) {
    return controller.m_impl->exportCapturePaused();
}
#endif

bool ScreenshotScrollingCaptureController::start(const QRect& canvasSelection,
                                                 ScreenshotScrollingRecognitionMode mode,
                                                 bool presentationJustHidden) {
    return m_impl->start(canvasSelection, mode, presentationJustHidden);
}

bool ScreenshotScrollingCaptureController::restart() {
    return m_impl->restart();
}

bool ScreenshotScrollingCaptureController::initialUiOverlapsSelection(
    const QRect& canvasSelection, ScreenshotScrollingRecognitionMode mode) const {
    return m_impl->initialUiOverlapsSelection(canvasSelection, mode);
}

bool ScreenshotScrollingCaptureController::setRecognitionMode(
    ScreenshotScrollingRecognitionMode mode) {
    if (m_impl->mode == mode) {
        return false;
    }
    if (!m_impl->active) {
        m_impl->mode = mode;
        return true;
    }
    return m_impl->switchMode(mode);
}

ScreenshotScrollingRecognitionMode ScreenshotScrollingCaptureController::recognitionMode() const {
    return m_impl->mode;
}

void ScreenshotScrollingCaptureController::stop(bool restoreScreenshotPresentation) {
    m_impl->stop(restoreScreenshotPresentation);
}

bool ScreenshotScrollingCaptureController::active() const {
    return m_impl->active;
}

qreal ScreenshotScrollingCaptureController::sourceScale() const {
    return m_impl->sourceScale;
}

QSize ScreenshotScrollingCaptureController::trimmedSize() const {
    return m_impl->trimmedSize();
}

quint64 ScreenshotScrollingCaptureController::contentRevision() const {
    return m_impl->contentRevision;
}

bool ScreenshotScrollingCaptureController::requestTrimmedSnapshot(
    SnapshotResultCallback callback, SnapshotCancellationCallback cancelled) {
    return m_impl->requestTrimmedSnapshot(std::move(callback), std::move(cancelled));
}

void ScreenshotScrollingCaptureController::setExportPaused(bool paused) {
    m_impl->setExportPaused(paused);
}

void ScreenshotScrollingCaptureController::setImageEditingPaused(bool paused) {
    auto& state = *m_impl;
    if (!state.active || state.imageEditingPaused == paused)
        return;
    state.imageEditingPaused = paused;
    state.refreshHoverEligibility();
    state.updatePausedState();
}

void ScreenshotScrollingCaptureController::setAutoScrollReversed(bool reversed) {
    m_impl->autoScroller.setReversed(reversed);
}

void ScreenshotScrollingCaptureController::setAutoScrollIntervalMs(int milliseconds) {
    m_impl->autoScroller.setIntervalMs(milliseconds);
}

void ScreenshotScrollingCaptureController::setAutoScroll(bool enabled) {
    logScrollingEvent("scrolling.auto_scroll", m_impl->generation,
                      {{QStringLiteral("status"), enabled && m_impl->active}});
    m_impl->lastScrollStatus = -1;
    m_impl->autoScrollEnabled = enabled && m_impl->active;
    m_impl->autoScroller.setEnabled(m_impl->autoScrollEnabled);
    m_impl->refreshHoverEligibility();
}

void ScreenshotScrollingCaptureController::detachPendingResultRequest() {
    m_impl->detachPendingResultRequest();
}

QRect ScreenshotScrollingCaptureController::canvasSelection() const {
    return m_impl->canvasSelection;
}

bool ScreenshotScrollingCaptureController::beginSelectionMove(
    ScreenshotScrollingRecognitionMode axis, QPointF canvasPointer) {
    return m_impl->beginSelectionMove(axis, canvasPointer, true);
}
bool ScreenshotScrollingCaptureController::updateSelectionMove(QPointF canvasPointer) {
    return m_impl->updateSelectionMove(canvasPointer);
}
void ScreenshotScrollingCaptureController::refreshToolbarExclusion() {
    m_impl->refreshToolbarExclusion();
}
void ScreenshotScrollingCaptureController::endSelectionMove() {
    m_impl->endSelectionMove();
}
bool ScreenshotScrollingCaptureController::movingSelection() const {
    return m_impl->movement.active();
}

QJsonObject ScreenshotScrollingCaptureController::state() const {
    const auto& s = *m_impl;
    const auto trim = s.trimRange;
    QJsonObject state{
        {QStringLiteral("active"), s.active},
        {QStringLiteral("axis"), s.mode == ScreenshotScrollingRecognitionMode::Horizontal
                                     ? QStringLiteral("horizontal")
                                     : QStringLiteral("vertical")},
        {QStringLiteral("auto_scroll"), s.autoScrollEnabled},
        {QStringLiteral("ready"), !s.trimmedSize().isEmpty()},
        {QStringLiteral("content_revision"), static_cast<qint64>(s.contentRevision)},
        {QStringLiteral("width"), s.latestOutputSize.width()},
        {QStringLiteral("height"), s.latestOutputSize.height()},
        {QStringLiteral("trim"), QJsonArray{trim.top, trim.bottom}}};
    if (s.active) {
        const auto& r = s.canvasSelection;
        state.insert(QStringLiteral("viewport_bounds"),
                     QJsonArray{r.x(), r.y(), r.width(), r.height()});
    }
    return state;
}
bool ScreenshotScrollingCaptureController::setTrimRange(int start, int end) {
    return m_impl->setTrimRange({start, end});
}
bool ScreenshotScrollingCaptureController::moveSelection(QPoint offset) {
    auto& s = *m_impl;
    if (!s.beginSelectionMove(s.mode, {}, false))
        return false;
    s.updateSelectionMove(offset);
    s.endSelectionMove();
    return true;
}
bool ScreenshotScrollingCaptureController::canScrollOnce() const {
    return m_impl->scrollBlockReason().isEmpty();
}

QJsonObject ScreenshotScrollingCaptureController::scrollOnce(const QString& direction,
                                                             QString* error) {
    const auto& s = *m_impl;
    const auto delta = snow_shot::capture_detail::scrollingStepDelta(direction);
    if (!delta || (delta->y() != 0) != (s.mode == ScreenshotScrollingRecognitionMode::Vertical)) {
        *error = QStringLiteral("invalid_direction");
        return {};
    }
    if (auto reason = s.scrollBlockReason(); !reason.isEmpty()) {
        *error = std::move(reason);
        return {};
    }
    if (!snow_shot::platform::screenshotScrollPermission()) {
        *error = QStringLiteral("permission_required");
        return {};
    }
    const auto input = snow_shot::platform::sendScreenshotScroll(
        s.canvasSelection.translated(s.context.geometry.canvasOrigin()), *delta);
    if (input.status != snow_shot::platform::ScrollInputResult::Status::Posted) {
        *error = input.status == snow_shot::platform::ScrollInputResult::Status::TargetNotFound
                     ? QStringLiteral("target_not_found")
                     : QStringLiteral("scroll_dispatch_failed");
        return {};
    }
    error->clear();
    return {{QStringLiteral("direction"), direction},
            {QStringLiteral("dispatch_status"), QStringLiteral("posted")}};
}
