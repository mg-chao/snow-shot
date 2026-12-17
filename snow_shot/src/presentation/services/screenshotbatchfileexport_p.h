// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/screenshotexportartifact.h"

#include <QStringList>
#include <QUrl>

namespace snow_shot::presentation {

struct ScreenshotBatchFileOptions {
    QString baseName;
    ScreenshotImageFileFormat format;
    ScreenshotImageEncodingOptions encoding;
    ScreenshotPdfOptions pdf;

    [[nodiscard]] static ScreenshotBatchFileOptions fromSettings(bool copy);
};

class ScreenshotBatchFileExport final : public QObject {
  public:
    struct File {
        // NewOnly writers claim an unused path and clean up failed writes themselves.
        // Document writers can reference companions by their final names.
        enum class Staging { Image, NewOnly, Document };

        QStringList suffixes;
        qint64 workingBytes = 0;
        std::function<ScreenshotExportTaskResult(const QString& path, const QString& fileName,
                                                 const ScreenshotExportCancellation&)>
            write;
        Staging staging = Staging::Image;
    };
    struct Image {
        std::shared_ptr<ScreenshotExportArtifact> artifact;
        std::function<bool()> available = {};
    };
    using Item = std::variant<File, Image, QString>;
    using ItemReady = std::function<void(Item)>;
    // The loader runs on the GUI thread. It completes once, possibly inline.
    using LoadItem = std::function<void(qsizetype, ItemReady)>;

    enum class Outcome { Completed, ClipboardFailed, Superseded, Aborted };
    struct Result {
        Outcome outcome;
        qsizetype succeeded;
        qsizetype failed;
        QString error;
    };
    using Finished = std::function<void(Result)>;

    ScreenshotBatchFileExport(ScreenshotBatchFileOptions options, qsizetype count,
                              ScreenshotClipboardService::PublicationId publication, LoadItem load,
                              Finished finished, std::function<bool()> available = {});
    ~ScreenshotBatchFileExport() override;

    void start(const QString& directory = {});
    void cancel();

  private:
    struct Output;

    [[nodiscard]] bool continueExport();
    void next();
    void prepare(Item item);
    void write(File file);
    void recordResult(ScreenshotExportTaskResult result);
    void publishClipboard();
    void finish(Outcome outcome = Outcome::Completed);

    const ScreenshotBatchFileOptions m_options;
    const qsizetype m_count;
    const ScreenshotClipboardService::PublicationId m_publication;
    const LoadItem m_load;
    Finished m_finished;
    const std::function<bool()> m_available;
    ScreenshotExportQueue m_queue;
    std::shared_ptr<Output> m_output;
    std::shared_ptr<ScreenshotExportArtifact> m_artifact;
    ScreenshotClipboardCommitHandle m_clipboardCommit;
    QList<QUrl> m_urls;
    QString m_lastError;
    qsizetype m_index = 0;
    qsizetype m_succeeded = 0;
    bool m_active = true;
};

} // namespace snow_shot::presentation
