#include "snow_shot/presentation/pinnedwindowselectioncontroller.h"
#include "snow_shot/presentation/screenshotpinnedwindow.h"
#include "snow_shot/presentation/screenshotocrtexttransform.h"
#include "snow_shot/presentation/screenshotrecognitionsessioncontroller.h"
#include "snow_shot/storage/settingsadapters.h"
#include "widgets/message.h"
#include "../services/screenshotbatchfileexport_p.h"

#include <QApplication>
#include <QClipboard>
#include <QFileDialog>
#include <QFileInfo>
#include <QMimeData>

#include <algorithm>
#include <limits>
#include <utility>

namespace {
using snow_shot::presentation::ScreenshotBatchFileExport;
using snow_shot::presentation::ScreenshotBatchFileOptions;
QPointer<QObject> activeBatchFileOperation;
} // namespace

class ScreenshotPinnedBatchSaveSession final : public QObject {
  public:
    ScreenshotPinnedBatchSaveSession(ScreenshotPinnedWindow* owner,
                                     const QList<QPointer<ScreenshotPinnedWindow>>& targets,
                                     ScreenshotClipboardService::PublicationId publication = 0)
        : QObject(owner), m_owner(owner), m_ownerId(owner->persistenceId()),
          m_ownerGeneration(owner->m_presentationGeneration), m_copyFiles(publication != 0),
          m_exportOptions(snow_shot::storage::pinnedImageExportOptions()),
          m_export(
              ScreenshotBatchFileOptions::fromSettings(m_copyFiles), targets.size(), publication,
              [this](qsizetype index, ScreenshotBatchFileExport::ItemReady ready) {
                  load(m_targets.at(index), std::move(ready));
              },
              [this](ScreenshotBatchFileExport::Result result) { showResult(std::move(result)); },
              [this] { return ownerValid(); }) {
        activeBatchFileOperation = this;
        m_targets.reserve(targets.size());
        for (const auto& window : targets)
            m_targets.append({window, window ? window->persistenceId() : QString(),
                              window ? window->m_presentationGeneration : 0});
        connect(owner, &ScreenshotPinnedWindow::closingForPersistence, this, [this] {
            m_export.cancel();
            deleteLater();
        });
        setObjectName(QStringLiteral("screenshotPinnedBatchSaveSession"));
    }

    ~ScreenshotPinnedBatchSaveSession() override {
        m_export.cancel();
        releaseDialog();
    }

    void chooseDirectory(snow_shot::presentation::PinnedBatchScope scope) {
        const snow_shot::storage::ScreenshotSettings settings;
        const QString initial = ScreenshotImageFileService::saveDialogDirectory(
            settings.lastManualSaveDirectory(), settings.imageSaveDirectory());
        const QPointer guard(this);
        m_dialogOpen = true;
        m_owner->setProperty("saveDialogOpen", true);
        const QString directory = QFileDialog::getExistingDirectory(
            m_owner,
            scope == snow_shot::presentation::PinnedBatchScope::OrderedSelection
                ? ScreenshotPinnedWindow::tr("Save selected windows")
                : ScreenshotPinnedWindow::tr("Save displayed windows"),
            initial);
        if (!guard)
            return;
        releaseDialog();
        if (guard)
            start(directory);
    }

    void start(const QString& directory = {}) {
        if ((!m_copyFiles && directory.isEmpty()) || !ownerValid() || m_targets.isEmpty()) {
            deleteLater();
            return;
        }
        m_export.start(directory);
    }

  private:
    struct Target {
        QPointer<ScreenshotPinnedWindow> window;
        QString id;
        quint64 generation;
        [[nodiscard]] bool valid() const {
            return window && !window->m_destroying && !window->isClosing() &&
                   window->persistenceId() == id && window->m_presentationGeneration == generation;
        }
    };

    [[nodiscard]] bool ownerValid() const {
        return m_owner && !m_owner->m_destroying && !m_owner->isClosing() &&
               m_owner->persistenceId() == m_ownerId &&
               m_owner->m_presentationGeneration == m_ownerGeneration;
    }

    void releaseDialog() {
        if (!std::exchange(m_dialogOpen, false))
            return;
        if (m_owner && m_owner->persistenceId() == m_ownerId &&
            m_owner->m_presentationGeneration == m_ownerGeneration)
            m_owner->setProperty("saveDialogOpen", false);
    }

    void load(Target target, ScreenshotBatchFileExport::ItemReady ready) {
        if (!target.valid() || target.window->m_printPending ||
            target.window->property("saveDialogOpen").toBool()) {
            ready(ScreenshotPinnedWindow::tr("A pinned window is no longer available to save"));
            return;
        }
        auto* window = target.window.data();
        if (m_copyFiles) {
            auto prepared = [target,
                             ready = std::move(ready)](ScreenshotPinnedImageSnapshot snapshot) {
                if (!target.valid() || !snapshot.error.isEmpty() || !snapshot.source.isValid()) {
                    ready(snapshot.error.isEmpty()
                              ? ScreenshotPinnedWindow::tr("The pinned image could not be prepared")
                              : std::move(snapshot.error));
                    return;
                }
                ready(ScreenshotBatchFileExport::Image{
                    std::make_shared<ScreenshotExportArtifact>(std::move(snapshot.source)),
                    [target] { return target.valid(); }});
            };
            window->requestRenderedImageSnapshot(
                std::move(prepared), ScreenshotPinnedRenderMode::WindowAppearance, m_exportOptions);
            return;
        }
#if SNOW_SHOT_ENABLE_IMAGE_CONVERSION || SNOW_SHOT_ENABLE_LATEX_RECOGNITION ||                     \
    SNOW_SHOT_ENABLE_QR_RECOGNITION || SNOW_SHOT_ENABLE_TABLE_RECOGNITION
        const QPointer guard(this);
        auto recognition = window->m_recognitionSession
                               ? window->m_recognitionSession->fileExportSnapshot()
                               : std::nullopt;
        if (!guard)
            return;
        if (!target.valid()) {
            ready(ScreenshotPinnedWindow::tr("A pinned window is no longer available to save"));
            return;
        }
        if (recognition) {
            ready(recognitionFile(std::move(*recognition)));
            return;
        }
#endif
        auto prepared = [target, ready = std::move(ready)](auto artifact) {
            if (!target.valid() || !artifact) {
                ready(ScreenshotPinnedWindow::tr("The pinned image could not be prepared"));
                return;
            }
            ready(ScreenshotBatchFileExport::Image{std::move(artifact),
                                                   [target] { return target.valid(); }});
        };
        window->requestImageOutputArtifact(std::move(prepared), m_exportOptions);
    }

#if SNOW_SHOT_ENABLE_IMAGE_CONVERSION || SNOW_SHOT_ENABLE_LATEX_RECOGNITION ||                     \
    SNOW_SHOT_ENABLE_QR_RECOGNITION || SNOW_SHOT_ENABLE_TABLE_RECOGNITION
    static ScreenshotBatchFileExport::File
    recognitionFile(ScreenshotRecognitionFileSnapshot snapshot) {
        const QString stem = QStringLiteral("result");
        const QStringList paths = ScreenshotRecognitionFileExport::outputPaths(
            stem + u'.' + ScreenshotRecognitionFileExport::extension(snapshot.kind), snapshot);
        QStringList suffixes;
        suffixes.reserve(paths.size());
        for (const auto& path : paths)
            suffixes.append(QFileInfo(path).fileName().mid(stem.size()));
        return {std::move(suffixes), std::numeric_limits<qint64>::max(),
                [snapshot = std::move(snapshot)](const QString& path, const QString&,
                                                 const auto& cancel) {
                    auto saved = ScreenshotRecognitionFileExport::saveToPath(
                        snapshot, path, false, [&] { return cancel.isCancellationRequested(); });
                    if (saved.succeeded())
                        return ScreenshotExportTaskResult{};
                    return ScreenshotExportTaskResult::failure(
                        saved.wasCancelled ? ScreenshotExportFailureStage::Cancelled
                                           : ScreenshotExportFailureStage::File,
                        std::move(saved.error));
                },
                ScreenshotBatchFileExport::File::Staging::Document};
    }
#endif

    void showResult(ScreenshotBatchFileExport::Result result) {
        deleteLater();
        if (!ownerValid() || result.outcome == ScreenshotBatchFileExport::Outcome::Superseded)
            return;
        adqt::widgets::AdMessage::Request message;
        message.key = QStringLiteral("pinned-batch-save");
        if (result.outcome == ScreenshotBatchFileExport::Outcome::ClipboardFailed) {
            if (result.error.isEmpty())
                result.error =
                    ScreenshotPinnedWindow::tr("The pinned image copy could not be started");
            message.content = ScreenshotPinnedWindow::tr("The pinned image could not be copied: %1")
                                  .arg(result.error);
        } else if (m_copyFiles) {
            message.content = result.failed == 0
                                  ? ScreenshotPinnedWindow::tr("Copied %n file(s)", nullptr,
                                                               int(result.succeeded))
                                  : ScreenshotPinnedWindow::tr("Copied: %1; failed: %2")
                                        .arg(result.succeeded)
                                        .arg(result.failed);
        } else {
            message.content = result.failed == 0
                                  ? ScreenshotPinnedWindow::tr("Saved %n window(s)", nullptr,
                                                               int(result.succeeded))
                                  : ScreenshotPinnedWindow::tr("Saved: %1; failed: %2")
                                        .arg(result.succeeded)
                                        .arg(result.failed);
        }
        if (result.outcome != ScreenshotBatchFileExport::Outcome::ClipboardFailed &&
            !result.error.isEmpty())
            message.content += QLatin1Char('\n') + result.error;
        if (result.failed)
            adqt::widgets::AdMessageService::error(std::move(message), m_owner);
        else
            adqt::widgets::AdMessageService::success(std::move(message), m_owner);
    }

    const QPointer<ScreenshotPinnedWindow> m_owner;
    const QString m_ownerId;
    const quint64 m_ownerGeneration;
    const bool m_copyFiles;
    const snow_shot::storage::PinnedImageExportOptions m_exportOptions;
    QList<Target> m_targets;
    bool m_dialogOpen = false;
    ScreenshotBatchFileExport m_export;
};

bool ScreenshotPinnedWindow::batchSavePending() {
    return !activeBatchFileOperation.isNull();
}

bool ScreenshotPinnedWindow::canStartBatchExport() const {
    return !isClosing() && !m_printPending && !property("saveDialogOpen").toBool() &&
           !batchSavePending();
}

void ScreenshotPinnedWindow::savePinnedWindows(
    const QList<QPointer<ScreenshotPinnedWindow>>& targets,
    snow_shot::presentation::PinnedBatchScope scope) {
    if (canStartBatchExport())
        (new ScreenshotPinnedBatchSaveSession(this, targets))->chooseDirectory(scope);
}

void ScreenshotPinnedWindow::saveDisplayedPinnedWindowsToDirectory(const QString& directory) {
    if (!isClosing() && !batchSavePending())
        (new ScreenshotPinnedBatchSaveSession(this, displayedPinnedWindows()))->start(directory);
}

void ScreenshotPinnedWindow::copyPinnedWindowFiles(
    const QList<QPointer<ScreenshotPinnedWindow>>& targets) {
    if (canStartBatchExport()) {
        const auto publicationId = beginCopyRequest();
        (new ScreenshotPinnedBatchSaveSession(this, targets, publicationId))->start();
    }
}

QString ScreenshotPinnedWindow::batchClipboardText() const {
    if (isClosing() || isLiveWindow())
        return {};
    using snow_shot::presentation::originalOcrText;
    const auto* session = m_recognitionTargetReady ? m_recognitionSession.get() : nullptr;
    if (m_textType == snow_shot::storage::PinnedTextType::TranslationResults) {
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
        if (session)
            return session->cachedCompletedTranslationText();
        if (m_recognitionResults.translatedTextComplete && m_recognitionResults.translatedText)
            return originalOcrText(*m_recognitionResults.translatedText);
#endif
        return {};
    }
    if (m_formattedTextAvailable)
        return m_formattedPlainText;
    const auto result =
        session ? session->cachedTextRecognitionResult() : m_recognitionResults.text;
    return result && result->error.isEmpty() && result->presentation
               ? originalOcrText(*result->presentation)
               : QString{};
}

bool ScreenshotPinnedWindow::hasBatchClipboardText(
    const QList<QPointer<ScreenshotPinnedWindow>>& targets) {
    return std::any_of(targets.cbegin(), targets.cend(),
                       [](const auto& pin) { return pin && !pin->batchClipboardText().isEmpty(); });
}

void ScreenshotPinnedWindow::copyPinnedWindowText(
    const QList<QPointer<ScreenshotPinnedWindow>>& targets) {
    auto* clipboard = QApplication::clipboard();
    if (!clipboard || isClosing())
        return;
    QStringList parts;
    for (const auto& pin : targets) {
        if (pin) {
            const QString text = pin->batchClipboardText();
            if (!text.isEmpty())
                parts.append(text);
        }
    }
    if (!parts.isEmpty()) {
        auto mime = std::make_unique<QMimeData>();
        mime->setText(parts.join(u'\n'));
        publishCopyMime(std::move(mime), beginCopyRequest());
    }
}
