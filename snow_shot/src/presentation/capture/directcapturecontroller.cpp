#include "snow_shot/runtime/runtimeactivitytracker.h"
#include "snow_draw_qt/snow_canvas_image.h"
#include "snow_shot/platform/applicationqos.h"
#include "snow_shot/presentation/directcapturecontroller.h"
#include "snow_shot/presentation/directcapturebudget.h"
#include "snow_shot/presentation/capture/screenshotcapturepolicy.h"
#include "snow_shot/presentation/screenshotencodingsettings.h"
#include "snow_shot/presentation/screenshotexportnaming.h"
#include "snow_shot/presentation/screenshotcursorimagesource.h"
#include "snow_shot/presentation/screenshotselectioncomposition.h"
#include "snow_shot/presentation/screenshotselectionpin.h"
#include "snow_shot/presentation/screenshotclipboardcontent.h"
#include "../pinned/screenshotclipboardplacementgeometry.h"

#include "directcapturenative.h"
#include "directcapturepixels.h"
#include "capturecursor.h"
#include "snow_shot/platform/screenshotnative.h"
#include "camerashuttersound.h"
#include "snow_shot/presentation/directcapturehistory.h"
#include "snow_shot/presentation/directcaptureworkflow.h"
#include "snow_shot/presentation/screenshotclipboardservice.h"
#include "snow_shot/presentation/screenshotcopytracker.h"
#include "snow_shot/presentation/screenshotimagefileservice.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/capturehistoryrepository.h"
#include "snow_shot/storage/settingsadapters.h"
#include "snow_shot/presentation/screenshotexporttasks.h"

#ifdef SNOW_SHOT_CONTROLLER_LIFETIME_TESTS
#include "../../../tests/screenshot_controller_test_access.h"
#endif

#include <QApplication>
#include <QDebug>
#include <QMimeData>
#include <QThread>
#include <QScreen>
#include <QScopeGuard>

#include <atomic>
#include <exception>
#include <utility>

#if defined(Q_OS_WIN)
#include <windows.h>
#endif

namespace snow_shot::presentation {
namespace {

// An empty monitor name selects the desktop path for a crop spanning displays.
QString monitorContainingSelection(const QRect& selection) {
#if defined(Q_OS_WIN)
    const auto center = selection.center();
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (GetMonitorInfoW(MonitorFromPoint({center.x(), center.y()}, MONITOR_DEFAULTTONULL),
                        reinterpret_cast<MONITORINFO*>(&info))) {
        const auto& r = info.rcMonitor;
        if (QRect(r.left, r.top, r.right - r.left, r.bottom - r.top).contains(selection))
            return QString::fromWCharArray(info.szDevice);
    }
#elif defined(Q_OS_MACOS)
    for (auto* screen : QGuiApplication::screens()) {
        if (screen->geometry().contains(selection)) {
            const auto id = ScreenshotGeometryMapper::nativeDisplayIdForScreen(*screen);
            if (id)
                return QStringLiteral("display:%1").arg(id);
        }
    }
#endif
    return {};
}

void prepareCapture(DirectCaptureRequest& request, const storage::ScreenshotSettings& settings) {
    if (!request.capturesFocusedWindow())
        request.apiMode =
            capture::screenshotApiModeFromValue(settings.apiMode().toLatin1().constData());
    request.restoreOriginalScreenColors = settings.restoreOriginalScreenColors();
    request.cursorVisible = settings.showCursor(request.screenshotType());
    if (request.fullHistory() || request.targetCursor() != CursorHandling::Skip)
        request.cursorSnapshot = capture::sampleCursor();

    if (request.previousSelection) {
        if (request.canCaptureSelectionOnOneMonitor())
            request.monitorName = monitorContainingSelection(request.previousSelection->selection);
        return;
    }
    if (request.capturesFocusedWindow()) {
#if defined(Q_OS_WIN)
        if (HWND window = GetForegroundWindow()) {
            const HWND root = GetAncestor(window, GA_ROOT);
            request.window = reinterpret_cast<quintptr>(root ? root : window);
        }
#elif defined(Q_OS_MACOS)
        request.window = platform::screenshotFocusedWindow();
#endif
        return;
    }
    // Explicit IDs need no live pointer lookup. Otherwise select the monitor that owns
    // the sampled hotspot, falling back to a position-only read if needed.
    if (!request.monitorName.isEmpty())
        return;

    const auto position = capture::cursorPosition(request.cursorSnapshot.get());
#if defined(Q_OS_WIN)
    POINT cursor{};
    if (position)
        cursor = {qRound(position->x()), qRound(position->y())};
    else if (!GetCursorPos(&cursor))
        return;
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTONULL),
                        reinterpret_cast<MONITORINFO*>(&info))) {
        request.monitorName = QString::fromWCharArray(info.szDevice);
        request.monitorCursor = QPointF(cursor.x, cursor.y);
    }
#elif defined(Q_OS_MACOS)
    if (position)
        request.monitorCursor = *position;
    const quint32 id = position ? platform::screenshotDisplayAtPoint(*position)
                                : platform::screenshotDisplayAtCursor(&request.monitorCursor);
    if (id)
        request.monitorName = QStringLiteral("display:%1").arg(id);
#endif
}

// The editor anchors background sampling to the canvas origin, including its blur grid.
// Keep the frame's output bounds in desktop coordinates for history, scaling and placement.
void renderDirectSelection(DirectCaptureFrame& frame, const ScreenshotSelectionParams& params,
                           bool cursorVisible) {
    if (frame.failure.failed() || frame.displays.isEmpty())
        return;
    ScreenshotDisplaySession displays;
    displays.cursorVisible = cursorVisible;
    displays.reserve(frame.displays.size());
    const bool points = frame.displays.front().usesPoints();
    const QPoint canvasOffset = -frame.desktopBounds().topLeft();
    const QRect selection = params.selection.translated(canvasOffset);
    for (const auto& source : frame.displays) {
        if (source.image.isNull() || source.usesPoints() != points)
            return;
        CapturedDisplayModel display;
        display.active = true;
        display.image = source.image;
        display.physicalRect = source.physicalBounds;
        display.canvasUsesPoints = points;
        display.canvasRect = source.desktopBounds().translated(canvasOffset);
        display.backingScale = source.backingScale;
        display.cursorPatch = source.cursor.image;
        display.cursorPixelRect = source.cursor.pixelRect;
        displays.appendDisplay(std::move(display));
    }

    const auto spec = screenshotSelectionRenderSpec(displays, selection);
    if (!spec.isValid())
        return;
    const auto style = params.resultStyle();
    const auto releaseCaches = qScopeGuard([&] { resetScreenshotSelectionRenderCaches(style); });
    const auto plan = screenshotSelectionExportPlan(style, spec, params.layoutCompaction);
    if (!validScreenshotSelectionExportSize(style, spec, plan))
        return;
    const auto sources = screenshotDisplayExportSources(displays, selection, spec.pixelSize);
    // Only a layout with moving tiles needs a canvas. Never load the previous annotations.
    std::optional<SnowCanvasRuntime> canvas;
    if (plan && plan->changed)
        canvas.emplace();
    frame.image = renderScreenshotSelection(canvas ? &*canvas : nullptr, selection, spec.pixelSize,
                                            spec.scale, style, sources, plan.get());
    frame.selectionBounds = params.selection;
    frame.physicalBounds = QRect(params.selection.topLeft(), frame.image.size());
    if (points)
        frame.logicalBounds = params.selection;
}

ScreenshotExportSource directExportSource(const DirectCaptureRequest& request,
                                          const DirectCaptureFrame& frame,
                                          ScreenshotDisplaySession& displays) {
    if (request.previousSelection) {
        const auto& params = *request.previousSelection;
        const auto style = params.resultStyle();
        ScreenshotGeometryMapper geometry;
        geometry.rebuild(displays);
        const QRect selection = params.selection.translated(-geometry.canvasOrigin());
        const auto pin = screenshotSelectionPinRequest(displays, geometry, selection, style,
                                                       params.layoutCompaction);
        auto placement = screenshotClipboardSelectionPlacement(pin.geometry.nativeGeometry,
                                                               pin.initialWindowSize, pin.screen);
        return ScreenshotExportSource::fromImage(
            frame.image, std::move(placement),
            screenshotSelectionClipboardAppearance(selection.size(), style,
                                                   params.layoutCompaction));
    }
    if (!request.cursorVisible || !frame.cursor.fits(frame.image))
        return ScreenshotExportSource::fromImage(frame.image);
    return ScreenshotExportSource::fromProducer(
        [image = frame.image,
         cursor = frame.cursor](const ScreenshotExportCancellation& cancellation) {
            return cancellation.isCancellationRequested() ? QImage{} : cursor.composited(image);
        },
        [image = frame.image, cursor = frame.cursor](auto cancelled) {
            return cancelled() ? ScreenshotImageRowSource{} : directCaptureRows(image, cursor);
        });
}

struct OutputResult {
    QString failure;
};
} // namespace

class DirectCaptureController::Impl {
  public:
    Impl(DirectCaptureController& controller, std::shared_ptr<ScreenshotCopyTracker> tracker)
        : owner(controller),
          copies(tracker ? std::move(tracker)
                         : std::make_shared<ScreenshotCopyTracker>(QApplication::clipboard())),
          worker(new QObject),
          workflow(DirectCapturePorts{
              [this](const auto& request, auto done) {
                  // The queue is serial. Claim the clipboard when this capture becomes active,
                  // before acquisition or a reentrant shortcut in captureActivityChanged.
                  active.copy = copies->begin();
                  if (!active.copy)
                      return false;
                  emit owner.captureActivityChanged(QStringLiteral("direct"), true);
                  const bool queued = submit<DirectCaptureFrame>(
                      [this, request] { return acquireFrame(request); },
                      [this, done = std::move(done)](DirectCaptureFrame frame) {
                          emit owner.captureActivityChanged(QStringLiteral("direct"), false);
                          done(std::move(frame));
                      });
                  if (!queued)
                      emit owner.captureActivityChanged(QStringLiteral("direct"), false);
                  return queued;
              },
              [this](const auto& request, const auto& frame, auto done) {
                  return copy(request, frame, std::move(done));
              },
              [this](std::shared_ptr<const DirectCaptureHistory> history, auto done) {
                  return active.artifact &&
                         active.artifact->requestCanonicalPng(
                             &owner, [this, history = std::move(history), done = std::move(done)](
                                         ScreenshotExportEncodingResult encoded) mutable {
                                 if (!encoded.succeeded()) {
                                     done(encoded.error);
                                     return;
                                 }
                                 auto draft =
                                     directCaptureHistoryDraft(*history, std::move(encoded.image));
                                 auto* repository =
                                     &storage::ApplicationStorage::instance().captureHistory();
                                 auto completion = std::make_shared<DirectCapturePorts::Completion>(
                                     std::move(done));
                                 if (!submit<OutputResult>(
                                         [repository, draft = std::move(draft)]() mutable {
                                             const auto future =
                                                 repository->publish(std::move(draft));
                                             if (!future.valid())
                                                 return OutputResult{DirectCaptureController::tr(
                                                     "The history write operation could not be "
                                                     "queued")};
                                             const auto result = future.get();
                                             return OutputResult{result.storage.success
                                                                     ? QString()
                                                                     : result.storage.error};
                                         },
                                         [completion](OutputResult result) {
                                             (*completion)(result.failure);
                                         })) {
                                     (*completion)(DirectCaptureController::tr(
                                         "The history write operation could not be queued"));
                                 }
                             });
              },
              [this](const QString& error, bool warning) {
                  qWarning("Direct capture failed: %s", qPrintable(error));
                  emit owner.operationFailed(
                      DirectCaptureController::tr("Capture failed: %1").arg(error), warning);
              },
              [this]() { playShutterSound(); },
              [this]() {
                  // Completion can run inside the artifact's own callback dispatch.
                  active = {};
              },
          }) {
        worker->moveToThread(&thread);
        QObject::connect(&thread, &QThread::finished, worker, &QObject::deleteLater);
        thread.setObjectName(QStringLiteral("direct-capture"));
        snow_shot::platform::configureApplicationQoSThread(&thread);
        thread.start();
    }

    template <typename Result>
    bool submit(std::function<Result()> work, std::function<void(Result)> done) {
        if (stopped.load())
            return false;
        return QMetaObject::invokeMethod(
            worker,
            snow_shot::runtime::trackRuntimeWork([this, work = std::move(work),
                                                  done = std::move(done)]() mutable {
                if (stopped.load())
                    return;
                Result result;
                try {
                    result = work();
                } catch (const std::exception& error) {
                    result.failure = QString::fromUtf8(error.what());
                } catch (...) {
                    result.failure = DirectCaptureController::tr("The capture operation failed");
                }
                if (stopped.load())
                    return;
                QMetaObject::invokeMethod(
                    &owner,
                    snow_shot::runtime::trackRuntimeWork(
                        [this, result = std::move(result), done = std::move(done)]() mutable {
                            if (!stopped.load())
                                done(std::move(result));
                        }),
                    Qt::QueuedConnection);
            }),
            Qt::QueuedConnection);
    }

    bool copy(const DirectCaptureRequest& request, const DirectCaptureFrame& frame,
              DirectCapturePorts::CopyCompletion done) {
        ScreenshotDisplaySession displays;
        QVector<ScreenshotHiDpiDisplay> scalingDisplays;
        const bool autoScale = request.hiDpiImageScaling == u"auto";
        if (autoScale || request.previousSelection) {
            for (QScreen* screen : QGuiApplication::screens()) {
                auto display = ScreenshotGeometryMapper::preCaptureDisplayModel(*screen);
                if (autoScale)
                    scalingDisplays.append(
                        {QRectF(display.canvasRect), screen->devicePixelRatio()});
                if (request.previousSelection)
                    displays.appendDisplay(std::move(display));
            }
        }
        auto source = directExportSource(request, frame, displays);
        source.setOutputScale(
            directCaptureImageScale(request.hiDpiImageScaling, frame, scalingDisplays));
        active.artifact = std::shared_ptr<ScreenshotExportArtifact>(
            new ScreenshotExportArtifact(std::move(source), request.copy.encoding.compressionLevel),
            [](ScreenshotExportArtifact* finished) { finished->deleteLater(); });
        auto context = request.exportContext;
        if (request.exportDirectory.contains(u"{SCREEN}") ||
            request.copy.filenameFormat.contains(u"{SCREEN}")) {
            context.screen = screenshotScreenNameForNativeRegion(frame.sourceBounds());
        }
        active.artifact->setExportContext(std::move(context));
        return active.copy->publish(
            &owner, clipboard, active.artifact, request.copy, request.requestedAt,
            [this, done = std::move(done)](ScreenshotCopyTracker::Result result) {
                // done() can synchronously dispatch afterCopy and release the active frame.
                active.pin =
                    copies->finish(std::exchange(active.copy, {}), result.publishedRevision);
                active.file = std::move(result.file);
                auto& action = result.action;
                if (action.outcome == ScreenshotActionResult::Outcome::Failed &&
                    action.detail.isEmpty())
                    action.detail = DirectCaptureController::tr(
                        "The clipboard write operation could not be queued");
                done(action.succeeded(), std::move(action.detail));
            });
    }

    DirectCaptureFrame acquireNativeFrame(const DirectCaptureRequest& request) const {
#ifdef SNOW_SHOT_CONTROLLER_LIFETIME_TESTS
        if (acquireFrameForTest)
            return acquireFrameForTest(request);
#endif
        return captureDirectTarget(request);
    }

    DirectCaptureFrame acquireFrame(const DirectCaptureRequest& request,
                                    const std::atomic_bool* cancelled = nullptr) const {
        if (cancelled && cancelled->load(std::memory_order_acquire))
            return {};
        auto frame = acquireNativeFrame(request);
        if (cancelled && cancelled->load(std::memory_order_acquire))
            return {};
        if (request.previousSelection)
            renderDirectSelection(frame, *request.previousSelection, request.cursorVisible);
        if (!request.fullHistory())
            frame.displays.clear();
        if (frame.image.isNull())
            return frame;

        // A flat target that shares its native raster with history still needs
        // compositing here. Never include occluded background samples in a resize.
        if (request.output == DirectCaptureOutput::Image && !frame.cursor.image.isNull()) {
            if (request.cursorVisible)
                frame.image = frame.cursor.composited(std::move(frame.image));
            frame.cursor = {};
        }

        return frame;
    }

    void enqueue(DirectCaptureRequest result) {
        const storage::ScreenshotSettings settings;
        result.historyMode = storage::ApplicationStorage::instance().captureHistoryPolicy().mode;
        result.shutterSoundNotification = settings.shutterSoundEnabled(result.screenshotType());
        result.requestedAt = QDateTime::currentDateTime();
        auto tasks = ScreenshotExportTasks::capture(storage::ExportTrigger::ScreenshotCopy, {},
                                                    result.screenshotType());
        if (tasks.selected.testFlag(storage::ExportTask::Pin))
            result.output = DirectCaptureOutput::Image;
        prepareCapture(result, settings);
        result.exportDirectory = tasks.directory;
        result.copy = tasks.copyOptions();
        // Direct capture also uses this compression for history without a file destination.
        if (!result.copy.includeFile && !result.copy.reuseEncoding)
            result.copy.encoding = screenshotEncodingOptions(settings);
        tasks.reportError = [this](QString error) { emit owner.operationFailed(error, true); };
        result.afterCopy = [this, tasks](const DirectCaptureFrame& frame) mutable {
            if (!tasks.selected && !active.pin)
                return;
            if (tasks.selected.testFlag(storage::ExportTask::Pin)) {
                tasks.pin = [present = pinPresenter, image = frame.image,
                             bounds = frame.logicalBounds](auto source,
                                                           const ScreenshotPinTarget& target) {
                    // Pin the original raster even when clipboard output was scaled.
                    ScreenshotClipboardContent content;
                    content.image = image;
                    content.placement = source->clipboardPlacement();
                    content.appearance = source->clipboardAppearance();
                    if (content.placement)
                        content.placement->rasterSize = image.size();
                    if (content.appearance)
                        content.appearance->rasterSize = image.size();
                    return present && present(content, bounds, target);
                };
            }
            tasks.exportContext = active.artifact->exportContext();
            tasks.run(&owner, active.artifact, std::move(active.file), {}, std::move(active.pin));
        };
        result.historyDisplayCompressionLevel = ScreenshotImageFileService::compressionLevelForKey(
            storage::ApplicationStorage::instance()
                .configuration()
                .value(QStringLiteral("capture_history/compression_level"))
                .toString());
        result.hiDpiImageScaling = settings.hiDpiImageScaling();
        workflow.enqueue(std::move(result));
    }

    void shutdown() {
        if (mcpCancellation)
            mcpCancellation->store(true, std::memory_order_release);
        mcpActive = false;
        workflow.shutdown();
        active = {};
        clipboard.cancelAll();
        if (stopped.exchange(true))
            return;
        thread.quit();
        thread.wait();
        emit owner.captureActivityChanged(QStringLiteral("direct"), false);
        emit owner.captureActivityChanged(QStringLiteral("direct-mcp"), false);
    }

    DirectCaptureController& owner;
    std::shared_ptr<ScreenshotCopyTracker> copies;
    struct ActiveCapture {
        ScreenshotCopyTracker::Handle copy;
        std::shared_ptr<ScreenshotExportArtifact> artifact;
        ScreenshotEncodedExport file;
        ScreenshotCopyTracker::Pin pin;
    };
    ActiveCapture active;
    PinPresenter pinPresenter;
    QThread thread;
    QObject* worker;
    std::atomic_bool stopped = false;
    bool mcpActive = false;
    std::shared_ptr<std::atomic_bool> mcpCancellation;
    ScreenshotClipboardCommitScope clipboard;
    std::function<void()> playShutterSound = playCameraShutterSound;
    DirectCaptureWorkflow workflow;
#ifdef SNOW_SHOT_CONTROLLER_LIFETIME_TESTS
    std::function<DirectCaptureFrame(const DirectCaptureRequest&)> acquireFrameForTest;
#endif
};

#ifdef SNOW_SHOT_CONTROLLER_LIFETIME_TESTS
void DirectCaptureControllerTestAccess::setFrameAcquirer(
    DirectCaptureController& controller,
    std::function<DirectCaptureFrame(const DirectCaptureRequest&)> acquire) {
    controller.m_impl->acquireFrameForTest = std::move(acquire);
}

void DirectCaptureControllerTestAccess::setShutterSoundPlayer(DirectCaptureController& controller,
                                                              std::function<void()> play) {
    controller.m_impl->playShutterSound = std::move(play);
}
#endif

DirectCaptureController::DirectCaptureController(QObject* parent,
                                                 std::shared_ptr<ScreenshotCopyTracker> copyTracker)
    : QObject(parent), m_impl(std::make_unique<Impl>(*this, std::move(copyTracker))) {}

DirectCaptureController::~DirectCaptureController() {
    // Final capture-activity observers need the implementation until shutdown returns.
    m_impl->shutdown();
}

void DirectCaptureController::setPinPresenter(PinPresenter presenter) {
    m_impl->pinPresenter = std::move(presenter);
}

void DirectCaptureController::shutdown() {
    m_impl->shutdown();
}

bool DirectCaptureController::blocksApplicationUpdate() const {
    return m_impl->workflow.pendingCount() > 0 || m_impl->mcpActive;
}

void DirectCaptureController::captureFocusedWindow() {
    DirectCaptureRequest request;
    request.target = DirectCaptureTarget::FocusedWindow;
    m_impl->enqueue(std::move(request));
}

void DirectCaptureController::captureCurrentMonitor() {
    m_impl->enqueue({});
}

std::optional<storage::CaptureHistoryRecord> DirectCaptureController::pendingHistoryRecord() const {
    const auto* history = m_impl->workflow.pendingHistory();
    return history ? directCaptureHistoryMetadata(*history) : std::nullopt;
}

void DirectCaptureController::repeatLastCapture(
    std::optional<ScreenshotSelectionParams> selection) {
    DirectCaptureRequest request;
    request.target = DirectCaptureTarget::PreviousSelection;
    request.previousSelection = std::move(selection);
    m_impl->enqueue(std::move(request));
}

bool DirectCaptureController::mcpCapture(
    const QJsonObject& options, DirectCaptureOutput output,
    std::function<void(ScreenshotCaptureImage, QJsonObject, QString)> completion,
    std::function<bool(qint64)> admitRasterBytes) {
    if (output == DirectCaptureOutput::Export || blocksApplicationUpdate())
        return false;
    const auto target =
        options.value(QStringLiteral("target")).toString(QStringLiteral("current_monitor"));
    if (target != QStringLiteral("current_monitor") && target != QStringLiteral("focused_window") &&
        target != QStringLiteral("monitor"))
        return false;
    DirectCaptureRequest request;
    request.target = target == QStringLiteral("focused_window")
                         ? DirectCaptureTarget::FocusedWindow
                         : DirectCaptureTarget::CurrentMonitor;
    request.output = output;
    if (target == QStringLiteral("monitor")) {
        request.monitorName = options.value(QStringLiteral("monitor_id")).toString();
        if (request.monitorName.isEmpty())
            return false;
    }
    const double scale = options.value(QStringLiteral("scale")).toDouble(1);
    if (!validDirectCaptureScale(scale))
        return false;
    prepareCapture(request, storage::ScreenshotSettings{});
    auto cancellation = std::make_shared<std::atomic_bool>(false);
    if (admitRasterBytes) {
        request.admitRaster = [admitRasterBytes = std::move(admitRasterBytes), output, scale,
                               cancellation](QSize size) {
            if (cancellation->load(std::memory_order_acquire))
                return false;
            const qint64 bytes = directCapturePeakRasterBytes(size, scale, output);
            const bool admitted = admitRasterBytes(bytes);
            return bytes >= 0 && admitted;
        };
    }
    m_impl->mcpCancellation = cancellation;
    m_impl->mcpActive = true;
    emit captureActivityChanged(QStringLiteral("direct-mcp"), true);
    const bool started = m_impl->submit<DirectCaptureFrame>(
        [impl = m_impl.get(), request, cancellation, scale] {
            auto frame = impl->acquireFrame(request, cancellation.get());
            if (frame.image.isNull() || scale == 1)
                return frame;
            const auto size = directCaptureScaledSize(frame.image.size(), scale);
            if (static_cast<qint64>(size.width()) * size.height() > 100000000)
                return DirectCaptureFrame{};
            // Editable documents map the clean native image and cursor onto the
            // requested canvas. Only flat results need a resized raster here.
            if (request.output == DirectCaptureOutput::Image)
                frame.image = snowCanvasScaleImage(frame.image, size, Qt::IgnoreAspectRatio,
                                                   Qt::SmoothTransformation);
            return frame;
        },
        [this, cancellation, visible = request.cursorVisible,
         completion = std::move(completion)](DirectCaptureFrame frame) {
            m_impl->mcpActive = false;
            emit captureActivityChanged(QStringLiteral("direct-mcp"), false);
            if (cancellation->load(std::memory_order_acquire))
                return;
            QJsonObject metadata{
                {QStringLiteral("identity"), frame.identity},
                {QStringLiteral("native_backend"), frame.backend},
                {QStringLiteral("physical_bounds"),
                 QJsonArray{frame.physicalBounds.x(), frame.physicalBounds.y(),
                            frame.physicalBounds.width(), frame.physicalBounds.height()}},
                {QStringLiteral("logical_bounds"),
                 QJsonArray{frame.logicalBounds.x(), frame.logicalBounds.y(),
                            frame.logicalBounds.width(), frame.logicalBounds.height()}}};
            completion({std::move(frame.image), std::move(frame.cursor), visible}, metadata,
                       frame.failure.detail);
        });
    if (!started) {
        emit captureActivityChanged(QStringLiteral("direct-mcp"), false);
        m_impl->mcpActive = false;
        m_impl->mcpCancellation.reset();
    }
    return started;
}
void DirectCaptureController::cancelMcpCapture() {
    if (m_impl == nullptr)
        return;
    if (m_impl->mcpCancellation)
        m_impl->mcpCancellation->store(true, std::memory_order_release);
    // Keep the acquisition lease until the worker acknowledges cancellation;
    // repeated canceled requests must not create an unbounded native capture queue.
}
} // namespace snow_shot::presentation
