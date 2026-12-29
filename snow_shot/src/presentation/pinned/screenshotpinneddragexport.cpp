#include "snow_shot/storage/internalpaths.h"
#include "screenshotpinneddragexport.h"
#include "snow_shot/presentation/screenshotencodingsettings.h"
#include "snow_shot/storage/settingsadapters.h"
#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QMimeData>
#include <QTemporaryDir>
#include <QUrl>
#include <algorithm>
#include <chrono>
#include <limits>
#include <optional>
#include <utility>

namespace {
QString queueError() {
    return QCoreApplication::translate("ScreenshotController",
                                       "The screenshot export queue is full");
}

QString loadError() {
    return QCoreApplication::translate("ScreenshotPinnedWindow", "The image could not be loaded");
}

screenshot_pinned_drag_export::FileRetention* retainedDragFiles() {
    static QPointer<screenshot_pinned_drag_export::FileRetention> retention;
    if (!retention)
        retention = new screenshot_pinned_drag_export::FileRetention(qApp);
    return retention;
}
} // namespace

namespace screenshot_pinned_drag_export {
struct FileRetention::Lease {
    std::shared_ptr<QTemporaryDir> directory;
    qint64 bytes = 0;
    std::optional<qint64> expiresAt;
};

FileRetention::FileRetention(QObject* parent, Clock clock, RemoveDirectory removeDirectory)
    : QObject(parent), m_clock(std::move(clock)), m_removeDirectory(std::move(removeDirectory)) {
    if (!m_clock) {
        m_clock = [] {
            return std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now().time_since_epoch())
                .count();
        };
    }
    if (!m_removeDirectory)
        m_removeDirectory = [](QTemporaryDir& directory) { return directory.remove(); };
    m_timer.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, &FileRetention::expire);
}

FileRetention::LeaseHandle FileRetention::reserve(std::shared_ptr<QTemporaryDir> directory,
                                                  qint64 bytes) {
    expire();
    if (!directory || !directory->isValid() || bytes < 0 ||
        m_leases.size() >= MaximumTransferCount || bytes > MaximumBytes - m_bytes)
        return {};
    auto lease = std::make_shared<Lease>();
    lease->directory = std::move(directory);
    lease->bytes = bytes;
    m_bytes += bytes;
    m_leases.append(lease);
    return lease;
}

void FileRetention::complete(const LeaseHandle& lease, Qt::DropAction action) {
    if (!lease || !m_leases.contains(lease))
        return;
#ifdef Q_OS_MACOS
    // Qt's Cocoa drag backend can report IgnoreAction after an external AppKit
    // receiver accepted Copy. Finder may only open the URL after exec() returns.
    // Keep every published macOS file for the bounded transfer grace, including
    // apparent cancellations; unpublished preparation failures still clean up immediately.
    Q_UNUSED(action);
#else
    if (action == Qt::IgnoreAction) {
        lease->expiresAt = m_clock();
        expire();
        return;
    }
#endif
    // QDrag has no receiver-consumption acknowledgement. The lease starts after the native
    // loop returns so a long-running drag never consumes a receiver's transfer grace period.
    lease->expiresAt = m_clock() + TransferGraceMilliseconds;
    scheduleExpiry();
}

void FileRetention::expire() {
    const qint64 now = m_clock();
    for (auto it = m_leases.begin(); it != m_leases.end();) {
        const auto& lease = *it;
        if (!lease->expiresAt || *lease->expiresAt > now) {
            ++it;
            continue;
        }
        if (QFileInfo::exists(lease->directory->path()) && !m_removeDirectory(*lease->directory)) {
            // A receiver can still hold a Windows file handle. Keep its budget reserved until
            // deletion succeeds instead of admitting more files and losing the cleanup owner.
            lease->expiresAt = now + 60 * 1000;
            ++it;
            continue;
        }
        m_bytes -= lease->bytes;
        it = m_leases.erase(it);
    }
    scheduleExpiry();
}

qsizetype FileRetention::retainedTransferCount() const {
    return m_leases.size();
}

qint64 FileRetention::retainedBytes() const {
    return m_bytes;
}

void FileRetention::scheduleExpiry() {
    m_timer.stop();
    std::optional<qint64> first;
    for (const auto& lease : m_leases) {
        if (lease->expiresAt && (!first || *lease->expiresAt < *first))
            first = lease->expiresAt;
    }
    if (first) {
        const qint64 delay =
            std::clamp(*first - m_clock(), qint64(1), qint64(std::numeric_limits<int>::max()));
        m_timer.start(static_cast<int>(delay));
    }
}
} // namespace screenshot_pinned_drag_export

struct ScreenshotPinnedDragExport::Request {
    qsizetype count = 0;
    LoadItem load;
    std::shared_ptr<ScreenshotExportArtifact> artifact;
    std::shared_ptr<QTemporaryDir> directory;
    ScreenshotExportJobHandle loadJob;
    ScreenshotExportJobHandle previewJob;
    QImage image;
    QImage preview;
    QList<QUrl> urls;
    qint64 bytes = 0;
    quint64 nextFilenameSuffix = 0;
    ScreenshotImageFileFormat format = ScreenshotImageFileFormat::Png;
    ScreenshotImageEncodingOptions encoding;
    ScreenshotPdfOptions pdf;
    QString filenameFormat;
    QDateTime requestedAt;
    Completion completion;
    std::function<bool()> canStart;
    QMetaObject::Connection gestureEnded;
};

ScreenshotPinnedDragExport::ScreenshotPinnedDragExport(QObject* parent) : QObject(parent) {
    m_executor = [](QDrag& drag) { return drag.exec(Qt::CopyAction, Qt::CopyAction); };
}
ScreenshotPinnedDragExport::~ScreenshotPinnedDragExport() {
    cancel();
}
bool ScreenshotPinnedDragExport::busy() const {
    return m_request != nullptr;
}
bool ScreenshotPinnedDragExport::dragging() const {
    return m_dragging;
}
void ScreenshotPinnedDragExport::setExecutor(Executor executor) {
    m_executor = std::move(executor);
}

void ScreenshotPinnedDragExport::cancel() {
    auto request = std::exchange(m_request, {});
    if (request) {
        disconnect(request->gestureEnded);
        request->loadJob.cancel();
        if (const auto artifact = std::move(request->artifact))
            artifact->cancel();
        request->previewJob.cancel();
    }
    if (m_dragging)
        QDrag::cancel();
}

void ScreenshotPinnedDragExport::start(std::shared_ptr<ScreenshotExportArtifact> artifact,
                                       Completion completion, std::function<bool()> canStart,
                                       QObject* gesture) {
    start(
        1,
        [artifact = std::move(artifact)](QObject&, qsizetype, ItemReady ready) mutable {
            ready(std::move(artifact), {});
            return ScreenshotExportJobHandle{};
        },
        std::move(completion), std::move(canStart), gesture);
}

void ScreenshotPinnedDragExport::start(qsizetype count, LoadItem load, Completion completion,
                                       std::function<bool()> canStart, QObject* gesture) {
    if (m_dragging || count <= 0)
        return;
    cancel();
    auto request = std::make_shared<Request>();
    request->count = count;
    request->load = std::move(load);
    request->completion = std::move(completion);
    request->canStart = std::move(canStart);
    const snow_shot::storage::ScreenshotSettings settings;
    request->format = ScreenshotImageFileService::formatForKey(settings.imageFormat());
    request->encoding = snow_shot::presentation::screenshotEncodingOptions(settings);
    request->pdf = {screenshot_pdf::pageSizeForKey(settings.pdfPageSize())};
    request->filenameFormat = settings.autoSaveFilenameFormat();
    request->requestedAt = QDateTime::currentDateTime();
    m_request = request;
    if (gesture)
        request->gestureEnded =
            connect(gesture, &QObject::destroyed, this, &ScreenshotPinnedDragExport::cancel);
    loadNextItem(request);
}

void ScreenshotPinnedDragExport::loadNextItem(const std::shared_ptr<Request>& request) {
    const QPointer guard(this);
    auto job =
        request->load(*this, request->urls.size(),
                      [guard, pending = std::weak_ptr(request)](auto artifact, QString error) {
                          const auto active = pending.lock();
                          if (guard && active && guard->m_request == active)
                              guard->prepareItem(active, std::move(artifact), std::move(error));
                      });
    if (guard && m_request == request)
        request->loadJob = std::move(job);
    else
        job.cancel();
}

void ScreenshotPinnedDragExport::prepareItem(const std::shared_ptr<Request>& request,
                                             std::shared_ptr<ScreenshotExportArtifact> artifact,
                                             QString error) {
    if (!error.isEmpty() || !artifact || !artifact->isValid()) {
        finish(request, ScreenshotExportTaskResult::failure(ScreenshotExportFailureStage::Source,
                                                            error.isEmpty() ? loadError()
                                                                            : std::move(error)));
        return;
    }
    request->artifact = artifact;
    const bool accepted =
        artifact->requestImage(this, [this, request](ScreenshotExportImageResult result) {
            if (m_request != request)
                return;
            if (!result.succeeded()) {
                finish(request, ScreenshotExportTaskResult::failure(
                                    ScreenshotExportFailureStage::Render, std::move(result.error)));
                return;
            }
            if (request->urls.isEmpty()) {
                request->image = std::move(result.image);
                request->directory = std::make_shared<QTemporaryDir>(
                    snow_shot::storage::temporaryTemplate(QStringLiteral("snow-shot-drag")));
                if (!request->directory->isValid()) {
                    finish(request,
                           ScreenshotExportTaskResult::failure(ScreenshotExportFailureStage::File,
                                                               request->directory->errorString()));
                    return;
                }
            }
            const auto currentArtifact = request->artifact;
            const bool saving = currentArtifact->requestAutomaticSave(
                this, {request->directory->path()}, request->format, request->filenameFormat,
                request->encoding,
                [this, request](ScreenshotExportTaskResult saved) {
                    itemSaved(request, std::move(saved));
                },
                request->pdf, request->requestedAt, false, request->nextFilenameSuffix);
            if (!saving)
                finish(request, ScreenshotExportTaskResult::failure(
                                    ScreenshotExportFailureStage::Queue, queueError()));
        });
    if (!accepted)
        finish(request, ScreenshotExportTaskResult::failure(ScreenshotExportFailureStage::Queue,
                                                            queueError()));
}

void ScreenshotPinnedDragExport::itemSaved(const std::shared_ptr<Request>& request,
                                           ScreenshotExportTaskResult result) {
    if (m_request != request)
        return;
    if (!result.succeeded()) {
        finish(request, result);
        return;
    }
    const qint64 bytes = QFileInfo(result.savedPath).size();
    if (bytes > screenshot_pinned_drag_export::FileRetention::MaximumBytes - request->bytes) {
        finish(request, ScreenshotExportTaskResult::failure(ScreenshotExportFailureStage::Queue,
                                                            queueError()));
        return;
    }
    request->bytes += bytes;
    request->nextFilenameSuffix = result.nextFilenameSuffix;
    request->urls.append(QUrl::fromLocalFile(result.savedPath));
    request->artifact.reset();

    if (request->urls.size() != 1) {
        advance(request);
        return;
    }

    QImage image = request->count == 1 ? request->image : std::exchange(request->image, {});
    const qint64 workingBytes = qint64(image.width()) * 160 * 8 + 160 * 160 * 8;
    request->previewJob = ScreenshotExportCoordinator::shared().submit(
        this, ScreenshotExportCoordinator::Priority::Foreground,
        [image = std::move(image)](const ScreenshotExportCancellation& cancellation) {
            if (cancellation.isCancellationRequested())
                return ScreenshotExportTaskResult::failure(ScreenshotExportFailureStage::Cancelled,
                                                           {});
            ScreenshotExportTaskResult preview;
            preview.image = image.scaled(160, 160, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            return preview;
        },
        [this, request](ScreenshotExportTaskResult preview) {
            if (m_request != request)
                return;
            if (!preview.succeeded()) {
                finish(request, preview);
                return;
            }
            request->preview = std::move(preview.image);
            advance(request);
        },
        workingBytes);
    if (!request->previewJob.isValid())
        finish(request, ScreenshotExportTaskResult::failure(ScreenshotExportFailureStage::Queue,
                                                            queueError()));
}

void ScreenshotPinnedDragExport::advance(const std::shared_ptr<Request>& request) {
    if (request->urls.size() == request->count)
        finish(request, {});
    else
        loadNextItem(request);
}

void ScreenshotPinnedDragExport::finish(const std::shared_ptr<Request>& request,
                                        const ScreenshotExportTaskResult& result) {
    if (m_request != request)
        return;
    // Native drag delivery owns release and deactivation once preparation finishes.
    disconnect(request->gestureEnded);
    if (!request->canStart()) {
        m_request.reset();
        request->completion({});
        return;
    }
    if (!result.succeeded()) {
        m_request.reset();
        request->completion(result.error.isEmpty() ? loadError() : result.error);
        return;
    }
    QPointer<screenshot_pinned_drag_export::FileRetention> retention = retainedDragFiles();
    const auto lease = retention->reserve(request->directory, request->bytes);
    if (!lease) {
        m_request.reset();
        request->completion(queueError());
        return;
    }
    auto drag = std::make_unique<QDrag>(qApp);
    auto* mime = new QMimeData;
    if (request->count == 1)
        mime->setImageData(request->image);
    mime->setUrls(request->urls);
    drag->setMimeData(mime);
    drag->setPixmap(QPixmap::fromImage(request->preview));
    drag->setHotSpot(QPoint(drag->pixmap().width() / 2, drag->pixmap().height() / 2));
    const auto execute = m_executor;
    QPointer<ScreenshotPinnedDragExport> guard(this);
    m_dragging = true;
    const Qt::DropAction action = execute(*drag);
    // Only the file lease outlives the drag; it never retains source pixels or export artifacts.
    if (retention)
        retention->complete(lease, action);
    if (!guard)
        return;
    m_dragging = false;
    if (m_request == request) {
        m_request.reset();
        request->completion({});
    }
}
