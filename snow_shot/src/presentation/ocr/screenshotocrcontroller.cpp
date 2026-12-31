#include "snow_shot/presentation/screenshotocrcontroller.h"
#include "snow_shot/presentation/screenshotclipboardcontent.h"
#include "snow_shot/presentation/screenshotclipboardservice.h"
#include "snow_shot/presentation/screenshotdocumentformatting.h"
#include <QTextDocument>

#include "snow_shot/app/editionfeatures.h"

#include "snow_shot/presentation/screenshotcapturestate.h"
#include "snow_shot/presentation/screenshotdisplaysession.h"
#include "snow_shot/presentation/screenshotgeometry.h"
#include "snow_shot/presentation/screenshotocrpresentation.h"
#include "snow_shot/presentation/screenshotrecognitionsessioncontroller.h"
#include "screenshotrecognitiontoolbaractions.h"
#include "snow_shot/presentation/screenshotrecognitionwindow.h"
#include "snow_shot/presentation/screenshotoverlaycoordinator.h"
#include "snow_shot/presentation/screenshotoverlaywindow.h"
#include "snow_shot/presentation/screenshotselectionmodel.h"
#include "snow_shot/presentation/screenshotsourceimagecomposer.h"
#include "snow_shot/presentation/screenshottableeditor.h"
#include "snow_shot/presentation/screenshottoolbarwindow.h"

#include "theme/theme_manager.h"

#include "snow_draw_qt/snow_canvas_widget.h"

#include "snow_shot/diagnostics/diagnostics.h"
#include <QElapsedTimer>
#include <QApplication>
#include <QClipboard>
#include <QDesktopServices>
#include <QMimeData>
#include <QScreen>
#include <QTimer>
#include <QUrl>

#include <utility>

namespace {
constexpr auto kRecognitionMessageKey = "screenshot-ocr-recognition";
constexpr auto kModelDownloadMessageKey = "screenshot-ocr-model-download";
constexpr auto kStatusMessageKey = "screenshot-ocr-status";

QRect recognitionGeometryForDisplay(const ScreenshotGeometryMapper& geometry,
                                    const CapturedDisplayModel& display,
                                    const QRectF& canvasSelection) {
    const QRectF canvasRect = ScreenshotGeometryMapper::displayCanvasRect(display);
    if (!canvasRect.isValid() || canvasRect.isEmpty() || !display.logicalRect.isValid() ||
        display.logicalRect.isEmpty() || !canvasSelection.isValid() || canvasSelection.isEmpty()) {
        return {};
    }
    return QRectF(geometry.logicalPositionForCanvasPoint(display, canvasSelection.topLeft()),
                  geometry.logicalPositionForCanvasPoint(display, canvasSelection.bottomRight()))
        .normalized()
        .toAlignedRect();
}
} // namespace

ScreenshotOcrController::ScreenshotOcrController(ScreenshotOcrControllerContext context,
                                                 QObject* parent)
    : QObject(parent), m_context(std::move(context)),
      m_messages(std::make_unique<ScreenshotMessageService>(
          m_context.displaySession, m_context.geometry, m_context.selection,
          [this]() { return m_context.overlayCoordinator.toolbar(); })) {
    createSession();
}

void ScreenshotOcrController::createSession() {
    const auto toolbarPalette = [this]() -> ScreenshotToolPalette* {
        const auto* toolbar = m_context.overlayCoordinator.toolbar();
        return toolbar ? toolbar->palette() : nullptr;
    };
    auto actions = makeScreenshotRecognitionToolbarActions(toolbarPalette);
    actions.ensureContent = [this]() -> ScreenshotRecognitionWindow* {
        if (m_context.captureState.presentationSuppressed)
            return nullptr;
        return ensureRecognitionWindow() ? m_recognitionWindow.get() : nullptr;
    };
    actions.applyOcrBackground = [this](std::shared_ptr<ScreenshotOcrPresentation> presentation) {
        applyOcrBackgroundToOverlays(presentation);
    };
    // The overlay displays formatted text itself. Suppress the standalone view fallback.
    actions.applyFormattedText = [](std::shared_ptr<QTextDocument>) {};
    actions.clearOcrBackground = [this]() { clearOcrBackgroundFromOverlays(); };
    // The capture interaction owns the active tool, including the two text modes.
    actions.setRecognitionTextState = [this, toolbarPalette](const auto& text) {
        if (text.translating() && m_active && m_mode == Mode::Text &&
            m_context.interaction.activeTool() == ScreenshotActiveTool::Ocr) {
            m_context.commitTool(ScreenshotActiveTool::TextTranslation);
        }
        if (auto* palette = toolbarPalette())
            palette->setRecognitionTextState(text);
    };
    actions.setRecognitionProgress =
        [toolbarPalette](const ScreenshotRecognitionProgress& progress) {
            if (auto* palette = toolbarPalette())
                palette->setRecognitionProgress(progress);
        };
    actions.hideLoading = [this]() {
        m_messages->destroy(QString::fromLatin1(kRecognitionMessageKey));
    };
    actions.showStatus = [this](const QString& message, bool error) { showStatus(message, error); };
    actions.translationSettingsOwner = [this]() -> QWidget* {
        const QRectF selection = m_context.selection.normalizedSelection();
        const CapturedDisplayModel* display =
            m_context.geometry.displayForCanvasPoint(m_context.displaySession, selection.center());
        if (display == nullptr) {
            display = m_context.geometry.displayForCanvasRect(m_context.displaySession, selection);
        }
        return m_context.displaySession.overlayForDisplay(display);
    };
    actions.showModelDownload = [this](const QString& message) {
        if (m_context.captureState.presentationSuppressed)
            return;
        m_messages->loading(QString::fromLatin1(kModelDownloadMessageKey), message, {},
                            m_recognitionWindow.get());
    };
    actions.showRecognition = [this](const QString& message) {
        if (m_context.captureState.presentationSuppressed)
            return;
        m_messages->loading(QString::fromLatin1(kRecognitionMessageKey), message, {},
                            m_recognitionWindow.get());
    };
    actions.hideModelDownload = [this]() {
        m_messages->destroy(QString::fromLatin1(kModelDownloadMessageKey));
    };
    actions.ocrBackgroundColor = [this]() {
        if (m_recognitionWindow) {
            const auto theme =
                adqt::theme::ThemeManager::instance().resolveTheme(m_recognitionWindow.get());
            return theme.colorBgContainer.isValid() ? theme.colorBgContainer : QColor(Qt::white);
        }
        return QColor(Qt::white);
    };
    actions.applyOcrBackgroundImage =
        [this](std::shared_ptr<ScreenshotOcrPresentation> presentation, QImage filteredImage,
               QRectF filteredImageCanvasRect) {
            applyOcrBackgroundToOverlays(presentation, std::move(filteredImage),
                                         filteredImageCanvasRect);
        };
    actions.updateOcrLines = [this](const auto&, const QVector<int>& indices,
                                    ScreenshotOcrLineChange) {
        if (m_recognitionWindow)
            m_recognitionWindow->refreshOcrLines(indices);
    };
    actions.setShowOriginalImage = [this, toolbarPalette](bool show) {
        if (auto* palette = toolbarPalette())
            palette->setShowOriginalImage(show);
        m_context.displaySession.forEachOverlay(
            [show](qsizetype, ScreenshotOverlayWindow* overlay) {
                if (overlay != nullptr) {
                    overlay->setScreenshotOcrVisible(!show);
                }
            });
    };
    actions.translationCopySnapshot =
        [this]() -> std::optional<ScreenshotRecognitionImageSnapshot> {
        if (!m_recognitionWindow)
            return {};
        return m_session->translationImageSnapshot(m_filteredImage, m_filteredCanvasRect);
    };
    actions.translationSettingsModality = Qt::ApplicationModal;
    actions.requestCopy = [this](ScreenshotRecognitionCopy intent) {
        if (intent == ScreenshotRecognitionCopy::Result)
            return m_context.copyResultAndEndCapture && m_context.copyResultAndEndCapture();
        return copyRecognitionToClipboard(intent);
    };

    m_session = std::make_unique<ScreenshotRecognitionSessionController>(
        &m_context.recognition, m_context.qrRecognition, m_context.tableRecognition,
        std::move(actions), this);
    connect(m_session.get(), &ScreenshotRecognitionSessionController::textEditingChanged, this,
            &ScreenshotOcrController::textEditingChanged);
    connect(m_session.get(), &ScreenshotRecognitionSessionController::textResultChanged, this,
            &ScreenshotOcrController::textResultChanged);
    connect(m_session.get(), &ScreenshotRecognitionSessionController::textDraftChanged, this,
            &ScreenshotOcrController::textDraftChanged);
    connect(m_session.get(), &ScreenshotRecognitionSessionController::workflowStateChanged, this,
            &ScreenshotOcrController::workflowStateChanged);
    connect(m_session.get(), &ScreenshotRecognitionSessionController::recognitionResultsChanged,
            this, &ScreenshotOcrController::workflowStateChanged);
}

ScreenshotOcrController::~ScreenshotOcrController() {
    invalidateSession();
}

std::optional<ScreenshotRecognitionImageSnapshot> ScreenshotOcrController::imageSnapshot() const {
    if (!m_active || !m_recognitionWindow)
        return std::nullopt;
    return m_session->imageExportSnapshot(m_session->targetImage(currentCacheKey()),
                                          QRectF(m_context.selection.pixelSelection()),
                                          m_filteredImage, m_filteredCanvasRect);
}

bool ScreenshotOcrController::active() const {
    return m_active;
}

bool ScreenshotOcrController::ownsTextEditorInput(const QWidget* widget) const {
    return m_active && m_mode == Mode::Text && editing() && m_recognitionWindow && widget &&
           m_recognitionWindow->isAncestorOf(widget);
}

ScreenshotOcrController::Mode ScreenshotOcrController::mode() const {
    return m_mode;
}

bool ScreenshotOcrController::tableModeActive() const {
    return m_session->tableModeActive();
}

bool ScreenshotOcrController::latexModeActive() const {
    return m_session->active() && m_session->mode() == Mode::Latex;
}

bool ScreenshotOcrController::qrModeActive() const {
    return m_session->qrModeActive();
}

void ScreenshotOcrController::setRecognitionModel(const QString& selection) {
    m_session->setRecognitionModel(selection);
}

QString ScreenshotOcrController::currentCacheKey() const {
    const QRect selection = m_context.selection.pixelSelection();
    return QStringLiteral("%1:%2,%3,%4,%5")
        .arg(m_context.captureState.sessionId)
        .arg(selection.x())
        .arg(selection.y())
        .arg(selection.width())
        .arg(selection.height());
}

ScreenshotRecognitionTarget ScreenshotOcrController::selectionTarget(const QString& key,
                                                                     QImage image) const {
    return {key, std::move(image), QRectF(m_context.selection.pixelSelection()),
            key == m_importedTargetKey ? m_importedFormattedDocument : nullptr,
            key == m_importedTargetKey ? m_importedPlainText : QString()};
}

std::unique_ptr<ScreenshotRecognitionSessionController>
ScreenshotOcrController::takeCopySession(ScreenshotRecognitionCopy intent, bool translate,
                                         ScreenshotClipboardService::PublicationId publication,
                                         QString& error) {
    const auto key = currentCacheKey();
    const bool manual = intent == ScreenshotRecognitionCopy::Result;
    if (m_session->hasTarget(key)) {
        const QPointer<ScreenshotOcrController> self(this);
        const auto activation = m_activationId;
        if (manual && m_session->tableModeActive() && m_recognitionWindow)
            m_recognitionWindow->commitActiveTableEdit();
        if (!self || activation != m_activationId)
            return {};
        auto background = std::move(m_session);
        disconnect(background.get(), nullptr, this, nullptr);
        createSession();
        background->setParent(nullptr);
        background->detachForCopy(intent, translate, publication, m_filteredImage,
                                  m_filteredCanvasRect);
        return background;
    }
    if (manual) {
        error = tr("Unable to read the selected screenshot");
        return {};
    }

    const auto selection = m_context.selection.pixelSelection();
    auto source = snapshotScreenshotSourceSelection(m_context.displaySession, selection);
    if (!source.spec.isValid() || source.layers.isEmpty()) {
        error = tr("Unable to read the selected screenshot");
        return {};
    }
    if (!screenshotOcrImageWithinPixelLimit(source.spec.pixelSize)) {
        error = QCoreApplication::translate(
            "ScreenshotRecognitionSessionController",
            "Text recognition is unavailable for screenshots larger than 4K");
        return {};
    }
    auto background = std::make_unique<ScreenshotRecognitionSessionController>(
        &m_context.recognition, nullptr, m_context.tableRecognition,
        ScreenshotRecognitionSessionActions{});
    background->setTarget(selectionTarget(key, {}));
    background->reuseCachedTextFrom(*m_session);
    background->detachForCopy(intent, translate, publication);

    const auto pixels = source.spec.pixelSize;
    const qint64 rasterBytes = qint64(pixels.width()) * pixels.height() * 4;
    background->setCopySourceRenderer(
        [source = std::move(source)](const ScreenshotExportCancellation& cancellation) {
            if (cancellation.isCancellationRequested())
                return ScreenshotExportTaskResult::failure(ScreenshotExportFailureStage::Cancelled,
                                                           {});
            ScreenshotExportTaskResult result;
            result.image = source.render();
            return result;
        },
        rasterBytes);
    return background;
}

void ScreenshotOcrController::activate(ScreenshotActiveTool tool) {
    const auto mode = recognitionModeForTool(tool);
    if (m_context.interaction.inactive() || !mode ||
        !snow_shot::app::editionRecognitionModeAvailable(static_cast<int>(*mode)) ||
        (tool == ScreenshotActiveTool::TextTranslation &&
         !snow_shot::app::edition::textTranslation))
        return;
    const QRect selection = m_context.selection.pixelSelection();
    if (selection.width() < 1 || selection.height() < 1) {
        showStatus(tr("Select an area to recognize"), false);
        return;
    }

    const auto key = currentCacheKey();
    const auto activation = ++m_activationId;
    const auto current = [self = QPointer(this), activation] {
        return self && activation == self->m_activationId;
    };
    if (!current())
        return;
    if (!m_active) {
        m_previousTool = m_context.interaction.activeTool();
        m_canvasStates.clear();
        m_context.displaySession.forEachOverlay(
            [this](qsizetype, ScreenshotOverlayWindow* overlay) {
                if (overlay == nullptr || overlay->canvas() == nullptr) {
                    return;
                }
                SnowCanvasWidget* canvas = overlay->canvas();
                m_canvasStates.push_back(
                    {canvas, canvas->canvasContentVisible(), canvas->interactionEnabled()});
                canvas->setInteractionEnabled(false);
                canvas->setCanvasContentVisible(false);
            });
        m_active = true;
        m_context.captureState.sessionState = ScreenshotSessionState::Editing;
        m_context.hideColorPicker();
        if (!current())
            return;
    }

    m_mode = *mode;
    clearOcrBackgroundFromOverlays();
    const bool ready = m_context.captureState.presentationSuppressed || ensureRecognitionWindow();
    // Showing the recognition window can synchronously cancel capture or switch tools.
    // In either case the newer transition owns both the tool and the window.
    if (!current())
        return;
    if (!ready || currentCacheKey() != key) {
        restorePreviousToolAfterFailure();
        return;
    }
    if (m_recognitionWindow) {
        m_recognitionWindow->clearOcrPresentation();
        m_recognitionWindow->clearTableSession();
        m_recognitionWindow->clearQrContents();
    }
    QElapsedTimer composition;
    composition.start();
    auto image = m_session->targetImage(key);
    if (image.isNull())
        image = composeScreenshotSourceSelection(m_context.displaySession, selection);
    auto target = selectionTarget(key, std::move(image));
    if (m_mode == Mode::Table) {
        snow_shot::diagnostics::logEvent(QStringLiteral("snow_shot.capture"),
                                         QStringLiteral("table.source_prepared"),
                                         {{QStringLiteral("composition_ms"), composition.elapsed()},
                                          {QStringLiteral("width"), target.image.width()},
                                          {QStringLiteral("height"), target.image.height()}});
    }
    if (!target.isValid()) {
        showStatus(tr("Unable to read the selected screenshot"), true);
        if (current())
            restorePreviousToolAfterFailure();
        return;
    }

    // OCR and translation share a session mode, but the requested tool stays distinct.
    if (!current())
        return;
    m_context.commitTool(tool);
    if (!current())
        return;
    m_session->setTarget(std::move(target));
    if (current())
        m_session->activate(*mode);
}

bool ScreenshotOcrController::copyRecognitionToClipboard(ScreenshotRecognitionCopy intent) {
    const auto displayed = m_session->displayedTextPresentation();
    return m_active && m_session->copyToClipboard(intent, displayed.get());
}

void ScreenshotOcrController::mergeTableSelection() {
    m_session->mergeTableSelection();
}

void ScreenshotOcrController::splitTableSelection() {
    m_session->splitTableSelection();
}

void ScreenshotOcrController::resetTable() {
    m_session->resetTable();
}

bool ScreenshotOcrController::openDocumentFile(std::function<void()> opened) {
    return m_session->openDocumentFile(std::move(opened));
}

bool ScreenshotOcrController::openSpreadsheetFile() {
    return m_session->openSpreadsheetFile();
}

void ScreenshotOcrController::undoTableEdit() {
    m_session->undoTableEdit();
}

void ScreenshotOcrController::redoTableEdit() {
    m_session->redoTableEdit();
}

void ScreenshotOcrController::undoTextEdit() {
    m_session->undoTextEdit();
}

void ScreenshotOcrController::redoTextEdit() {
    m_session->redoTextEdit();
}

void ScreenshotOcrController::setShowOriginalImage(bool show) {
    m_session->setShowOriginalImage(show);
}

void ScreenshotOcrController::beginTextEditing() {
    m_session->beginTextEditing();
}

void ScreenshotOcrController::toggleTextEditing() {
    m_session->toggleTextEditing();
}

void ScreenshotOcrController::beginTextTranslation() {
    m_session->beginTextTranslation();
}

void ScreenshotOcrController::endTextTranslation() {
    m_session->endTextTranslation();
}

void ScreenshotOcrController::openTranslationSettings() {
    m_session->openTranslationSettings();
}

void ScreenshotOcrController::resetTextEditing() {
    m_session->resetTextEditing();
}

void ScreenshotOcrController::convertTextCase(snow_shot::OcrCaseConversion conversion) {
    m_session->convertTextCase(conversion);
}

void ScreenshotOcrController::applyTextFormatting(const QString& value) {
    m_session->applyTextFormatting(value);
}

void ScreenshotOcrController::applyTextTargetLanguage(const QString& language) {
    m_session->applyTextTargetLanguage(language);
}

void ScreenshotOcrController::requestTextTranslationServices() {
    m_session->requestTextTranslationServices();
}

void ScreenshotOcrController::applyTextTranslationService(const QString& service) {
    m_session->applyTextTranslationService(service);
}

void ScreenshotOcrController::applyTextPunctuation(const QString& value) {
    m_session->applyTextPunctuation(value);
}

bool ScreenshotOcrController::applyTextRecognitionModel(const QString& value, bool translate) {
    return m_session->applyTextRecognitionModel(value, translate);
}

bool ScreenshotOcrController::editing() const {
    return m_session->editing();
}

bool ScreenshotOcrController::translating() const {
    return m_session->translating();
}

bool ScreenshotOcrController::translationRequested() const {
    return m_session->translationRequested();
}

bool ScreenshotOcrController::hasTextResult() const {
    return m_session->hasTextResult();
}

QString ScreenshotOcrController::sourceTextDraft() const {
    return m_session->sourceTextDraft();
}

std::optional<ScreenshotRecognitionFileSnapshot> ScreenshotOcrController::fileExportSnapshot() {
    return m_session->fileExportSnapshot();
}

void ScreenshotOcrController::seedImportedResults(
    ScreenshotRecognitionResults results,
    const ScreenshotClipboardOriginalContent& originalContent) {
    const auto selection = m_context.selection.pixelSelection();
    if (selection.isEmpty())
        return;
    const auto key = currentCacheKey();
    auto image = composeScreenshotSourceSelection(m_context.displaySession, selection);
    if (image.isNull())
        return;
    m_importedTargetKey = key;
    m_importedPlainText = originalContent.text;
    m_importedFormattedDocument.reset();
    if (!originalContent.html.isEmpty() || !originalContent.text.isEmpty()) {
        m_importedFormattedDocument = std::make_shared<QTextDocument>();
        if (!originalContent.html.isEmpty())
            m_importedFormattedDocument->setHtml(originalContent.html);
        else if (originalContent.textFormat == snow_shot::storage::PinnedTextFormat::Markdown) {
            m_importedFormattedDocument =
                std::make_shared<snow_shot::presentation::ScreenshotInertDocument>();
            m_importedFormattedDocument->setMarkdown(originalContent.text,
                                                     QTextDocument::MarkdownDialectGitHub);
            m_importedPlainText = m_importedFormattedDocument->toPlainText();
        } else
            m_importedFormattedDocument->setPlainText(originalContent.text);
        if (m_importedPlainText.isEmpty())
            m_importedPlainText = m_importedFormattedDocument->toPlainText();
    }
    m_session->setTarget(selectionTarget(key, std::move(image)));
    results.key = key;
    m_session->seedRecognitionResults(results);
}

ScreenshotRecognitionResults ScreenshotOcrController::recognitionResultsSnapshot() const {
    if (!m_session->hasTarget(currentCacheKey()))
        return {};
    return m_session->recognitionResultsSnapshot();
}

void ScreenshotOcrController::setTextDraft(const QString& text) {
    m_session->setTextDraft(text);
}

void ScreenshotOcrController::handleQrLinkActivated(const QUrl& url) {
    const QString scheme = url.scheme().toLower();
    if (!qrModeActive() || !url.isValid() || url.isRelative() || url.host().isEmpty() ||
        (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))) {
        return;
    }
    if (!QDesktopServices::openUrl(url)) {
        showStatus(tr("Unable to open the recognized link"), true);
        return;
    }
    QTimer::singleShot(0, this, [this]() {
        if (qrModeActive()) {
            m_context.cancelCapture();
        }
    });
}

void ScreenshotOcrController::deactivate() {
    deactivateImpl(Deactivation::Hide);
}

void ScreenshotOcrController::deactivateForSelectionResize() {
    deactivateImpl(Deactivation::PreserveWindow);
}

void ScreenshotOcrController::deactivateImpl(Deactivation mode) {
    const auto activation = ++m_activationId;
    const QPointer<ScreenshotOcrController> self(this);
    if (mode == Deactivation::Invalidate)
        m_session->invalidate();
    else
        m_session->deactivate();
    if (!self || activation != m_activationId)
        return;
    if (!m_active && m_canvasStates.isEmpty() && !m_recognitionWindow) {
        return;
    }
    m_active = false;
    clearOcrBackgroundFromOverlays();
    if (mode != Deactivation::PreserveWindow) {
        m_recognitionWindow.reset();
        if (!self || activation != m_activationId)
            return;
    }
    m_context.displaySession.forEachOverlay([](qsizetype, ScreenshotOverlayWindow* overlay) {
        if (overlay != nullptr && overlay->canvas() != nullptr) {
            overlay->canvas()->clearCursorForLayer(SnowCanvasCursorLayer::Host);
        }
    });
    for (const CanvasState& state : std::as_const(m_canvasStates)) {
        if (state.canvas != nullptr) {
            state.canvas->setCanvasContentVisible(state.contentVisible);
            state.canvas->setInteractionEnabled(state.interactionEnabled);
        }
    }
    m_canvasStates.clear();
}

void ScreenshotOcrController::invalidateSession() {
    m_importedTargetKey.clear();
    m_importedFormattedDocument.reset();
    m_importedPlainText.clear();
    deactivateImpl(Deactivation::Invalidate);
}

void ScreenshotOcrController::restorePreviousToolAfterFailure() {
    const ScreenshotActiveTool previousTool = m_previousTool;
    const QPointer<ScreenshotOcrController> self(this);
    deactivate();
    if (!self || m_active || m_context.interaction.inactive())
        return;
    // Only a failed switch from an existing recognition surface needs a tool change.
    if (isScreenshotRecognitionTool(m_context.interaction.activeTool()))
        m_context.commitTool(previousTool);
    if (self)
        updateOverlays();
}

void ScreenshotOcrController::updateOverlays() const {
    m_context.displaySession.forEachOverlay([](qsizetype, ScreenshotOverlayWindow* overlay) {
        if (overlay != nullptr && overlay->canvas() != nullptr) {
            overlay->canvas()->update();
        }
    });
}

void ScreenshotOcrController::applyOcrBackgroundToOverlays(
    const std::shared_ptr<ScreenshotOcrPresentation>& presentation, QImage filteredImage,
    QRectF filteredImageCanvasRect) {
    if (m_backgroundPresentation != presentation) {
        m_filteredImage = {};
        m_filteredCanvasRect = {};
        m_backgroundPresentation = presentation;
    }
    if (!filteredImage.isNull()) {
        m_filteredImage = filteredImage;
        m_filteredCanvasRect =
            filteredImageCanvasRect.isValid() && !filteredImageCanvasRect.isEmpty()
                ? filteredImageCanvasRect.normalized()
                : (presentation != nullptr ? QRectF(presentation->selection) : QRectF());
    }
    m_context.displaySession.forEachOverlay([this, &presentation, &filteredImage,
                                             &filteredImageCanvasRect](
                                                qsizetype, ScreenshotOverlayWindow* overlay) {
        if (overlay != nullptr) {
            overlay->setScreenshotOcrVisible(!m_session->showOriginalImage());
            overlay->setScreenshotOcrBackground(presentation);
            if (!filteredImage.isNull()) {
                const QRectF canvasRect =
                    filteredImageCanvasRect.isValid() && !filteredImageCanvasRect.isEmpty()
                        ? filteredImageCanvasRect.normalized()
                        : (presentation != nullptr ? QRectF(presentation->selection) : QRectF());
                overlay->setScreenshotOcrFilteredImage(filteredImage, canvasRect);
            }
        }
    });
}

void ScreenshotOcrController::clearOcrBackgroundFromOverlays() {
    m_filteredImage = {};
    m_filteredCanvasRect = {};
    m_backgroundPresentation.reset();
    m_context.displaySession.forEachOverlay([](qsizetype, ScreenshotOverlayWindow* overlay) {
        if (overlay != nullptr) {
            overlay->clearScreenshotOcrBackground();
        }
    });
}

bool ScreenshotOcrController::ensureRecognitionWindow() {
    if (m_context.captureState.presentationSuppressed)
        return false;
    const QRect selection = m_context.selection.pixelSelection();
    const QString key = currentCacheKey();
    const QPointF center = QRectF(selection).center();
    const CapturedDisplayModel* display =
        m_context.geometry.displayForCanvasPoint(m_context.displaySession, center);
    if (display == nullptr) {
        display =
            m_context.geometry.displayForCanvasRect(m_context.displaySession, QRectF(selection));
    }
    if (display == nullptr) {
        showStatus(tr("Unable to read the selected screenshot"), true);
        return false;
    }

    ScreenshotOverlayWindow* overlay = m_context.displaySession.overlayForDisplay(display);
    if (overlay == nullptr) {
        showStatus(tr("Unable to read the selected screenshot"), true);
        return false;
    }
    QScreen* screen =
        ScreenshotGeometryMapper::screenForCaptureDisplay(display->name, display->physicalRect);
    if (screen == nullptr) {
        screen = overlay->screen();
    }
    if (screen == nullptr) {
        showStatus(tr("Unable to read the selected screenshot"), true);
        return false;
    }

    const ScreenshotRecognitionWindow::Config config{
        .screen = screen,
        .transientOwner = overlay,
        .geometry = recognitionGeometryForDisplay(m_context.geometry, *display, QRectF(selection)),
        .canvasSelection = QRectF(selection),
        .screenshotToolbar = m_context.overlayCoordinator.toolbar(),
    };
    // Keep both new and reused windows alive through synchronous show/focus events.
    // A nested tool switch can retire this activation while present() is on the stack.
    const QPointer<ScreenshotOcrController> self(this);
    const auto activation = m_activationId;
    if (m_recognitionWindow && !m_session->hasTarget(key))
        m_recognitionWindow.reset();
    if (!self || activation != m_activationId)
        return false;
    auto window = std::move(m_recognitionWindow);
    if (!window)
        window = createRecognitionWindow();
    const bool presented = window->present(config);
    if (!self || activation != m_activationId)
        return false;
    if (!presented) {
        showStatus(tr("Unable to read the selected screenshot"), true);
        return false;
    }

    m_recognitionWindow = std::move(window);
    if (ScreenshotToolbarWindow* toolbar = m_context.overlayCoordinator.toolbar()) {
        toolbar->raise();
    }
    return true;
}

std::unique_ptr<ScreenshotRecognitionWindow> ScreenshotOcrController::createRecognitionWindow() {
    auto window = std::make_unique<ScreenshotRecognitionWindow>(
        ScreenshotRecognitionWindowActions{
            [this] {
                if (m_context.requestCancelViaShortcut)
                    m_context.requestCancelViaShortcut();
                else
                    m_context.cancelCapture();
            },
            [this](const QString& text) { setTextDraft(text); },
            [this](const ScreenshotTableCommandState& state) {
                m_session->handleTableCommandState(state);
            },
            [this](const QString& message) { showStatus(message, false); },
            [this](const QUrl& url) { handleQrLinkActivated(url); },
            [this]() { undoTextEdit(); },
            [this]() { redoTextEdit(); },
            [this](const QPointF& globalPosition) {
                return m_context.selectionResizeDragMode(
                    m_context.geometry.canvasPositionForLogicalPoint(m_context.displaySession,
                                                                     globalPosition));
            },
            [this](const QPointF& globalPosition) {
                return m_context.beginSelectionResize(
                    m_context.geometry.canvasPositionForLogicalPoint(m_context.displaySession,
                                                                     globalPosition));
            },
            [this](const QPointF& globalPosition) {
                m_context.updateSelectionResize(m_context.geometry.canvasPositionForLogicalPoint(
                    m_context.displaySession, globalPosition));
                updateRecognitionWindowGeometry();
            },
            [this](const QPointF& globalPosition) {
                m_context.finishSelectionResize(m_context.geometry.canvasPositionForLogicalPoint(
                    m_context.displaySession, globalPosition));
                updateRecognitionWindowGeometry();
            },
            []() {},
        },
        nullptr, ScreenshotRecognitionWindow::PresentationMode::TopLevelWindow,
        m_context.shortcutManager);
    window->setOriginalImagePreviewAboveSiblingProvider(
        [this]() -> QWidget* { return m_context.overlayCoordinator.toolbar(); });
    return window;
}

void ScreenshotOcrController::updateRecognitionWindowGeometry() {
    if (m_recognitionWindow == nullptr) {
        return;
    }
    const QRectF selection = m_context.selection.normalizedSelection();
    const CapturedDisplayModel* display =
        m_context.geometry.displayForCanvasPoint(m_context.displaySession, selection.center());
    if (display == nullptr) {
        display = m_context.geometry.displayForCanvasRect(m_context.displaySession, selection);
    }
    if (display == nullptr) {
        return;
    }
    static_cast<void>(m_recognitionWindow->updateSelectionGeometry(
        recognitionGeometryForDisplay(m_context.geometry, *display, selection), selection));
}

void ScreenshotOcrController::showStatus(const QString& message, bool error) const {
    if (m_context.captureState.presentationSuppressed)
        return;
    if (message.isEmpty()) {
        return;
    }
    if (error) {
        m_messages->error(QString::fromLatin1(kStatusMessageKey), message, {},
                          m_recognitionWindow.get());
    } else {
        m_messages->warning(QString::fromLatin1(kStatusMessageKey), message, {},
                            m_recognitionWindow.get());
    }
}

QJsonObject ScreenshotOcrController::workflowState() const {
    return m_session->workflowState();
}
QJsonObject ScreenshotOcrController::workflowResult() const {
    return m_session->workflowResult();
}
bool ScreenshotOcrController::editWorkflow(const QJsonObject& params) {
    return m_session->editWorkflow(params);
}
void ScreenshotOcrController::cancelWorkflow() {
    m_session->cancelWorkflow();
}
