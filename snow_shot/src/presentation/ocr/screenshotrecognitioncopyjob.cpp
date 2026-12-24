// SPDX-License-Identifier: GPL-3.0-or-later
#include "screenshotrecognitioncopyjob_p.h"

#include "snow_shot/presentation/screenshotocrpresentation.h"
#include "snow_shot/presentation/screenshotocrtexteditingsession.h"
#include "snow_shot/presentation/screenshotrecognitionwindow.h"
#if SNOW_SHOT_ENABLE_IMAGE_CONVERSION
#include "snow_shot/presentation/screenshotimageconversioncontroller.h"
#endif
#include "widgets/message.h"

#include <QApplication>
#include <QClipboard>
#include <QEvent>
#include <QTimer>

using ActionOutcome = ScreenshotActionResult::Outcome;

ScreenshotRecognitionSessionController::CopyJob::CopyJob(Session& owner, Publication id,
                                                         Destination target, Request input)
    : session(owner), publication(id), destination(target), request(std::move(input)) {}

bool ScreenshotRecognitionSessionController::CopyJob::current() const {
    return stage != Stage::Finished && ScreenshotClipboardService::publicationCurrent(publication);
}

bool ScreenshotRecognitionSessionController::detachedForCopy() const {
    return m_copyJob && m_copyJob->detached();
}

bool ScreenshotRecognitionSessionController::detachedCopyProducesImage() const {
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    return detachedForCopy() && !std::holds_alternative<std::monostate>(m_copyJob->request.output);
#else
    return false;
#endif
}

bool ScreenshotRecognitionSessionController::detachedCopyObsolete() const {
    return detachedForCopy() && (!m_copyJob->current() || !m_copyJob->invalidationError.isEmpty());
}

ScreenshotRecognitionSessionController::CopyJob::Request
ScreenshotRecognitionSessionController::CopyJob::snapshot(Session& owner,
                                                          ScreenshotRecognitionCopy intent,
                                                          bool translate, QImage filteredImage,
                                                          QRectF filteredCanvasRect) {
    Request input;
    const bool manual = intent == ScreenshotRecognitionCopy::Result;
    const auto mode = manual ? owner.m_mode : Mode::Text;
    auto* view = owner.content();
    const bool replacing = owner.m_textModelRefresh.has_value();
    if (manual && !replacing && view &&
        (mode == Mode::Text || mode == Mode::Latex || mode == Mode::Qr))
        input.selection = view->textSelectionClipboardMimeData();

    if (mode != Mode::Text) {
        input.source = ToolResult{};
#if SNOW_SHOT_ENABLE_DOCUMENT_RECOGNITION
        if (mode == Mode::Document) {
            auto& tool = std::get<ToolResult>(input.source);
            tool.asFile = snow_shot::storage::ScreenshotSettings().copyImageFileToClipboard();
            if (!tool.asFile && view)
                tool.documentSelection = view->documentSelectionHtml();
        }
#endif
        return input;
    }

    if (manual && !replacing && !input.selection) {
        const auto displayed = owner.displayedTextPresentation();
        if (displayed && displayed->hasTextSelection()) {
            input.selection = std::make_unique<QMimeData>();
            input.selection->setText(displayed->selectedText());
        }
    }
    const auto entry = owner.m_textCache.constFind(owner.m_target.key);
    if (!translate) {
        if (input.selection)
            return input;
        if (!replacing && owner.m_editing && entry != owner.m_textCache.cend() &&
            entry->editingSession) {
            const auto& editor = entry->editingSession;
            const auto& formatting = owner.m_pendingFormatting;
            if (formatting && formatting->editor.lock() == editor &&
                formatting->revision == editor->document()->revision())
                input.source = PendingDraft{editor};
            else
                input.source = Draft{editor->text()};
        } else {
            const snow_shot::storage::TextRecognitionSettings settings;
            input.source = Recognition{settings.defaultFormatting(), settings.defaultPunctuation()};
        }
        return input;
    }

    input.source = Translation{};
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    // A failed provider can leave partial output. A settled selection or manually
    // corrected draft belongs to the user and remains independently copyable.
    if (!replacing && owner.m_translating && entry != owner.m_textCache.cend() &&
        entry->translationResultStatus() != TextCacheEntry::TranslationStatus::Streaming) {
        const auto& editor = entry->translationSession;
        if (input.selection) {
            input.source = Draft{};
            return input;
        }
        // The full-text shortcut ignores a selection, but still copies a visible draft.
        if (owner.m_translationEditorOpen && editor &&
            (editor->canUndo() ||
             entry->translationResultStatus() == TextCacheEntry::TranslationStatus::Completed))
            input.source = Draft{editor->text()};
    }
    const snow_shot::storage::ScreenshotTranslationSettings settings;
    if (auto* translation = std::get_if<Translation>(&input.source)) {
        translation->configuration = settings.configuration();
        if (owner.m_translationService)
            translation->preferences = owner.m_translationService->preferences();
    }
    if (manual && !input.selection && settings.copyTranslationResultsAsImage()) {
        const bool overlay = owner.m_translating ? owner.originalImageTranslationActive()
                                                 : settings.originalImageTranslationEnabled() &&
                                                       !owner.m_target.hasFormattedText();
        if (overlay) {
            if (replacing)
                filteredImage = {};
            input.output = Overlay{
                owner.translationImageSnapshot(std::move(filteredImage), filteredCanvasRect),
                owner.m_displayedPresentation};
        } else {
            input.output = view ? view->translationDocumentStyle()
                                : ScreenshotTranslationDocumentStyle::applicationDefault();
        }
    }
#else
    Q_UNUSED(filteredImage)
    Q_UNUSED(filteredCanvasRect)
#endif
    return input;
}

void ScreenshotRecognitionSessionController::detachForCopy(
    ScreenshotRecognitionCopy intent, bool translate,
    ScreenshotClipboardService::PublicationId publication, QImage filteredImage,
    QRectF filteredCanvasRect) {
    Q_ASSERT(!m_copyJob);
    const bool manual = intent == ScreenshotRecognitionCopy::Result;
    // A new OCR command can retry an earlier failure. A transferred request can still
    // fail synchronously while its view is closing.
    if (!manual || !m_active || m_textModelRefresh)
        m_workflowError.clear();
    m_copyJob = std::make_unique<CopyJob>(
        *this, publication, CopyJob::Destination::CaptureExport,
        CopyJob::snapshot(*this, intent, translate, std::move(filteredImage), filteredCanvasRect));
    const auto copyMode = manual ? m_mode : Mode::Text;
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    if (auto entry = m_textCache.find(m_target.key); entry != m_textCache.end())
        entry->overlayTranslation.placement.reset();
#endif
    qApp->removeEventFilter(this);
    retireContentAttachment();
    m_content.clear();
    m_actions = {};
    if (copyMode != m_mode) {
        // Only an explicit OCR command changes tools. A result copy must keep its provider.
        cancelModelRequests();
        cancelQrRecognition();
#if SNOW_SHOT_ENABLE_IMAGE_CONVERSION
        if (m_conversion->active() && !notifyCallback([this] { m_conversion->deactivate(); }))
            return;
#endif
        m_mode = copyMode;
    }
#if SNOW_SHOT_ENABLE_DOCUMENT_RECOGNITION
    // Opening a file belongs to the closing capture and cannot overlap document recognition.
    if (m_openingDocument)
        cancelModelRecognition(Mode::Document);
#endif
    // Non-text providers still need their active mode through model discovery and parsing.
    // The text pipeline has a dedicated headless path shared with full-text copying.
    m_active = m_mode != Mode::Text;
    if (m_textModelRefresh) {
        // Only the interactive preview needs the old result as a fallback. The full-text
        // copy joins the replacement token or submits the queued refresh itself.
        m_textModelRefresh.reset();
        if (!retirePreviousTextResult())
            return;
    }
    suspendTextPresentation();
}

void ScreenshotRecognitionSessionController::setCopySourceRenderer(
    ScreenshotExportCoordinator::Work render, qint64 workingBytes) {
    Q_ASSERT(detachedForCopy() && m_copyJob->stage == CopyJob::Stage::Detached &&
             !m_target.key.isEmpty() && m_target.image.isNull() && render);
    m_copyJob->request.image = CopyJob::SourceImage{std::move(render), workingBytes};
}

void ScreenshotRecognitionSessionController::CopyJob::renderSource(SourceImage image) {
    stage = Stage::SourceImage;
    imageJob = ScreenshotExportCoordinator::shared().submit(
        this, ScreenshotExportCoordinator::Priority::Foreground, std::move(image.render),
        [this](ScreenshotExportTaskResult result) {
            if (stage != Stage::SourceImage)
                return;
            imageJob = {};
            if (result.failureStage == ScreenshotExportFailureStage::Cancelled) {
                finish({ActionOutcome::Cancelled});
            } else if (!result.succeeded() || result.image.isNull()) {
                deliver({}, QCoreApplication::translate("ScreenshotRecognitionSessionController",
                                                        "Unable to read the selected screenshot"));
            } else {
                session.m_target.image = std::move(result.image);
                stage = Stage::Recognition;
                prepareText();
            }
        },
        image.workingBytes);
    if (!imageJob.isValid())
        deliver({}, QCoreApplication::translate("ScreenshotController",
                                                "The screenshot export queue is full"));
}

void ScreenshotRecognitionSessionController::prepareBackgroundCopy(CopyPrepared prepared) {
    Q_ASSERT(detachedForCopy() && !m_copyJob->prepared && prepared);
    m_copyJob->prepared = std::move(prepared);
    // Measure from capture dismissal, even when the provider was already running.
    QTimer::singleShot(200, Qt::PreciseTimer, m_copyJob.get(), &CopyJob::showBackgroundMessage);
    QTimer::singleShot(0, m_copyJob.get(), &CopyJob::start);
}

bool ScreenshotRecognitionSessionController::CopyJob::processingResult() const {
    if (stage == Stage::Recognition || stage == Stage::ToolResult)
        return session.hasPendingWork(session.m_mode, WorkScope::Recognition);
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    if (stage == Stage::Translation) {
        const auto entry = session.m_textCache.constFind(session.m_target.key);
        return entry != session.m_textCache.cend() && entry->translationJob &&
               entry->translationJob->state() ==
                   snow_shot::translation::TranslationJob::State::Streaming;
    }
#endif
    return false;
}

void ScreenshotRecognitionSessionController::CopyJob::showBackgroundMessage() {
    if (backgroundMessage || !current())
        return;
    if (!processingResult()) {
        // A slow source render or model lookup can postpone the first real request.
        // Recheck the settled state on the next transition, keeping the original deadline.
        if (stage == Stage::SourceImage || stage == Stage::Recognition ||
            stage == Stage::Translation || stage == Stage::ToolResult) {
            connect(&session, &Session::workflowStateChanged, this, &CopyJob::showBackgroundMessage,
                    Qt::ConnectionType(Qt::QueuedConnection | Qt::SingleShotConnection));
        }
        return;
    }
    adqt::widgets::AdMessage::Request message;
    message.type = adqt::widgets::AdMessage::Type::Loading;
    message.durationMs = 0;
    message.content = session.recognitionMessage(request.translation() != nullptr);
    const QPointer<CopyJob> guard(this);
    auto* handle = adqt::widgets::AdMessageService::openOnCursorScreen(std::move(message));
    // Opening a desktop message can synchronously supersede or destroy the job.
    if (guard && current() && processingResult() && handle && handle->isOpen()) {
        backgroundMessage = handle;
        handle->noticeWidget()->installEventFilter(this);
    } else if (handle) {
        handle->close();
    }
}

bool ScreenshotRecognitionSessionController::CopyJob::eventFilter(QObject* watched, QEvent* event) {
    if (event->type() != QEvent::LanguageChange || !backgroundMessage ||
        watched != backgroundMessage->noticeWidget() || !current())
        return false;
    const QPointer<QObject> notice(watched);
    backgroundMessage->setContent(session.recognitionMessage(request.translation() != nullptr));
    return notice.isNull();
}

bool ScreenshotRecognitionSessionController::CopyJob::closeBackgroundMessage() {
    if (!backgroundMessage)
        return true;
    const QPointer<CopyJob> guard(this);
    const auto previous = stage;
    std::exchange(backgroundMessage, {})->close();
    return guard && stage == previous;
}

void ScreenshotRecognitionSessionController::copyFullTextToClipboard(
    FullTextResult result, ScreenshotClipboardService::PublicationId publication,
    std::function<void(bool)> finished) {
    const QPointer<ScreenshotRecognitionSessionController> self(this);
    cancelFullTextCopy();
    if (!self || !ScreenshotClipboardService::publicationCurrent(publication)) {
        if (finished)
            finished(false);
        return;
    }
    CopyJob::Request request;
    if (result == FullTextResult::Translation)
        request.source = CopyJob::Translation{};
    m_copyJob = std::make_unique<CopyJob>(*this, publication, CopyJob::Destination::Clipboard,
                                          std::move(request));
    m_copyJob->published = std::move(finished);
    m_copyJob->start();
}

void ScreenshotRecognitionSessionController::CopyJob::invalidateProvider(QString error) {
    // Rendering owns a completed snapshot and no longer depends on the provider.
    if (stage == Stage::Rendering || stage == Stage::Finished)
        return;
    // Teardown can change settings before the host has installed its completion callback.
    invalidationError = std::move(error);
    if (stage != Stage::Detached)
        finish({ActionOutcome::Failed, invalidationError});
}

void ScreenshotRecognitionSessionController::CopyJob::start() {
    if (!current()) {
        finish({ActionOutcome::Superseded});
        return;
    }
    if (!invalidationError.isEmpty()) {
        finish({ActionOutcome::Failed, invalidationError});
        return;
    }
    ScreenshotClipboardService::observePublication(publication, this,
                                                   [this] { finish({ActionOutcome::Superseded}); });
    if (std::holds_alternative<ToolResult>(request.source)) {
        stage = Stage::ToolResult;
        // A provider may clear its token before updating its cache and reporting an
        // error. Inspect the settled result after its callback returns.
        connect(&session, &Session::workflowStateChanged, this, &CopyJob::prepareToolResult,
                Qt::QueuedConnection);
        connect(&session, &Session::recognitionResultsChanged, this, &CopyJob::prepareToolResult,
                Qt::QueuedConnection);
        prepareToolResult();
        return;
    }
    if (!request.translation() && request.selection) {
        deliver(std::move(request.selection));
        return;
    }
    if (auto* draft = std::get_if<Draft>(&request.source)) {
        textReady(std::move(draft->text));
        return;
    }
    if (const auto* pending = std::get_if<PendingDraft>(&request.source)) {
        prepareEditor(*pending);
        return;
    }

    if (request.image) {
        renderSource(std::move(*request.image));
        return;
    }
    stage = Stage::Recognition;
    const QPointer<CopyJob> guard(this);
    if (session.m_textRequestToken) {
        if (!session.notify(&Session::hideModelDownloadMessage) || !guard)
            return;
        if (session.m_active && session.m_mode == Mode::Text && session.m_actions.hideLoading &&
            (!session.notifyCallback(session.m_actions.hideLoading) || !guard))
            return;
    }
    prepareText();
    if (guard && stage != Stage::Finished && session.m_actions.setFullTextCopyMessage) {
        fullTextCopyMessageShown = true;
        session.notifyCallback(session.m_actions.setFullTextCopyMessage,
                               QCoreApplication::translate("ScreenshotRecognitionSessionController",
                                                           "Preparing text to copy…"));
    }
}

void ScreenshotRecognitionSessionController::CopyJob::prepareEditor(const PendingDraft& draft) {
    stage = Stage::Formatting;
    const auto pending = session.m_paragraphPreparations.value(session.m_target.key);
    // The formatter may already have finished during teardown. Join only its existing
    // callback, never enqueue new paragraph work for a resolved editor.
    if (!session.m_pendingFormatting || !pending || pending->result) {
        textReady(draft.editor->text());
        return;
    }
    pending->waiting.push_back(
        [guard = QPointer<CopyJob>(this), editor = draft.editor](const auto&) {
            if (guard)
                guard->textReady(editor->text());
        });
}

bool ScreenshotRecognitionSessionController::waitingForFullTextRecognition() const {
    return m_copyJob && m_copyJob->stage == CopyJob::Stage::Recognition;
}

void ScreenshotRecognitionSessionController::CopyJob::prepareText() {
    if (stage != Stage::Recognition)
        return;
    if (!current()) {
        finish({ActionOutcome::Superseded});
        return;
    }
    const auto entry = session.m_textCache.constFind(session.m_target.key);
    if (entry == session.m_textCache.cend()) {
        if (session.m_textRequestToken && session.m_recognition) {
            static_cast<void>(session.m_recognition->reprioritize(
                session.m_textRequestToken, ScreenshotOcrRequestPriority::Interactive));
        } else if (detached() && !session.m_workflowError.isEmpty()) {
            finish({ActionOutcome::Failed, session.m_workflowError});
        } else if (!session.hasTarget() || !session.m_recognition) {
            finish({ActionOutcome::Failed,
                    QCoreApplication::translate("ScreenshotRecognitionSessionController",
                                                "Text recognition failed")});
        } else if (!screenshotOcrImageWithinPixelLimit(session.m_target.image.size())) {
            finish({ActionOutcome::Failed,
                    QCoreApplication::translate(
                        "ScreenshotRecognitionSessionController",
                        "Text recognition is unavailable for screenshots larger than 4K")});
        } else {
            session.startTextRecognition(ScreenshotOcrRequestPriority::Interactive);
        }
        return;
    }
    if (entry->editingSession->originalText().trimmed().isEmpty()) {
        textReady({});
    } else if (request.translation()) {
        session.prepareFullTextTranslation();
    } else {
        stage = Stage::Formatting;
        if (!closeBackgroundMessage())
            return;
        if (!session.prepareSourceText([guard = QPointer<CopyJob>(this)](QString text) {
                if (guard)
                    guard->textReady(std::move(text));
            }))
            finish({ActionOutcome::Failed, session.clipboardUnavailableMessage()});
    }
}

void ScreenshotRecognitionSessionController::CopyJob::prepareToolResult() {
    if (stage != Stage::ToolResult)
        return;
    if (!current()) {
        finish({ActionOutcome::Superseded});
        return;
    }
    if (session.busy(session.m_mode))
        return;
    if (!closeBackgroundMessage())
        return;
#if SNOW_SHOT_ENABLE_IMAGE_CONVERSION
    if (session.conversionModeActive() &&
        session.m_conversion->state() != ScreenshotImageConversionController::State::Completed) {
        deliver({}, session.m_conversion->error());
        return;
    }
#endif
#if SNOW_SHOT_ENABLE_DOCUMENT_RECOGNITION
    if (session.m_mode == Mode::Document) {
        const auto& tool = std::get<ToolResult>(request.source);
        ScreenshotDocumentCopyRequest document{session.cachedDocument(session.m_target.key),
                                               tool.documentSelection, tool.asFile};
        if (!document.document || document.document->html.trimmed().isEmpty()) {
            deliver({}, session.m_workflowError);
            return;
        }
        stage = Stage::Rendering;
        imageJob = document.start(
            this, [this](auto mime, QString error) { deliver(std::move(mime), std::move(error)); });
        if (!imageJob.isValid())
            deliver({}, session.clipboardUnavailableMessage());
        return;
    }
#endif
    const QPointer<CopyJob> guard(this);
    auto mime = session.recognitionClipboardMimeData();
    if (!guard)
        return;
    if (!mime) {
        deliver({}, session.m_workflowError);
        return;
    }
    // A selected source span can consist entirely of whitespace, including a LaTeX CRLF.
    // Only an unselected plain-text result needs the empty-result check.
    if (request.selection)
        deliver(std::move(request.selection));
    else if (mime->hasText() && mime->formats().size() == 1 && mime->text().trimmed().isEmpty())
        deliver({});
    else
        deliver(std::move(mime));
}

void ScreenshotRecognitionSessionController::CopyJob::textReady(QString text) {
    if (!closeBackgroundMessage())
        return;
    if (!current()) {
        finish({ActionOutcome::Superseded});
        return;
    }
    if (!detached()) {
        publish(std::move(text));
        return;
    }
    if (request.selection) {
        deliver(std::move(request.selection));
        return;
    }
    if (text.trimmed().isEmpty()) {
        deliver({});
        return;
    }
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    if (auto* overlay = std::get_if<Overlay>(&request.output)) {
        const auto entry = session.m_textCache.constFind(session.m_target.key);
        if (entry == session.m_textCache.cend() || !entry->overlayTranslation.presentation) {
            deliver({}, QCoreApplication::translate("ScreenshotRecognitionSessionController",
                                                    "Could not render the translation image"));
            return;
        }
        const auto& layout = entry->overlayTranslation.presentation;
        auto& snapshot = overlay->snapshot;
        if (overlay->filteredPresentation.lock() != layout) {
            snapshot.filteredImage = {};
            snapshot.filteredCanvasRect = {};
        }
        snapshot.lines = layout->lines;
        snapshot.translationSpace = layout->translationSpace;
        snapshot.translationPlacement.emplace(snapshot.image, snapshot.canvasRect, snapshot.lines);
        snapshot.colorCache = layout->colorCache;
        renderImage(TranslationImageCopy::fromOverlay(std::move(snapshot)));
        return;
    }
    if (const auto* style = std::get_if<ScreenshotTranslationDocumentStyle>(&request.output)) {
        const qint64 textBytes = text.size() * static_cast<qint64>(sizeof(QChar));
        renderImage({[style = *style, text = std::move(text),
                      textBytes](const ScreenshotExportCancellation& cancellation) {
                         ScreenshotExportTaskResult result;
                         if (!cancellation.isCancellationRequested())
                             result.image = style.render(text, [&](qint64 bytes) {
                                 return !cancellation.isCancellationRequested() &&
                                        cancellation.reserveWorkingBytes(textBytes + bytes);
                             });
                         if (result.image.isNull())
                             return ScreenshotExportTaskResult::failure(
                                 ScreenshotExportFailureStage::Render, {});
                         return result;
                     },
                     textBytes});
        return;
    }
#endif
    auto mime = std::make_unique<QMimeData>();
    mime->setText(std::move(text));
    deliver(std::move(mime));
}

ScreenshotRecognitionSessionController::TranslationImageCopy
ScreenshotRecognitionSessionController::TranslationImageCopy::fromOverlay(
    ScreenshotRecognitionImageSnapshot snapshot) {
    const auto bytes = snapshot.image.sizeInBytes();
    return {[snapshot = std::move(snapshot)](const ScreenshotExportCancellation& cancellation) {
                ScreenshotExportTaskResult result;
                result.image = renderScreenshotRecognitionImage(
                    snapshot, [&] { return cancellation.isCancellationRequested(); });
                return result;
            },
            bytes};
}

ScreenshotExportJobHandle
ScreenshotRecognitionSessionController::TranslationImageCopy::start(QObject* receiver,
                                                                    CopyPrepared prepared) && {
    return ScreenshotExportCoordinator::shared().submit(
        receiver, ScreenshotExportCoordinator::Priority::Foreground, std::move(render),
        [prepared = std::move(prepared)](ScreenshotExportTaskResult result) {
            if (!result.succeeded() || result.image.isNull()) {
                prepared({}, QCoreApplication::translate("ScreenshotRecognitionSessionController",
                                                         "Could not render the translation image"));
                return;
            }
            auto mime = std::make_unique<QMimeData>();
            mime->setImageData(result.image);
            prepared(std::move(mime), {});
        },
        workingBytes);
}

void ScreenshotRecognitionSessionController::CopyJob::renderImage(TranslationImageCopy image) {
    stage = Stage::Rendering;
    imageJob = std::move(image).start(this, [this](auto mime, QString error) {
        imageJob = {};
        deliver(std::move(mime), std::move(error));
    });
    if (!imageJob.isValid())
        deliver({}, QCoreApplication::translate("ScreenshotRecognitionSessionController",
                                                "Could not render the translation image"));
}

void ScreenshotRecognitionSessionController::CopyJob::deliver(std::unique_ptr<QMimeData> mime,
                                                              QString error) {
    const auto outcome = mime ? ActionOutcome::Succeeded : ActionOutcome::Failed;
    finish({outcome, std::move(error)}, std::move(mime));
}

void ScreenshotRecognitionSessionController::CopyJob::publish(QString text) {
    stage = Stage::Publishing;
    auto mime = std::make_unique<QMimeData>();
    mime->setText(std::move(text));
    const QPointer<CopyJob> guard(this);
    auto handle = ScreenshotClipboardService::publishMimeData(
        QApplication::clipboard(), this, std::move(mime), publication,
        [this](const ScreenshotClipboardCommitResult& result) {
            finish(ScreenshotActionResult::fromClipboard(result));
        });
    if (!guard)
        handle.cancel();
    else if (!handle.isValid())
        finish({ActionOutcome::Failed, ScreenshotClipboardCommitResult::writeFailureMessage()});
    else
        commit = std::move(handle);
}

void ScreenshotRecognitionSessionController::cancelFullTextCopy() {
    if (!m_copyJob || m_copyJob->stage == CopyJob::Stage::Finished)
        return;
    ScreenshotClipboardService::cancelPublication(m_copyJob->publication);
    m_copyJob->finish({ActionOutcome::Cancelled});
}

bool ScreenshotRecognitionSessionController::CopyJob::finish(ScreenshotActionResult result,
                                                             std::unique_ptr<QMimeData> mime) {
    if (stage == Stage::Finished)
        return true;
    if (stage != Stage::Publishing && result.outcome != ActionOutcome::Cancelled && !current()) {
        result = {ActionOutcome::Superseded};
        mime.reset();
    }
    stage = Stage::Finished;
    std::exchange(imageJob, {}).cancel();
    std::exchange(commit, {}).cancel();
    if (!closeBackgroundMessage())
        return false;
    if (session.m_destroying)
        return true;
    const QPointer<Session> owner(&session);
    if (detached()) {
        // This session has no other consumer. Release provider work immediately, even if
        // the host defers deletion until the event loop returns.
        auto ready = std::move(prepared);
        if (result.outcome == ActionOutcome::Superseded || !invalidationError.isEmpty()) {
            session.cancelOutstandingRequests();
#if SNOW_SHOT_ENABLE_IMAGE_CONVERSION
            if (owner && owner->m_conversion->active())
                owner->m_conversion->deactivate();
#endif
        }
        if (owner && ready)
            ready(std::move(mime), std::move(result.detail));
        return !owner.isNull();
    }

    // Retire before UI callbacks. They can synchronously start a new copy.
    auto retired = std::move(session.m_copyJob);
    if (fullTextCopyMessageShown && session.m_actions.setFullTextCopyMessage &&
        !session.notifyCallback(session.m_actions.setFullTextCopyMessage, QString{}))
        return false;
    if (result.outcome == ActionOutcome::Failed && !result.detail.isEmpty() &&
        !session.showStatus(result.detail, true))
        return false;
    if (published)
        published(result.succeeded());
    return !owner.isNull();
}
