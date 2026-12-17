// SPDX-License-Identifier: GPL-3.0-or-later
#include "screenshotbatchfileexport_p.h"
#include "screenshotexportfiletransfer_p.h"

#include "snow_shot/presentation/screenshotencodingsettings.h"
#include "snow_shot/storage/clipboardfilecache.h"
#include "snow_shot/storage/exportfilename.h"

#include <QApplication>
#include <QScopeGuard>
#include <QTimer>
#include <QUrl>

#include <algorithm>
#include <optional>
#include <utility>

namespace snow_shot::presentation {
namespace {
namespace transfer = screenshot_export_file_transfer;

ScreenshotExportTaskResult fileFailure(QString error, const ScreenshotExportCancellation& cancel) {
    return ScreenshotExportTaskResult::failure(cancel.isCancellationRequested()
                                                   ? ScreenshotExportFailureStage::Cancelled
                                                   : ScreenshotExportFailureStage::File,
                                               std::move(error));
}

ScreenshotExportTaskResult sourceFailure(QString error) {
    return ScreenshotExportTaskResult::failure(ScreenshotExportFailureStage::Source,
                                               std::move(error));
}

QStringList numberedPaths(const QDir& directory, const QString& base, const QStringList& suffixes,
                          int index) {
    Q_ASSERT(!suffixes.isEmpty());
    const auto longest = std::max_element(
        suffixes.begin(), suffixes.end(),
        [](const auto& first, const auto& second) { return first.size() < second.size(); });
    const QString number = QStringLiteral("_%1").arg(index);
    QString stem = storage::composeExportFileName(base, number + *longest);
    stem.chop(longest->size());

    QStringList paths;
    paths.reserve(suffixes.size());
    for (const auto& suffix : suffixes)
        paths.append(directory.filePath(stem + suffix));
    return paths;
}

transfer::Publication publishItem(const QStringList& sources, const QStringList& targets,
                                  const std::function<bool()>& cancelled) {
    // Publish companions before the primary, and roll back the group if a name was taken.
    for (qsizetype i = sources.size(); i-- > 0;) {
        auto publication = transfer::moveExclusive(sources[i], targets[i], cancelled);
        if (publication.success)
            continue;
        for (qsizetype j = i + 1; j < sources.size(); ++j) {
            auto rollback = transfer::moveExclusive(targets[j], sources[j]);
            if (!rollback.success)
                publication = {false, false, std::move(rollback.error)};
        }
        return publication;
    }
    return {true, false, {}};
}

void removeStagedPaths(const QStringList& paths) {
    for (const auto& path : paths) {
        if (QFileInfo(path).isDir())
            QDir(path).removeRecursively();
        else
            QFile::remove(path);
    }
}
} // namespace

struct ScreenshotBatchFileExport::Output {
    std::optional<QTemporaryDir> groupDirectory;
    std::unique_ptr<storage::ClipboardFileCache::ExportDirectory> clipboard;
    QDir directory;
    int nextSuffix = 1;

    ScreenshotExportTaskResult setup(const QString& folder, bool copy, const QString& baseName,
                                     const ScreenshotExportCancellation& cancel) {
        if (baseName.isEmpty() || baseName.contains(u'/') || baseName.contains(u'\\'))
            return fileFailure(
                QCoreApplication::translate("ScreenshotImageFileService",
                                            "The screenshot filename format is invalid"),
                cancel);
        if (copy) {
            QString error;
            clipboard = storage::ClipboardFileCache::shared().createDirectory(&error);
            if (!clipboard)
                return fileFailure(std::move(error), cancel);
            directory.setPath(clipboard->path());
        } else {
            directory.setPath(folder);
        }
        return {};
    }

    ScreenshotExportTaskResult writeItem(const QString& baseName, const File& file,
                                         const ScreenshotExportCancellation& cancel) {
        std::optional<transfer::StagedFile> single;
        QStringList staged;
        const auto cleanup = qScopeGuard([&] {
            if (!single)
                removeStagedPaths(staged);
        });
        const auto cancelled = [&] { return cancel.isCancellationRequested(); };
        for (; nextSuffix < 1000000; ++nextSuffix) {
            if (cancel.isCancellationRequested())
                return fileFailure({}, cancel);
            const auto targets = numberedPaths(directory, baseName, file.suffixes, nextSuffix);
            if (std::any_of(targets.begin(), targets.end(), transfer::pathExists))
                continue;

            if (staged.isEmpty()) {
                const auto name = QFileInfo(targets.first()).fileName();
                QString newPath;
                if (clipboard) {
                    // The cache already owns a private directory until clipboard commit.
                    staged = targets;
                } else if (file.staging == File::Staging::NewOnly) {
                    Q_ASSERT(targets.size() == 1);
                    newPath = transfer::newStagingPath(directory);
                } else if (targets.size() == 1 && file.staging == File::Staging::Image) {
                    single.emplace(directory, name);
                    if (single->path().isEmpty())
                        return fileFailure(single->errorString(), cancel);
                    staged.append(single->path());
                } else {
                    if (!groupDirectory)
                        groupDirectory.emplace(
                            directory.filePath(QStringLiteral(".snow-shot-export-XXXXXX")));
                    if (!groupDirectory->isValid())
                        return fileFailure(groupDirectory->errorString(), cancel);
                    for (const auto& target : targets)
                        staged.append(groupDirectory->filePath(QFileInfo(target).fileName()));
                }
                auto result =
                    file.write(newPath.isEmpty() ? staged.first() : newPath, name, cancel);
                if (!result.succeeded())
                    return result;
                if (!newPath.isEmpty()) {
                    // Take ownership only after the writer successfully claimed the path.
                    single.emplace(std::move(newPath));
                    staged.append(single->path());
                }
            }
            if (cancel.isCancellationRequested())
                return fileFailure({}, cancel);

            if (!clipboard) {
                auto publication = single ? single->publish(targets.first(), cancelled)
                                          : publishItem(staged, targets, cancelled);
                if (!publication.success) {
                    if (!publication.conflict)
                        return fileFailure(std::move(publication.error), cancel);
                    if (staged.size() > 1) {
                        // Companion references can contain the primary filename.
                        removeStagedPaths(staged);
                        staged.clear();
                    }
                    continue;
                }
            }
            staged.clear();
            ++nextSuffix;
            ScreenshotExportTaskResult result;
            result.savedPath = targets.first();
            return result;
        }
        return fileFailure(QCoreApplication::translate("ScreenshotPinnedWindow",
                                                       "No available output filename was found"),
                           cancel);
    }
};

ScreenshotBatchFileOptions ScreenshotBatchFileOptions::fromSettings(bool copy) {
    const storage::ScreenshotSettings settings;
    const auto filename =
        copy ? settings.autoSaveFilenameFormat() : settings.manualSaveFilenameFormat();
    const auto format = copy ? settings.imageFormat() : settings.lastManualSaveFormat();
    return {ScreenshotImageFileService::suggestedBaseName(filename, QDateTime::currentDateTime()),
            ScreenshotImageFileService::formatForKey(format),
            screenshotEncodingOptions(settings),
            {screenshot_pdf::pageSizeForKey(settings.pdfPageSize())}};
}

ScreenshotBatchFileExport::ScreenshotBatchFileExport(
    ScreenshotBatchFileOptions options, qsizetype count,
    ScreenshotClipboardService::PublicationId publication, LoadItem load, Finished finished,
    std::function<bool()> available)
    : m_options(std::move(options)), m_count(count), m_publication(publication),
      m_load(std::move(load)), m_finished(std::move(finished)), m_available(std::move(available)),
      m_queue(ScreenshotExportCoordinator::shared(), this, 1),
      m_output(std::make_shared<Output>()) {}

ScreenshotBatchFileExport::~ScreenshotBatchFileExport() {
    cancel();
}

void ScreenshotBatchFileExport::cancel() {
    m_active = false;
    m_queue.cancel();
    if (m_artifact)
        m_artifact->cancel();
    m_clipboardCommit.cancel();
    ScreenshotClipboardService::cancelPublication(m_publication);
}

void ScreenshotBatchFileExport::start(const QString& directory) {
    if (!continueExport())
        return;
    if (!m_queue.enqueue(
            ScreenshotExportCoordinator::Priority::Foreground,
            [output = m_output, directory, baseName = m_options.baseName,
             copy = m_publication != 0](const auto& cancel) {
                return output->setup(directory, copy, baseName, cancel);
            },
            [this](ScreenshotExportTaskResult result) {
                if (result.succeeded()) {
                    next();
                } else {
                    m_lastError = std::move(result.error);
                    finish();
                }
            })) {
        finish();
    }
}

bool ScreenshotBatchFileExport::continueExport() {
    if (!m_active)
        return false;
    if (m_available && !m_available()) {
        finish(Outcome::Aborted);
        return false;
    }
    if (m_publication && !ScreenshotClipboardService::publicationCurrent(m_publication)) {
        finish(Outcome::Superseded);
        return false;
    }
    return true;
}

void ScreenshotBatchFileExport::next() {
    m_artifact.reset();
    if (!continueExport())
        return;
    if (m_index == m_count) {
        if (m_urls.isEmpty())
            finish();
        else
            publishClipboard();
        return;
    }
    const auto load = m_load;
    load(m_index, [self = QPointer(this)](Item item) {
        if (self)
            self->prepare(std::move(item));
    });
}

void ScreenshotBatchFileExport::prepare(Item item) {
    if (!continueExport())
        return;
    if (auto* file = std::get_if<File>(&item)) {
        write(std::move(*file));
        return;
    }
    if (auto* error = std::get_if<QString>(&item)) {
        recordResult(sourceFailure(std::move(*error)));
        return;
    }
    auto image = std::get<Image>(std::move(item));
    m_artifact = std::move(image.artifact);
    // Keep the artifact alive if a cached writer is delivered inline.
    const auto artifact = m_artifact;
    if (!artifact ||
        !artifact->requestPreparedFileWriter(
            this, m_options.format, m_options.encoding, m_options.pdf,
            [this, available = std::move(image.available)](
                ScreenshotExportArtifact::PreparedFileWriter writer, QString error) {
                if (!continueExport())
                    return;
                if (!writer.write || (available && !available())) {
                    recordResult(sourceFailure(std::move(error)));
                    return;
                }
                write({{u'.' + ScreenshotImageFileService::extension(m_options.format)},
                       writer.workingBytes,
                       [write = std::move(writer.write)](const QString& path, const QString& name,
                                                         const auto& cancel) {
                           auto saved = write(
                               path, name, [&] { return cancel.isCancellationRequested(); }, false);
                           return saved.succeeded() ? ScreenshotExportTaskResult{}
                                                    : fileFailure(std::move(saved.error), cancel);
                       }});
            })) {
        recordResult(sourceFailure({}));
    }
}

void ScreenshotBatchFileExport::write(File file) {
    const qint64 bytes = file.workingBytes;
    if (!m_queue.enqueue(
            ScreenshotExportCoordinator::Priority::Foreground,
            [output = m_output, baseName = m_options.baseName, file = std::move(file)](
                const auto& cancel) { return output->writeItem(baseName, file, cancel); },
            [this](ScreenshotExportTaskResult result) { recordResult(std::move(result)); },
            bytes)) {
        recordResult(ScreenshotExportTaskResult::failure(ScreenshotExportFailureStage::Queue, {}));
    }
}

void ScreenshotBatchFileExport::recordResult(ScreenshotExportTaskResult result) {
    ++m_index;
    const QPointer guard(this);
    if (result.succeeded()) {
        ++m_succeeded;
        if (m_publication) {
            m_urls.append(QUrl::fromLocalFile(result.savedPath));
        } else if (m_succeeded == 1) {
            static_cast<void>(storage::ScreenshotSettings().setLastManualSaveDirectory(
                m_output->directory.path()));
        }
    } else if (!result.error.isEmpty()) {
        m_lastError = std::move(result.error);
    }
    if (guard)
        QTimer::singleShot(0, this, [this] { next(); });
}

void ScreenshotBatchFileExport::publishClipboard() {
    m_clipboardCommit = ScreenshotClipboardService::commitFileUrls(
        QApplication::clipboard(), this, m_urls, m_publication,
        [this](ScreenshotClipboardCommitResult result) {
            if (m_available && !m_available()) {
                finish(Outcome::Aborted);
            } else if (result.superseded) {
                finish(Outcome::Superseded);
            } else if (!result.published()) {
                m_lastError = result.errorString();
                finish(Outcome::ClipboardFailed);
            } else {
                finish();
            }
        },
        [output = m_output] { output->clipboard->retain(); });
    if (!m_clipboardCommit.isValid())
        finish(Outcome::ClipboardFailed);
}

void ScreenshotBatchFileExport::finish(Outcome outcome) {
    cancel();
    const auto succeeded = outcome == Outcome::Completed ? m_succeeded : 0;
    if (auto finished = std::exchange(m_finished, {}))
        finished({outcome, succeeded, m_count - succeeded, std::move(m_lastError)});
}

} // namespace snow_shot::presentation
