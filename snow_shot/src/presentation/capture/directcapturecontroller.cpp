#include "snow_shot/runtime/runtimeactivitytracker.h"
#include "snow_draw_qt/snow_canvas_image.h"
#include "snow_shot/platform/applicationqos.h"
#include "snow_shot/presentation/directcapturecontroller.h"
#include "snow_shot/presentation/directcapturebudget.h"
#include "snow_shot/presentation/capture/screenshotcapturepolicy.h"
#include "snow_shot/presentation/screenshotencodingsettings.h"
#include "snow_shot/presentation/screenshotexportnaming.h"

#include "directcapturenative.h"
#include "capturecursor.h"
#include "snow_shot/platform/screenshotnative.h"
#include "camerashuttersound.h"
#include "snow_shot/presentation/directcapturehistory.h"
#include "snow_shot/presentation/directcaptureworkflow.h"
#include "snow_shot/presentation/screenshotclipboardservice.h"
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

#include <atomic>
#include <exception>
#include <utility>

#if defined(Q_OS_WIN)
#include <windows.h>
#endif

namespace snow_shot::presentation {
namespace {

void prepareCapture(DirectCaptureRequest& request, const storage::ScreenshotSettings& settings) {
    if (request.target == DirectCaptureTarget::CurrentMonitor)
        request.apiMode =
            capture::screenshotApiModeFromValue(settings.apiMode().toLatin1().constData());
    request.restoreOriginalScreenColors = settings.restoreOriginalScreenColors();
    request.cursorVisible = settings.showCursor(request.screenshotType());
    if (request.cursorVisible || request.editableTarget ||
        request.historyMode == storage::CaptureHistoryMode::Full)
        request.cursorSnapshot = capture::sampleCursor();
}

struct OutputResult {
    QString failure;
};
} // namespace

class DirectCaptureController::Impl {
  public:
    explicit Impl(DirectCaptureController& controller)
        : owner(controller), worker(new QObject),
          workflow(DirectCapturePorts{
              [this](const auto& request, auto done) {
                  emit owner.captureActivityChanged(QStringLiteral("direct"), true);
                  const bool queued = submit<DirectCaptureFrame>(
                      [this, request]() { return acquireFrame(request); },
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
              [this](const auto& request, const auto& frame, auto done) {
                  return artifact &&
                         artifact->requestCanonicalPng(
                             &owner, [this, request, frame, done = std::move(done)](
                                         ScreenshotExportEncodingResult encoded) mutable {
                                 if (!encoded.succeeded()) {
                                     done(encoded.error);
                                     return;
                                 }
                                 auto draft = directCaptureHistoryDraft(request, frame,
                                                                        std::move(encoded.image));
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
              []() { playCameraShutterSound(); },
              [this]() {
                  // Completion can run inside the artifact's own callback dispatch.
                  artifact.reset();
                  clipboardFile = {};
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
        QVector<ScreenshotHiDpiDisplay> scalingDisplays;
        if (request.hiDpiImageScaling == u"auto") {
            for (QScreen* screen : QGuiApplication::screens()) {
                const auto display = ScreenshotGeometryMapper::preCaptureDisplayModel(*screen);
                scalingDisplays.append({QRectF(display.canvasRect), screen->devicePixelRatio()});
            }
        }
        auto source = ScreenshotExportSource::fromImage(frame.image);
        source.setOutputScale(
            directCaptureImageScale(request.hiDpiImageScaling, frame, scalingDisplays));
        artifact = std::shared_ptr<ScreenshotExportArtifact>(
            new ScreenshotExportArtifact(std::move(source), request.encoding.compressionLevel),
            [](ScreenshotExportArtifact* finished) { finished->deleteLater(); });
        auto context = request.exportContext;
        if (request.exportDirectory.contains(u"{SCREEN}") ||
            request.filenameFormat.contains(u"{SCREEN}")) {
            context.screen = screenshotScreenNameForNativeRegion(
                frame.logicalBounds.isEmpty() ? frame.physicalBounds : frame.logicalBounds);
        }
        artifact->setExportContext(std::move(context));

        const auto id = ScreenshotClipboardService::reservePublication();
        const auto format = ScreenshotImageFileService::formatForKey(request.imageFormat);
        const auto prepared =
            [this, id, format,
             reusePng = request.afterCopy &&
                        artifact->clipboardMatchesFileEncoding(format, request.encoding),
             done = std::move(done), source = artifact](ScreenshotExportClipboardResult result) {
                if (!result.succeeded()) {
                    done(false, result.error);
                    return;
                }
                clipboardFile = ScreenshotEncodedExport::fromClipboard(result, format, reusePng);
                clipboard = ScreenshotClipboardService::commit(
                    QApplication::clipboard(), &owner, std::move(result.payload), id,
                    [done, source](ScreenshotClipboardCommitResult result) {
                        done(result.succeeded() && !result.superseded,
                             result.succeeded() ? QString{} : result.errorString());
                    });
                if (!clipboard.isValid())
                    done(false, DirectCaptureController::tr(
                                    "The clipboard write operation could not be queued"));
            };
        return request.copyFile
                   ? artifact->requestClipboardFile(&owner, format, request.filenameFormat,
                                                    request.encoding, prepared, request.pdf,
                                                    request.requestedAt)
                   : artifact->requestClipboard(&owner, prepared);
    }

    DirectCaptureFrame acquireFrame(const DirectCaptureRequest& request) const {
#ifdef SNOW_SHOT_CONTROLLER_LIFETIME_TESTS
        if (acquireFrameForTest)
            return acquireFrameForTest(request);
#endif
        return captureDirectTarget(request);
    }

    void enqueue(DirectCaptureRequest result) {
        const storage::ScreenshotSettings settings;
        result.historyMode = storage::ApplicationStorage::instance().captureHistoryPolicy().mode;
        prepareCapture(result, settings);
        result.shutterSoundNotification =
            settings.shutterSoundTargets().contains(QStringLiteral("direct_capture"));
        result.requestedAt = QDateTime::currentDateTime();
        auto tasks = ScreenshotExportTasks::capture(storage::ExportTrigger::ScreenshotCopy, {},
                                                    result.screenshotType());
        result.exportDirectory = tasks.directory;
        result.filenameFormat = tasks.options.filenameFormat;
        if (tasks.selected) {
            tasks.reportError = [this](QString error) { emit owner.operationFailed(error, true); };
            result.afterCopy = [this, tasks](const DirectCaptureFrame& frame) mutable {
                if (tasks.selected.testFlag(storage::ExportTask::Pin)) {
                    tasks.pin = [this, image = frame.image, bounds = frame.logicalBounds](auto) {
                        emit owner.pinRequested(image, bounds);
                    };
                }
                tasks.exportContext = artifact->exportContext();
                tasks.run(&owner, artifact, clipboardFile);
            };
        }
        result.copyFile = tasks.clipboardFile;
        result.imageFormat = settings.imageFormat();
        result.encoding = screenshotEncodingOptions(settings);
        result.historyDisplayCompressionLevel = ScreenshotImageFileService::compressionLevelForKey(
            storage::ApplicationStorage::instance()
                .configuration()
                .value(QStringLiteral("capture_history/compression_level"))
                .toString());
        result.pdf.pageSize = screenshot_pdf::pageSizeForKey(settings.pdfPageSize());
        result.hiDpiImageScaling = settings.hiDpiImageScaling();
        workflow.enqueue(std::move(result));
    }

    void shutdown() {
        if (mcpCancellation)
            mcpCancellation->store(true, std::memory_order_release);
        mcpActive = false;
        workflow.shutdown();
        artifact.reset();
        clipboard.cancel();
        if (stopped.exchange(true))
            return;
        thread.quit();
        thread.wait();
        emit owner.captureActivityChanged(QStringLiteral("direct"), false);
        emit owner.captureActivityChanged(QStringLiteral("direct-mcp"), false);
    }

    DirectCaptureController& owner;
    QThread thread;
    QObject* worker;
    std::atomic_bool stopped = false;
    bool mcpActive = false;
    std::shared_ptr<std::atomic_bool> mcpCancellation;
    ScreenshotClipboardCommitHandle clipboard;
    DirectCaptureWorkflow workflow;
    std::shared_ptr<ScreenshotExportArtifact> artifact;
    ScreenshotEncodedExport clipboardFile;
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
#endif

DirectCaptureController::DirectCaptureController(QObject* parent)
    : QObject(parent), m_impl(std::make_unique<Impl>(*this)) {}
DirectCaptureController::~DirectCaptureController() {
    // Final capture-activity observers need the implementation until shutdown returns.
    m_impl->shutdown();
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
#if defined(Q_OS_WIN)
    HWND target = GetForegroundWindow();
    if (target != nullptr) {
        const HWND root = GetAncestor(target, GA_ROOT);
        request.window = reinterpret_cast<quintptr>(root != nullptr ? root : target);
    }
#endif
#ifdef Q_OS_MACOS
    request.window = platform::screenshotFocusedWindow();
#endif
    m_impl->enqueue(std::move(request));
}

void DirectCaptureController::captureCurrentMonitor() {
    DirectCaptureRequest request;
#if defined(Q_OS_WIN)
    POINT cursor{};
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (GetCursorPos(&cursor) && GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTONULL),
                                                 reinterpret_cast<MONITORINFO*>(&info))) {
        request.monitorName = QString::fromWCharArray(info.szDevice);
        request.monitorCursor = QPointF(cursor.x, cursor.y);
    }
#endif
#ifdef Q_OS_MACOS
    const quint32 id = platform::screenshotDisplayAtCursor(&request.monitorCursor);
    if (id)
        request.monitorName = QStringLiteral("display:%1").arg(id);
#endif
    m_impl->enqueue(std::move(request));
}

bool DirectCaptureController::mcpCapture(
    const QJsonObject& options, McpOutput output,
    std::function<void(ScreenshotCaptureImage, QJsonObject, QString)> completion,
    std::function<bool(qint64)> admitRasterBytes) {
    if (blocksApplicationUpdate())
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
    request.editableTarget = output == McpOutput::EditableDocument;
#if defined(Q_OS_WIN)
    if (request.target == DirectCaptureTarget::FocusedWindow) {
        HWND window = GetForegroundWindow();
        if (window)
            request.window = reinterpret_cast<quintptr>(GetAncestor(window, GA_ROOT));
    } else {
        POINT cursor{};
        MONITORINFOEXW info{};
        info.cbSize = sizeof(info);
        if (GetCursorPos(&cursor) &&
            GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST),
                            reinterpret_cast<MONITORINFO*>(&info)))
            request.monitorName = QString::fromWCharArray(info.szDevice);
    }
#elif defined(Q_OS_MACOS)
    if (request.target == DirectCaptureTarget::FocusedWindow)
        request.window = platform::screenshotFocusedWindow();
    else
        request.monitorName =
            QStringLiteral("display:%1").arg(platform::screenshotDisplayAtCursor());
#endif
    if (target == QStringLiteral("monitor")) {
        request.monitorName = options.value(QStringLiteral("monitor_id")).toString();
        if (request.monitorName.isEmpty())
            return false;
    }
    const double scale = options.value(QStringLiteral("scale")).toDouble(1);
    if (!std::isfinite(scale) || scale < 0.1 || scale > 4)
        return false;
    prepareCapture(request, storage::ScreenshotSettings{});
    auto cancellation = std::make_shared<std::atomic_bool>(false);
    if (admitRasterBytes) {
        request.admitRaster = [admitRasterBytes = std::move(admitRasterBytes), scale,
                               cancellation](QSize size) {
            if (cancellation->load(std::memory_order_acquire))
                return false;
            const qint64 bytes = directCapturePeakRasterBytes(size, scale);
            const bool admitted = admitRasterBytes(bytes);
            return bytes >= 0 && admitted;
        };
    }
    m_impl->mcpCancellation = cancellation;
    m_impl->mcpActive = true;
    emit captureActivityChanged(QStringLiteral("direct-mcp"), true);
    const bool started = m_impl->submit<DirectCaptureFrame>(
        [impl = m_impl.get(), request, scale, cancellation] {
            if (cancellation->load(std::memory_order_acquire))
                return DirectCaptureFrame{};
            auto frame = impl->acquireFrame(request);
            if (cancellation->load(std::memory_order_acquire))
                return DirectCaptureFrame{};
            if (!frame.image.isNull() && scale != 1) {
                const QSize size(qMax(1, qRound(frame.image.width() * scale)),
                                 qMax(1, qRound(frame.image.height() * scale)));
                if (static_cast<qint64>(size.width()) * size.height() > 100000000) {
                    frame.image = {};
                } else {
                    frame.cursor = frame.cursor.scaled(frame.image, size);
                    frame.image = snowCanvasScaleImage(frame.image, size, Qt::IgnoreAspectRatio,
                                                       Qt::SmoothTransformation);
                }
            }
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
