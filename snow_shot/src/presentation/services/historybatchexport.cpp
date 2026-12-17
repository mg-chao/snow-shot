// SPDX-License-Identifier: GPL-3.0-or-later
#include "historybatchexport_p.h"
#include "imageimportsourcereader_p.h"
#include "screenshotbatchfileexport_p.h"
#include "screenshotexportmemory_p.h"

#include "snow_shot/presentation/imageeditingdocument.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/capturehistoryrepository.h"
#include "snow_shot/storage/settingsadapters.h"
#include "widgets/message.h"
#include "widgets/notification.h"

#include <QApplication>
#include <QFileDialog>
#include <QFileInfo>
#include <QTimer>

#include <limits>
#include <utility>

namespace snow_shot::presentation {
namespace {
using adqt::widgets::AdMessage;
using adqt::widgets::AdMessageHandle;
using adqt::widgets::AdMessageService;
using adqt::widgets::AdNotification;
using adqt::widgets::AdNotificationService;
using BatchExport = ScreenshotBatchFileExport;

constexpr qint64 kCopyWorkingBytes = 1024 * 1024;

QString loadError() {
    return QCoreApplication::translate("HistoryBatchExport", "The image could not be loaded");
}

ScreenshotExportTaskResult loadFailure(QString error, const ScreenshotExportCancellation& cancel) {
    if (cancel.isCancellationRequested())
        return ScreenshotExportTaskResult::failure(ScreenshotExportFailureStage::Cancelled, {});
    return ScreenshotExportTaskResult::failure(ScreenshotExportFailureStage::Source,
                                               error.isEmpty() ? loadError() : std::move(error));
}

ScreenshotExportTaskResult fileFailure(QString error, const ScreenshotExportCancellation& cancel) {
    return ScreenshotExportTaskResult::failure(cancel.isCancellationRequested()
                                                   ? ScreenshotExportFailureStage::Cancelled
                                                   : ScreenshotExportFailureStage::File,
                                               std::move(error));
}

ScreenshotExportTaskResult writeImage(const QImage& image, const QString& path,
                                      const QString& fileName,
                                      const ScreenshotBatchFileOptions& options,
                                      const ScreenshotExportCancellation& cancel) {
    auto pdf = options.pdf;
    if (options.format == ScreenshotImageFileFormat::Pdf)
        pdf.title = QFileInfo(fileName).completeBaseName();
    auto saved = ScreenshotImageFileService::write(
        image, path, options.format, pdf, [&] { return cancel.isCancellationRequested(); },
        options.encoding);
    return saved.succeeded() ? ScreenshotExportTaskResult{}
                             : fileFailure(std::move(saved.error), cancel);
}

qint64 imageEncodingBytes(QSize size, const ScreenshotBatchFileOptions& options,
                          qint64 encodedBytes = 0) {
    auto bytes =
        screenshot_export_memory::encodingWorkingBytes(size, options.format, options.encoding, 0);
    const auto raster = screenshot_pinned_render::rasterBytes(size);
    if (!raster || !screenshot_pinned_render::addBytes(bytes, *raster) ||
        !screenshot_pinned_render::addBytes(bytes, encodedBytes))
        return std::numeric_limits<qint64>::max();
    return bytes;
}

BatchExport::Item historyItem(const storage::CaptureHistoryRecord& record,
                              const ScreenshotBatchFileOptions& options) {
    if (!record.result)
        return loadError();
    if (options.format == ScreenshotImageFileFormat::Png) {
        // Validation streams ordinary PNGs. Reserve for the interlaced decoder's raster too.
        auto bytes = kCopyWorkingBytes;
        const auto raster = screenshot_pinned_render::rasterBytes(record.result->imageSize);
        if (!raster || !screenshot_pinned_render::addBytes(bytes, *raster))
            return loadError();
        return BatchExport::File{
            {QStringLiteral(".png")},
            bytes,
            [record](const QString& path, const QString&, const auto& cancel) {
                const auto& history = storage::ApplicationStorage::instance().captureHistory();
                auto copied = history.copyResultPngPreservingRecord(
                    record, path, [&] { return cancel.isCancellationRequested(); });
                if (copied.success)
                    return ScreenshotExportTaskResult{};
                return copied.error.isEmpty() ? loadFailure({}, cancel)
                                              : fileFailure(std::move(copied.error), cancel);
            },
            BatchExport::File::Staging::NewOnly};
    }
    return BatchExport::File{
        {u'.' + ScreenshotImageFileService::extension(options.format)},
        imageEncodingBytes(record.result->imageSize, options, record.result->encodedBytes),
        [record, options](const QString& path, const QString& fileName, const auto& cancel) {
            const auto& history = storage::ApplicationStorage::instance().captureHistory();
            const auto image = history.loadResultImagePreservingRecord(record);
            return image ? writeImage(*image, path, fileName, options, cancel)
                         : loadFailure({}, cancel);
        }};
}

BatchExport::File savedPin(QString id, const ScreenshotPinnedRenderPreparation& preparation,
                           const ScreenshotBatchFileOptions& options) {
    return {{u'.' + ScreenshotImageFileService::extension(options.format)},
            kCopyWorkingBytes,
            [id = std::move(id), preparation, options](const QString& path, const QString& fileName,
                                                       const auto& cancel) {
                const auto source = readImageImportPinnedRecord(
                    id, [&] { return cancel.isCancellationRequested(); },
                    [&](qint64 bytes) { return cancel.reserveWorkingBytes(bytes); }, preparation,
                    ScreenshotPinnedRenderMode::SourceResolution);
                if (source.image.isNull() || !source.error.isEmpty())
                    return loadFailure(source.error, cancel);
                if (!cancel.reserveWorkingBytes(imageEncodingBytes(source.image.size(), options)))
                    return loadFailure({}, cancel);
                return writeImage(source.image, path, fileName, options, cancel);
            }};
}

class HistoryBatchExportSession final : public QObject {
  public:
    HistoryBatchExportSession(QWidget* owner, HistoryBatchExportRequest request, qsizetype count,
                              ScreenshotPinnedImageSnapshotRequest requestPinned)
        : QObject(owner), m_owner(owner), m_request(std::move(request)),
          m_requestPinned(std::move(requestPinned)),
          m_copyFiles(m_request.action == HistoryBatchExportAction::CopyFiles),
          m_options(ScreenshotBatchFileOptions::fromSettings(m_copyFiles)),
          m_renderPreparation(std::holds_alternative<QStringList>(m_request.entries)
                                  ? captureScreenshotPinnedRenderPreparation()
                                  : ScreenshotPinnedRenderPreparation{}),
          m_export(
              m_options, count,
              m_copyFiles
                  ? ScreenshotClipboardService::reservePublication(QApplication::clipboard())
                  : 0,
              [this](qsizetype index, BatchExport::ItemReady ready) {
                  load(index, std::move(ready));
              },
              [this](BatchExport::Result result) { showResult(std::move(result)); }) {
        QTimer::singleShot(0, this, [this] { begin(); });
    }

    ~HistoryBatchExportSession() override {
        m_export.cancel();
        closeProgress();
    }

  private:
    void begin() {
        const QPointer guard(this);
        QString folder;
        if (!m_copyFiles) {
            const storage::ScreenshotSettings settings;
            folder = QFileDialog::getExistingDirectory(
                m_owner, QCoreApplication::translate("HistoryBatchExport", "Save selected images"),
                ScreenshotImageFileService::saveDialogDirectory(settings.lastManualSaveDirectory(),
                                                                settings.imageSaveDirectory()));
            if (!guard)
                return;
            if (folder.isEmpty()) {
                deleteLater();
                return;
            }
        }
        AdMessage::Request message;
        message.key = QStringLiteral("historyBatchExport");
        message.content =
            QCoreApplication::translate("HistoryBatchExport", "Exporting selected images…");
        message.durationMs = 0;
        auto* loading = AdMessageService::loading(std::move(message), m_owner);
        if (guard) {
            m_loading = loading;
            m_export.start(folder);
        }
    }

    void load(qsizetype index, BatchExport::ItemReady ready) {
        if (const auto* records =
                std::get_if<QVector<storage::CaptureHistoryRecord>>(&m_request.entries)) {
            ready(historyItem(records->at(index), m_options));
            return;
        }

        const QString id = std::get<QStringList>(m_request.entries).at(index);
        if (!m_requestPinned) {
            ready(savedPin(id, m_renderPreparation, m_options));
            return;
        }
        auto loaded = [guard = QPointer(this), id, ready = std::move(ready)](
                          std::optional<ScreenshotPinnedImageSnapshot> snapshot) {
            if (!guard)
                return;
            if (!snapshot)
                ready(savedPin(id, guard->m_renderPreparation, guard->m_options));
            else if (!snapshot->error.isEmpty() || !snapshot->source.isValid())
                ready(snapshot->error.isEmpty() ? loadError() : std::move(snapshot->error));
            else
                ready(BatchExport::Image{
                    std::make_shared<ScreenshotExportArtifact>(std::move(snapshot->source))});
        };
        m_requestPinned(id, m_renderPreparation.exportOptions, std::move(loaded));
    }

    void closeProgress() {
        if (const auto loading = std::exchange(m_loading, {}))
            loading->close();
    }

    void showResult(BatchExport::Result exported) {
        const QPointer guard(this);
        closeProgress();
        if (!guard)
            return;
        AdNotification::Request result;
        result.type = exported.succeeded == 0 ? AdNotification::Type::Error
                      : exported.failed       ? AdNotification::Type::Warning
                                              : AdNotification::Type::Success;
        result.title = QCoreApplication::translate("HistoryBatchExport", "Batch export finished");
        result.description =
            QCoreApplication::translate("HistoryBatchExport", "Succeeded %1. Failed %2.")
                .arg(exported.succeeded)
                .arg(exported.failed);
        if (exported.outcome == BatchExport::Outcome::Superseded)
            exported.error = QCoreApplication::translate(
                "HistoryBatchExport", "The clipboard changed before the files could be copied");
        if (exported.failed && !exported.error.isEmpty())
            result.description += u'\n' + exported.error;
        deleteLater();
        AdNotificationService::open(std::move(result), m_owner);
    }

    const QPointer<QWidget> m_owner;
    const HistoryBatchExportRequest m_request;
    const ScreenshotPinnedImageSnapshotRequest m_requestPinned;
    const bool m_copyFiles;
    const ScreenshotBatchFileOptions m_options;
    const ScreenshotPinnedRenderPreparation m_renderPreparation;
    BatchExport m_export;
    QPointer<AdMessageHandle> m_loading;
};
} // namespace

void startHistoryImageDrag(ScreenshotPinnedDragExport& drag, HistoryExportEntries entries,
                           PinnedWindowGroupManager& pins,
                           ScreenshotPinnedDragExport::Completion completion,
                           std::function<bool()> canStart, QObject* gesture) {
    const auto count = std::visit([](const auto& items) { return items.size(); }, entries);
    drag.start(
        count,
        [entries = std::move(entries), &pins](QObject& receiver, qsizetype index,
                                              ScreenshotPinnedDragExport::ItemReady ready) {
            auto loaded = [ready = std::move(ready)](ImageEditingRecordSource source) {
                std::shared_ptr<ScreenshotExportArtifact> artifact;
                if (source.error.isEmpty() && source.source.isValid())
                    artifact = std::make_shared<ScreenshotExportArtifact>(std::move(source.source));
                ready(std::move(artifact), std::move(source.error));
            };
            if (const auto* records = std::get_if<QVector<storage::CaptureHistoryRecord>>(&entries))
                return requestImageEditingRecord(receiver, records->at(index), std::move(loaded));
            return requestImageEditingRecord(
                receiver, &pins, std::get<QStringList>(entries).at(index), std::move(loaded));
        },
        std::move(completion), std::move(canStart), gesture);
}

QObject* startHistoryBatchExport(QWidget* owner, HistoryBatchExportRequest request,
                                 ScreenshotPinnedImageSnapshotRequest requestPinned) {
    const auto count =
        std::visit([](const auto& entries) { return entries.size(); }, request.entries);
    if (!owner || count == 0)
        return nullptr;
    return new HistoryBatchExportSession(owner, std::move(request), count,
                                         std::move(requestPinned));
}

} // namespace snow_shot::presentation
