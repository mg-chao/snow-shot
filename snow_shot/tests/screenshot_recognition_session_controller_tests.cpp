#include "recognition_attachment_test_access.h"
#include "physical_key_test_support.h"
#include "spreadsheet_open_test_support.h"
#include "translation_test_support.h"
#include "snow_shot/presentation/screenshottableeditor.h"
#include "snow_shot/presentation/screenshotocrpresentation.h"
#include "snow_shot/presentation/screenshotocrvisuals.h"
#include "snow_shot/presentation/screenshotocrtexttransform.h"
#include "snow_shot/presentation/screenshotrecognitionwindow.h"
#include <QTextEdit>
#include <QTextTable>
#include <QGraphicsView>
#include <QGraphicsTextItem>
#include <QMimeData>
#include <QJsonArray>
#include "snow_shot/presentation/screenshotrecognitionsessioncontroller.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/configurationstore.h"
#include "snow_shot/storage/internalpaths.h"
#include "snow_shot/storage/settingsadapters.h"
#include "snow_shot/translation/translationlanguages.h"
#include "translation_test_support.h"

#include "widgets/modal.h"
#include "widgets/popover.h"
#include "widgets/detail/overlay_popup_controller.h"
#include <QTcpServer>
#include <QTcpSocket>
#include <QPushButton>
#include <QSemaphore>
#include <QThreadPool>
#include <atomic>
#include "widgets/select.h"
#include "widgets/switch.h"

#include <QApplication>
#include <QClipboard>
#include <QCoreApplication>
#include <QEventLoop>
#include <QImage>
#include <QItemSelectionModel>
#include <QRectF>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QTemporaryDir>
#include <QDir>
#include <QScreen>
#include <QScopeGuard>
#include <QElapsedTimer>

#include <iostream>
#include <array>
#include <algorithm>
#include <memory>
#include <utility>
#include <thread>

void runOriginalImageTranslationTests();
void runImageConversionTests();
void runImageConversionNetworkTests();
void runImageConversionClipboardTests();
void runRecognitionModelTests();
void runRecognitionNotificationLifetimeTests();

class SnowShotApiClientTestAccess {
  public:
    static void prepare(SnowShotApiClient& client,
                        std::function<QByteArray(const QImage&)> callback) {
        client.m_tableImagePreparation = std::move(callback);
    }
    static void setFreeTranslationUrl(SnowShotApiClient& client, const QString& url) {
        client.m_freeTranslationBaseUrl = url;
    }
};

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

void processFor(int durationMs) {
    QEventLoop loop;
    QTimer::singleShot(durationMs, &loop, &QEventLoop::quit);
    loop.exec();
}

void sharedContentAttachmentLifecycle() {
    using Session = ScreenshotRecognitionSessionController;
    using Mode = Session::Mode;
    const snow_shot::storage::ScreenshotTranslationSettings settings;
    const bool imageMode = settings.originalImageTranslationEnabled();
    const auto restoreMode = qScopeGuard(
        [&] { static_cast<void>(settings.setOriginalImageTranslationEnabled(imageMode)); });
    require(settings.setOriginalImageTranslationEnabled(false), "select editable translation");
    auto window =
        std::make_unique<ScreenshotRecognitionWindow>(ScreenshotRecognitionWindowActions{});
    int acquisitions = 0;
    int uiUpdates = 0;
    ScreenshotRecognitionSessionActions actions;
    actions.ensureContent = [&] {
        ++acquisitions;
        return window.get();
    };
    actions.setRecognitionProgress = [&](const auto&) { ++uiUpdates; };
    auto first = std::make_unique<Session>(nullptr, nullptr, nullptr, actions);
    Session second(nullptr, nullptr, nullptr, actions);
    const auto seed = [](Session& session, const QString& key, const QString& text) {
        QImage image(80, 60, QImage::Format_ARGB32);
        image.fill(Qt::white);
        session.setTarget({key, image, QRectF(0, 0, 80, 60)});
        auto presentation = std::make_shared<ScreenshotOcrPresentation>();
        presentation->selection = QRect(0, 0, 80, 60);
        ScreenshotOcrLine line;
        line.text = text;
        line.quad = {QPointF(0, 0), QPointF(70, 0), QPointF(70, 20), QPointF(0, 20)};
        presentation->lines.append(line);
        presentation->prepareForRendering();
        ScreenshotRecognitionResults result;
        result.key = key;
        result.text = ScreenshotOcrRecognitionResult{presentation};
        result.translatedText = presentation;
        session.setIndependentEditing(true);
        session.seedRecognitionResults(std::move(result));
    };
    seed(*first, QStringLiteral("attachment-A"), QStringLiteral("First translation"));
    seed(second, QStringLiteral("attachment-B"), QStringLiteral("Second translation"));
    first->activate(Mode::Text);
    first->beginTextTranslation();
    require(first->ownsContentAttachment(), "first activation owns the shared view");
    first->deactivate();
    second.activate(Mode::Text);
    second.beginTextTranslation();
    require(second.ownsContentAttachment() && !first->ownsContentAttachment(),
            "activation transfers shared view ownership");
    const int beforeSync = uiUpdates;
    second.synchronizeUiState();
    require(uiUpdates == beforeSync + 1,
            "one toolbar synchronization publishes one complete progress snapshot");
    const int beforeInactive = uiUpdates;
    first->handleTableCommandState({});
    first->cancelWorkflow();
    first->deactivate();
    require(second.ownsContentAttachment() && uiUpdates == beforeInactive,
            "inactive cleanup cannot reset the incoming view or palette");
    second.deactivate();
    first->activate(Mode::Text);
    first->beginTextTranslation();
    require(first->ownsContentAttachment() && acquisitions == 2,
            "cached controller activation rebinds without reacquiring the widget");
    const bool previousCopy = settings.copyTranslationResultsAsImage();
    const auto restore = qScopeGuard(
        [&] { static_cast<void>(settings.setCopyTranslationResultsAsImage(previousCopy)); });
    require(settings.setCopyTranslationResultsAsImage(false),
            "select text copy in attachment test");
    require(window->copyVisibleContentToClipboard() &&
                QApplication::clipboard()->text() == QStringLiteral("First translation"),
            "rebound direct Copy uses the restored controller");
    for (int i = 0; i < 3; ++i) {
        first->activate(Mode::Text);
        first->beginTextTranslation();
        require(first->ownsContentAttachment() &&
                    ScreenshotRecognitionWindowTestAccess::recognitionRetryReceivers(*window) == 1,
                "repeated activation retains one attachment and one retry connection");
    }
    {
        adqt::widgets::AdContextMenu previousActivationMenu(window.get());
        ScreenshotRecognitionWindowTestAccess::populateTextMenu(*window, previousActivationMenu);
        auto* previousMenuCopy = previousActivationMenu.findChild<QAction*>(
            QStringLiteral("screenshotRecognitionCopyAction"));
        require(previousMenuCopy && previousMenuCopy->isEnabled(),
                "context Copy captures the current controller activation");
        first->activate(Mode::Text);
        first->beginTextTranslation();
        QApplication::clipboard()->setText(QStringLiteral("same-controller sentinel"));
        previousMenuCopy->trigger();
        require(
            QApplication::clipboard()->text() == QStringLiteral("same-controller sentinel"),
            "same-controller reactivation retires context commands from the preceding activation");
    }
    {
        adqt::widgets::AdContextMenu retiredMenu(window.get());
        ScreenshotRecognitionWindowTestAccess::populateTextMenu(*window, retiredMenu);
        auto* retiredCopy =
            retiredMenu.findChild<QAction*>(QStringLiteral("screenshotRecognitionCopyAction"));
        require(retiredCopy && retiredCopy->isEnabled(), "actual context Copy action is available");
        second.activate(Mode::Text);
        second.beginTextTranslation();
        QApplication::clipboard()->setText(QStringLiteral("sentinel"));
        retiredCopy->trigger();
        require(QApplication::clipboard()->text() == QStringLiteral("sentinel"),
                "an open menu cannot execute after its attachment is replaced");
    }
    first.reset();
    require(second.ownsContentAttachment() && window->copyVisibleContentToClipboard() &&
                QApplication::clipboard()->text() == QStringLiteral("Second translation"),
            "destruction of the previous controller cannot clear the new attachment");
    window.reset();
    window = std::make_unique<ScreenshotRecognitionWindow>(ScreenshotRecognitionWindowActions{});
    second.activate(Mode::Text);
    second.beginTextTranslation();
    require(second.ownsContentAttachment() && acquisitions == 3 &&
                window->copyVisibleContentToClipboard(),
            "view recreation acquires and binds a fresh attachment");

    {
        Session incoming(nullptr, nullptr, nullptr, actions);
        seed(incoming, QStringLiteral("reentrant-transfer"),
             QStringLiteral("Incoming translation"));
        bool transferOnClear = true;
        const auto transferConnection = QObject::connect(
            window.get(), &ScreenshotRecognitionWindow::textSelectionChanged, &incoming, [&] {
                if (!transferOnClear)
                    return;
                transferOnClear = false;
                incoming.activate(Mode::Text);
                incoming.beginTextTranslation();
            });
        second.deactivate();
        QObject::disconnect(transferConnection);
        require(!transferOnClear && incoming.ownsContentAttachment() &&
                    !second.ownsContentAttachment() && window->copyVisibleContentToClipboard() &&
                    QApplication::clipboard()->text() == QStringLiteral("Incoming translation"),
                "reentrant owner transfer during outgoing view cleanup preserves incoming content");
        incoming.deactivate();
    }

    {
        Session localSession(nullptr, nullptr, nullptr, actions);
        seed(localSession, QStringLiteral("local-selection"), QStringLiteral("Detached OCR"));
        localSession.activate(Mode::Text);
        require(localSession.ownsContentAttachment(), "local selection fixture first attaches");
        localSession.deactivate();
        auto selected = std::make_shared<ScreenshotOcrPresentation>();
        selected->selection = QRect(0, 0, 80, 60);
        ScreenshotOcrLine line;
        line.text = QStringLiteral("Detached OCR");
        line.quad = {QPointF(0, 0), QPointF(70, 0), QPointF(70, 20), QPointF(0, 20)};
        selected->lines.append(line);
        selected->prepareForRendering();
        window->setOcrPresentation(selected);
        selected->selectAll();
        window->updateOcrSelection();
        require(!localSession.active() && !localSession.ownsContentAttachment() &&
                    window->copyVisibleContentToClipboard() &&
                    QApplication::clipboard()->text() == QStringLiteral("Detached OCR"),
                "detached recognition views preserve local OCR selection copying");
        adqt::widgets::AdContextMenu localMenu(window.get());
        ScreenshotRecognitionWindowTestAccess::populateOcrMenu(*window, localMenu);
        auto* localCopy = localMenu.findChild<QAction*>(QStringLiteral("screenshotOcrCopyAction"));
        require(localCopy && localCopy->isEnabled(), "detached OCR context Copy remains enabled");
        QApplication::clipboard()->setText(QStringLiteral("local context sentinel"));
        localCopy->trigger();
        require(QApplication::clipboard()->text() == QStringLiteral("Detached OCR"),
                "detached OCR context Copy uses the local view selection");

        auto expiredOwner = std::make_unique<QObject>();
        static_cast<void>(window->attachSession(expiredOwner.get(), {}));
        expiredOwner.reset();
        QApplication::clipboard()->setText(QStringLiteral("expired owner sentinel"));
        require(!window->copyVisibleContentToClipboard() &&
                    QApplication::clipboard()->text() == QStringLiteral("expired owner sentinel"),
                "an expired bound owner cannot use detached local Copy fallback");
        localCopy->trigger();
        require(QApplication::clipboard()->text() == QStringLiteral("expired owner sentinel"),
                "reattachment retires context commands from the detached local view");
        adqt::widgets::AdContextMenu expiredMenu(window.get());
        ScreenshotRecognitionWindowTestAccess::populateOcrMenu(*window, expiredMenu);
        auto* expiredCopy =
            expiredMenu.findChild<QAction*>(QStringLiteral("screenshotOcrCopyAction"));
        require(expiredCopy && !expiredCopy->isEnabled(),
                "an expired bound owner disables local context Copy");
    }

    QObject ownerA;
    QObject ownerB;
    bool transfer = false;
    const auto tokenA = window->attachSession(
        &ownerA, {[] { return true; },
                  [&]() -> std::unique_ptr<QMimeData> {
                      if (transfer)
                          static_cast<void>(window->attachSession(&ownerB, {}));
                      auto mime = std::make_unique<QMimeData>();
                      mime->setText(QStringLiteral("retired result"));
                      return mime;
                  }});
    transfer = true;
    QApplication::clipboard()->setText(QStringLiteral("keep clipboard"));
    require(!window->copyVisibleContentToClipboard() &&
                QApplication::clipboard()->text() == QStringLiteral("keep clipboard"),
            "ownership transfer during MIME generation aborts clipboard publication");
    window->detachSession(&ownerA, tokenA);
    require(!second.ownsContentAttachment(), "stale controller no longer owns the view");
    second.retireContentAttachment();
    const auto tokenB = window->attachSession(&ownerB, {});
    window->detachSession(&ownerA, tokenA);
    require(window->ownsAttachment(&ownerB, tokenB), "stale detach preserves replacement binding");

#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    {
        const snow_shot::storage::ScreenshotRecognitionModelSettings preferences;
        const auto previousModel = preferences.latexModel();
        const auto restoreModel =
            qScopeGuard([&] { static_cast<void>(preferences.setLatexModel(previousModel)); });
        require(preferences.setLatexModel(screenshotDedicatedRecognitionModelId()),
                "select cached dedicated formula model for queued retry test");
        ScreenshotRecognitionWindow queuedView({});
        int publications = 0;
        ScreenshotRecognitionSessionActions queuedActions;
        queuedActions.ensureContent = [&] { return &queuedView; };
        queuedActions.setRecognitionModelState = [&](int, const auto&) { ++publications; };
        Session queuedSession(nullptr, nullptr, nullptr, queuedActions);
        QImage image(80, 60, QImage::Format_ARGB32);
        image.fill(Qt::white);
        queuedSession.setTarget({QStringLiteral("queued-retry"), image, QRectF(0, 0, 80, 60)});
        ScreenshotRecognitionResults result;
        result.key = QStringLiteral("queued-retry");
        result.latex = SnowShotLatexResult{QStringLiteral("x+y"), {}, {}, 200};
        queuedSession.seedRecognitionResults(std::move(result));
        queuedSession.activate(Mode::Latex);
        require(!queuedSession.busy() && queuedSession.latexDraft() == QStringLiteral("x+y"),
                "queued retry fixture restores a completed cached formula");
        // Emit on a worker so AutoConnection queues the existing attachment lambda.
        std::thread worker([&] { queuedView.recognitionRetryRequested(); });
        worker.join();
        queuedSession.deactivate();
        queuedSession.activate(Mode::Latex);
        const int beforeDelivery = publications;
        QApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        require(publications == beforeDelivery && queuedSession.ownsContentAttachment(),
                "queued retry from an old activation is rejected after reconnecting");
        // A current retry really does publish model state, proving the assertion above
        // observes useful work rather than relying on the inactive-workflow guard.
        queuedView.recognitionRetryRequested();
        require(publications > beforeDelivery, "the current attachment's retry remains connected");
        queuedSession.deactivate();
        require(ScreenshotRecognitionWindowTestAccess::recognitionRetryReceivers(queuedView) == 0,
                "deactivation disconnects attachment-specific retry handlers");
    }
#endif

#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    {
        const snow_shot::storage::ScreenshotRecognitionModelSettings models;
        const QString previousModel = models.latexModel();
        const auto restoreModel = qScopeGuard([&] { models.setLatexModel(previousModel); });
        require(models.setLatexModel(QStringLiteral("vision")),
                "select a streaming model for busy view recreation");
        translation_tests::Server server;
        SnowShotApiClient api(server.url());
        auto busyView =
            std::make_unique<ScreenshotRecognitionWindow>(ScreenshotRecognitionWindowActions{});
        int busyAcquisitions = 0;
        ScreenshotRecognitionSessionActions busyActions;
        busyActions.ensureContent = [&] {
            ++busyAcquisitions;
            return busyView.get();
        };
        Session busySession(nullptr, nullptr, &api, busyActions);
        QImage image(80, 60, QImage::Format_ARGB32);
        image.fill(Qt::white);
        busySession.setTarget({QStringLiteral("busy-view"), image, QRectF(0, 0, 80, 60)});
        busySession.activate(Mode::Latex);
        translation_tests::waitUntil([&] { return server.streams.size() == 1; },
                                     "busy attachment starts one streaming formula request");
        server.delta(0, QStringLiteral("x+"));
        const auto editor = [&] {
            return busyView->findChild<QTextEdit*>(QStringLiteral("screenshotOcrEditor"));
        };
        translation_tests::waitUntil(
            [&] { return editor() && editor()->toPlainText() == QStringLiteral("x+"); },
            "streaming formula creates its provisional editor");
        const QPointer<QTextDocument> draft = editor()->document();
        busyView.reset();
        busyView =
            std::make_unique<ScreenshotRecognitionWindow>(ScreenshotRecognitionWindowActions{});
        busySession.activate(Mode::Latex);
        require(
            busySession.ownsContentAttachment() && busySession.busy(Mode::Latex) &&
                busyAcquisitions == 2 && server.streams.size() == 1 && editor() && draft &&
                editor()->document() == draft && editor()->toPlainText() == QStringLiteral("x+"),
            "busy reactivation restores the provisional document without restarting recognition");
        server.delta(0, QStringLiteral("y"));
        translation_tests::waitUntil(
            [&] { return editor() && editor()->toPlainText() == QStringLiteral("x+y"); },
            "recreated busy view continues receiving the existing stream");
        server.finish(0);
        translation_tests::waitUntil(
            [&] { return !busySession.busy(Mode::Latex); },
            "recreated busy view completes the original recognition request");
        require(server.streams.size() == 1 && busySession.latexDraft() == QStringLiteral("x+y"),
                "busy view recreation preserves the final result and request identity");
        busySession.deactivate();
    }
#endif
}

void headlessWorkflowResultsAndEdits() {
    ScreenshotRecognitionSessionActions actions;
    actions.ensureContent = []() -> ScreenshotRecognitionWindow* { return nullptr; };
    ScreenshotRecognitionSessionController session(nullptr, nullptr, nullptr, actions);
    QImage image(80, 60, QImage::Format_ARGB32);
    image.fill(Qt::white);
    session.setTarget({QStringLiteral("mcp-headless"), image, QRectF(0, 0, 80, 60)});
    ScreenshotRecognitionResults results;
    results.key = QStringLiteral("mcp-headless");
    auto presentation = std::make_shared<ScreenshotOcrPresentation>();
    presentation->selection = QRect(0, 0, 80, 60);
    ScreenshotOcrLine line;
    line.text = QStringLiteral("Original text");
    line.confidence = 0.95;
    line.quad = QPolygonF{QPointF(0, 0), QPointF(70, 0), QPointF(70, 20), QPointF(0, 20)};
    presentation->lines.append(line);
    presentation->prepareForRendering();
    results.text = ScreenshotOcrRecognitionResult{presentation};
    results.translatedText = std::make_shared<ScreenshotOcrPresentation>(*presentation);
    results.translatedText->setLineText(0, QStringLiteral("Translated text"));
    SnowShotTableResult table;
    table.html =
        QStringLiteral("<table><tr><td>A</td><td>B</td></tr><tr><td>C</td><td>D</td></tr></table>");
    results.table = table;
    results.qr = ScreenshotQrRecognitionResult{{QStringLiteral("payload")}, {}, {}};
    session.seedRecognitionResults(results);
    session.activate(ScreenshotRecognitionSessionController::Mode::Text);
    require(session.workflowResult().value(QStringLiteral("lines")).toArray().size() == 1,
            "headless OCR returns layout");
    require(session.activateCachedTextTranslation(), "headless cached translation activates");
    const auto translated = session.workflowResult();
    require(translated.value(QStringLiteral("text")) == QStringLiteral("Translated text") &&
                translated.value(QStringLiteral("lines"))
                        .toArray()
                        .at(0)
                        .toObject()
                        .value(QStringLiteral("text")) == QStringLiteral("Translated text"),
            "headless translation exports matching text and layout");
    require(session.editWorkflow({{QStringLiteral("action"), QStringLiteral("set_text")},
                                  {QStringLiteral("text"), QStringLiteral("Edited text")}}),
            "headless text edit");
    require(session.workflowResult().value(QStringLiteral("text")) == QStringLiteral("Edited text"),
            "edited draft exported");
    session.activate(ScreenshotRecognitionSessionController::Mode::Table);
    require(session.workflowResult().value(QStringLiteral("cells")).toArray().size() == 4,
            "headless table returns cells");
    require(session.editWorkflow({{QStringLiteral("action"), QStringLiteral("select_cells")},
                                  {QStringLiteral("range"), QJsonArray{0, 0, 0, 1}}}),
            "table selection without widget");
    require(session.editWorkflow({{QStringLiteral("action"), QStringLiteral("merge_cells")}}),
            "headless table merge");
    require(session.workflowResult().value(QStringLiteral("cells")).toArray().size() == 3,
            "merged cells reflected in result");
    require(session.editWorkflow({{QStringLiteral("action"), QStringLiteral("undo")}}),
            "headless table undo");
    require(session.workflowResult().value(QStringLiteral("cells")).toArray().size() == 4,
            "table undo restores cells");
    const auto before = session.workflowResult();
    require(!session.editWorkflow({{QStringLiteral("action"), QStringLiteral("set_cell")},
                                   {QStringLiteral("row"), 99},
                                   {QStringLiteral("column"), 0},
                                   {QStringLiteral("text"), QStringLiteral("invalid")}}),
            "invalid cell rejected");
    require(session.workflowResult() == before, "invalid cell edit is atomic");
    session.activate(ScreenshotRecognitionSessionController::Mode::Qr);
    require(session.workflowResult().value(QStringLiteral("contents")).toArray() ==
                QJsonArray{QStringLiteral("payload")},
            "headless QR result");
}

void cachedTextResultAccess(bool benchmark = false) {
    QEventLoop tableReady;
    ScreenshotRecognitionSessionActions actions;
    actions.ensureContent = []() -> ScreenshotRecognitionWindow* { return nullptr; };
    actions.setRecognitionProgress = [&](const ScreenshotRecognitionProgress& progress) {
        if (!progress.table)
            tableReady.quit();
    };
    ScreenshotRecognitionSessionController session(nullptr, nullptr, nullptr, actions);
    require(!session.cachedTextRecognitionResult(), "no cached OCR without a current target");
    QImage image(80, 60, QImage::Format_ARGB32);
    image.fill(Qt::white);
    const ScreenshotRecognitionTarget target{QStringLiteral("cached-text"), image,
                                             QRectF(0, 0, 80, 60)};
    session.setTarget(target);
    require(!session.cachedTextRecognitionResult(), "a new target has no OCR result");
    ScreenshotRecognitionResults results;
    results.key = target.key;
    auto source = std::make_shared<ScreenshotOcrPresentation>();
    source->selection = QRect(0, 0, 80, 60);
    source->lines.append(
        {QStringLiteral("Original text"), .95,
         QPolygonF{QPointF(0, 0), QPointF(70, 0), QPointF(70, 20), QPointF(0, 20)}});
    source->prepareForRendering();
    results.text = ScreenshotOcrRecognitionResult{source};
    results.text->filteredImage = image;
    SnowShotTableResult table;
    table.html = QStringLiteral("<table>") +
                 QStringLiteral("<tr><td>One</td><td>Two</td><td>Three</td><td>Four</td></tr>")
                     .repeated(benchmark ? 1000 : 3) +
                 QStringLiteral("</table>");
    results.table = table;
    session.seedRecognitionResults(results);
    const auto cached = session.cachedTextRecognitionResult();
    require(cached && cached->presentation == source && cached->filteredImage.isNull() &&
                session.cachedRecognitionResults().text->presentation == cached->presentation,
            "the text-only accessor shares the original OCR and excludes filtered pixels");
    session.activate(ScreenshotRecognitionSessionController::Mode::Table);
    if (session.busy(ScreenshotRecognitionSessionController::Mode::Table)) {
        QTimer::singleShot(5000, &tableReady, &QEventLoop::quit);
        tableReady.exec();
    }
    require(!session.busy(ScreenshotRecognitionSessionController::Mode::Table),
            "cached table parsing completes before editing or measuring cache reads");
    require(session.editWorkflow({{QStringLiteral("action"), QStringLiteral("select_cells")},
                                  {QStringLiteral("range"), QJsonArray{0, 0, 0, 1}}}) &&
                session.editWorkflow({{QStringLiteral("action"), QStringLiteral("merge_cells")}}),
            "prepare an unrelated table draft alongside cached OCR");
    require(session.cachedTextRecognitionResult()->presentation == source,
            "table editing does not change the cached OCR source");
    if (benchmark) {
        const auto median = [](auto work) {
            std::array<double, 9> samples{};
            for (auto& sample : samples) {
                QElapsedTimer timer;
                timer.start();
                for (int i = 0; i < 10; ++i)
                    work();
                sample = static_cast<double>(timer.nsecsElapsed()) / 10000.0;
            }
            std::sort(samples.begin(), samples.end());
            return samples[samples.size() / 2];
        };
        std::optional<ScreenshotOcrRecognitionResult> read;
        const double full = median([&] { read = session.cachedRecognitionResults().text; });
        const double text = median([&] { read = session.cachedTextRecognitionResult(); });
        require(read && read->presentation == source, "benchmark reads the same cached OCR");
        std::cout << "recognition_cache table_cells=4000 full_snapshot_us=" << full
                  << " text_only_us=" << text << '\n';
    }
    session.deactivate();
    session.setTarget({QStringLiteral("other-target"), image, QRectF(0, 0, 80, 60)});
    require(!session.cachedTextRecognitionResult(), "OCR lookup follows the current target");
    session.setTarget(target);
    require(session.cachedTextRecognitionResult()->presentation == source,
            "returning to a cached target restores its original OCR identity");
    session.invalidate();
    require(!session.cachedTextRecognitionResult(), "invalidation releases the narrow cache view");
    session.setTarget(target);
    results.text->error = QStringLiteral("test recognition failure");
    session.seedRecognitionResults(results);
    require(!session.cachedTextRecognitionResult(), "failed OCR is never returned as cached text");
}
void tablePreparationPreservesSessionAndSiblingPopovers() {
    using Mode = ScreenshotRecognitionSessionController::Mode;
    const snow_shot::storage::ScreenshotRecognitionModelSettings preferences;
    const auto previousModel = preferences.tableModel();
    const auto restoreModel =
        qScopeGuard([&] { static_cast<void>(preferences.setTableModel(previousModel)); });
    require(preferences.setTableModel(screenshotDedicatedRecognitionModelId()),
            "select the dedicated model used by the table preparation fixture");
    for (int scenario = 0; scenario < 5; ++scenario) {
        QTcpServer server;
        require(server.listen(QHostAddress::LocalHost), "session HTTP server listens");
        SnowShotApiClient client(QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort()));
        QObject::connect(&server, &QTcpServer::newConnection, &server, [&]() {
            auto* socket = server.nextPendingConnection();
            QObject::connect(socket, &QTcpSocket::readyRead, socket, [socket]() {
                const QByteArray request = socket->readAll();
                const QByteArray body =
                    request.startsWith("GET /api/v2/chat/models ")
                        ? R"({"data":[{"model":"vision","name":"Vision","supports_vision":true}]})"
                        : R"({"data":{"html":"<table><tr><td>1</td></tr></table>"}})";
                socket->write(
                    "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                    QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });
        QSemaphore entered, release;
        std::atomic<int> preparations = 0;
        SnowShotApiClientTestAccess::prepare(client, [&](const QImage& image) {
            ++preparations;
            entered.release();
            release.acquire();
            return scenario == 4 ? SnowShotApiClient::encodeWebp(image) : QByteArray();
        });
        QEventLoop completionLoop;
        bool tableBusy = false;
        int errors = 0;
        ScreenshotRecognitionSessionActions actions;
        actions.ensureContent = []() -> ScreenshotRecognitionWindow* { return nullptr; };
        actions.setRecognitionProgress = [&](const ScreenshotRecognitionProgress& progress) {
            tableBusy = progress.table;
            if (!tableBusy) {
                completionLoop.quit();
            }
        };
        actions.showStatus = [&](const QString&, bool error) { errors += error ? 1 : 0; };
        ScreenshotRecognitionSessionController session(nullptr, nullptr, &client, actions);
        QImage image(32, 32, QImage::Format_RGBA8888);
        image.fill(Qt::white);
        session.setTarget({QStringLiteral("first"), image, QRectF(0, 0, 32, 32)});
        QWidget host;
        host.resize(640, 360);
        QPushButton first(QStringLiteral("Table"), &host), second(QStringLiteral("Sibling"), &host);
        first.setGeometry(50, 100, 100, 32);
        second.setGeometry(180, 100, 100, 32);
        adqt::widgets::AdPopover firstPopup, secondPopup;
        firstPopup.setSourceWidget(&first);
        secondPopup.setSourceWidget(&second);
        firstPopup.setText(QStringLiteral("Table options"));
        secondPopup.setText(QStringLiteral("Sibling options"));
        host.show();
        const auto verifyPopup = [&](adqt::widgets::AdPopover& popup) {
            popup.show();
            require(popup.isVisible(), "sibling popup remains logically openable");
            auto* controller = popup.findChild<adqt::widgets::detail::OverlayPopupController*>();
            auto* surface = controller ? controller->delegate()->popupSurfaceWidget() : nullptr;
            require(surface && surface->isVisible(),
                    "requested popup surface must actually display");
            popup.hide();
        };
        verifyPopup(firstPopup);
        QObject::connect(&first, &QPushButton::clicked, &session,
                         [&]() { session.activate(Mode::Table); });
        first.click();
        require(tableBusy && session.busy(Mode::Table),
                "table becomes busy before encoding completes");
        const auto pendingFile = session.fileExportSnapshot();
        require(pendingFile && pendingFile->kind == ScreenshotRecognitionFileKind::Table &&
                    !pendingFile->hasContent(),
                "pending table recognition must keep Excel save routing without image fallback");
        require(entered.tryAcquire(1, 5000), "table worker starts");
        session.activate(Mode::Table);
        require(preparations == 1, "repeated activation does not duplicate pending preparation");
        verifyPopup(secondPopup);
        if (scenario == 1) {
            session.invalidate();
        }
        if (scenario == 2) {
            session.setTarget({QStringLiteral("second"), image, QRectF(0, 0, 32, 32)});
        }
        if (scenario == 3) {
            ScreenshotRecognitionResults cached;
            cached.key = QStringLiteral("first");
            cached.qr = ScreenshotQrRecognitionResult{{QStringLiteral("Cached QR")}, {}, {}};
            session.seedRecognitionResults(cached);
            session.activate(Mode::Qr);
        }
        release.release();
        require(QThreadPool::globalInstance()->waitForDone(5000), "session worker settles");
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        if (session.busy(Mode::Table)) {
            QTimer::singleShot(5000, &completionLoop, &QEventLoop::quit);
            completionLoop.exec();
        }
        if (scenario == 4) {
            require(session.cachedRecognitionResults().table.has_value(),
                    "successful table result is retained");
            const auto file = session.fileExportSnapshot();
            require(file && file->hasContent() &&
                        file->table->cellText(0, 0) == QStringLiteral("1"),
                    "successful table recognition exposes an Excel document snapshot");
        }
        require(!session.busy(Mode::Table), "terminal preparation clears table busy state");
        require(errors == (scenario == 0 ? 1 : 0),
                "stale or inactive failures do not affect current UI");
        verifyPopup(firstPopup);
        verifyPopup(secondPopup);
    }
}

struct BackgroundCopyResult {
    bool ready = false;
    std::unique_ptr<QMimeData> mime;
    QString error;

    void start(ScreenshotRecognitionSessionController& session,
               ScreenshotRecognitionCopy intent = ScreenshotRecognitionCopy::Result) {
        const auto publication =
            ScreenshotClipboardService::reservePublication(QApplication::clipboard());
        session.detachForCopy(intent, session.translationRequested(), publication);
        prepare(session);
    }

    void prepare(ScreenshotRecognitionSessionController& session) {
        session.prepareBackgroundCopy([this](auto data, QString reason) {
            require(!ready, "a detached copy completes only once");
            mime = std::move(data);
            error = std::move(reason);
            ready = true;
        });
    }
};

void backgroundCopyPreservesBlankTableStructure() {
    BackgroundCopyResult copy;
    ScreenshotRecognitionSessionController session(nullptr, nullptr, nullptr, {});
    ScreenshotRecognitionResults cached;
    cached.key = QStringLiteral("blank-table");
    const auto html = QStringLiteral("<table><tr><td colspan=\"2\"></td></tr>"
                                     "<tr><td></td><td></td></tr></table>");
    cached.table = SnowShotTableResult{html, {}, {}, 0};
    session.setTarget({cached.key, QImage(64, 64, QImage::Format_RGB32), QRectF(0, 0, 64, 64)});
    session.seedRecognitionResults(std::move(cached));
    session.activate(ScreenshotRecognitionSessionController::Mode::Table);
    copy.start(session);
    translation_tests::waitUntil([&] { return copy.ready; }, "copy the blank table");
    const auto expected = ScreenshotTableDocument::fromHtml(html, true);
    require(copy.mime && copy.error.isEmpty() && copy.mime->text().trimmed().isEmpty() &&
                ScreenshotTableDocument::fromHtml(copy.mime->html(), true) == expected &&
                copy.mime->hasFormat(QStringLiteral("application/x-snow-shot-table-html")) &&
                ScreenshotTableDocument::fromClipboardMimeData(*copy.mime) == expected,
            "blank cells retain their grid and merged spans in both table formats");
}

void tableSelectionCopyPreservesMergedCells() {
    using Session = ScreenshotRecognitionSessionController;
    ScreenshotRecognitionWindow window({});
    const QRect windowRect(20, 20, 360, 240);
    require(window.present(
                {QGuiApplication::primaryScreen(), nullptr, windowRect, QRectF(0, 0, 360, 240)}),
            "present the cached table copy fixture");
    ScreenshotRecognitionSessionActions actions;
    actions.ensureContent = [&] { return &window; };
    Session session(nullptr, nullptr, nullptr, std::move(actions));
    QImage image(windowRect.size(), QImage::Format_ARGB32);
    image.fill(Qt::white);
    ScreenshotRecognitionResults cached;
    cached.key = QStringLiteral("table-selection-copy");
    const QString html =
        QStringLiteral("<table><tr><th>Outside</th><th colspan=\"2\">Merged</th></tr>"
                       "<tr><td>Left</td><td>Final</td><td></td></tr>"
                       "<tr><td>Margin</td><td>Bottom</td><td>Edge</td></tr></table>");
    cached.table = SnowShotTableResult{html, {}, {}, 0};
    session.setTarget({cached.key, image, QRectF(0, 0, 360, 240)});
    session.seedRecognitionResults(std::move(cached));
    session.activate(Session::Mode::Table);
    auto* table = window.findChild<ScreenshotTableEditor*>();
    require(table && session.ownsContentAttachment(), "cached result attaches a table editor");
    table->selectionModel()->select(
        QItemSelection(table->model()->index(0, 1), table->model()->index(1, 2)),
        QItemSelectionModel::ClearAndSelect);

    require(session.copyToClipboard(ScreenshotRecognitionCopy::TableSelection),
            "selected table cells can be copied through the attached session");
    const auto* mime = QApplication::clipboard()->mimeData();
    require(mime && mime->text() == QStringLiteral("Merged\t\nFinal\t") && mime->hasHtml(),
            "the selected clipboard text includes the merged and empty cell positions");
    const auto selected = ScreenshotTableDocument::fromClipboardMimeData(*mime);
    const auto* merged = selected.anchorCellAt(0, 0);
    require(selected.rowCount() == 2 && selected.columnCount() == 2 && merged &&
                merged->columnSpan == 2 && merged->header && selected.cellText(1, 1).isEmpty() &&
                ScreenshotTableDocument::fromHtml(mime->html(), true) == selected,
            "selected table clipboard formats preserve merged headers and empty cells");
    require(window.isVisible() && session.tableModeActive() &&
                table->selectedRange() == ScreenshotTableRange{0, 1, 1, 2},
            "copying the table selection keeps the recognition session active");

    const auto fullTable = ScreenshotTableDocument::fromHtml(html, true);
    for (auto intent : {ScreenshotRecognitionCopy::Result, ScreenshotRecognitionCopy::Preview}) {
        require(session.copyToClipboard(intent), "existing table copy command is accepted");
        const auto* fullMime = QApplication::clipboard()->mimeData();
        require(fullMime && ScreenshotTableDocument::fromClipboardMimeData(*fullMime) == fullTable,
                "existing preview and result copy commands still export the full table");
    }
}

// Recognition port stand-in whose asset readiness and download phase are
// steered by the test, mirroring ScreenshotOcrAssets status reporting.
class ControllableOcrRecognition final : public ScreenshotOcrRecognitionPort {
  public:
    RequestToken paragraphRequests = 0;
    ParagraphCompletion pendingParagraph;
    ScreenshotOcrParagraphResult paragraphResult{{{2}, {1, 0}}, {}};
    bool holdParagraphs = false;
    RequestToken groupParagraphs(ScreenshotOcrParagraphRequest, QObject* receiver,
                                 ParagraphCompletion completion) override {
        ++paragraphRequests;
        if (holdParagraphs)
            pendingParagraph = std::move(completion);
        else
            QTimer::singleShot(0, receiver, [this, completion = std::move(completion)] {
                completion(paragraphResult);
            });
        return 100 + paragraphRequests;
    }

    RequestToken recognize(ScreenshotOcrRequest, QObject*, Completion completion) override {
        ++requests;
        m_completion = std::move(completion);
        return 1;
    }

    QSet<RequestToken> cancelled;
    void cancel(RequestToken token) override {
        cancelled.insert(token);
    }

    bool reprioritize(RequestToken, ScreenshotOcrRequestPriority) override {
        return true;
    }

    bool modelFilesReady() const override {
        return m_ready;
    }

    ScreenshotOcrAssetStatus assetStatus() const override {
        return m_status;
    }

    void completeWithText(QString text = {}) {
        ScreenshotOcrRecognitionResult result;
        result.presentation = std::make_shared<ScreenshotOcrPresentation>();
        if (!text.isEmpty()) {
            result.presentation->lines.append(
                {std::move(text), 1.0, QPolygonF(QRectF(0, 0, 50, 20))});
        }
        result.presentation->prepareForRendering();
        if (m_completion) {
            m_completion(std::move(result));
        }
    }

    void completeWithError(const QString& message) {
        ScreenshotOcrRecognitionResult result;
        result.error = message;
        if (m_completion)
            m_completion(std::move(result));
    }

    Completion takeCompletion() {
        return std::exchange(m_completion, {});
    }

    int requests = 0;
    bool m_ready = false;
    ScreenshotOcrAssetStatus m_status{ScreenshotOcrAssetPhase::Verifying, QStringLiteral("assets")};

  private:
    Completion m_completion;
};

struct PromptRecorder {
    QStringList statuses;
    int modelDownloadShows = 0;
    int modelDownloadHides = 0;
    int recognitionShows = 0;
    QStringList modelDownloadMessages;

    ScreenshotRecognitionSessionActions actions() {
        ScreenshotRecognitionSessionActions result;
        result.showStatus = [this](const QString& text, bool) { statuses.push_back(text); };
        result.ensureContent = []() -> ScreenshotRecognitionWindow* { return nullptr; };
        result.showModelDownload = [this](const QString& message) {
            ++modelDownloadShows;
            modelDownloadMessages.push_back(message);
        };
        result.hideModelDownload = [this]() { ++modelDownloadHides; };
        result.showRecognition = [this](const QString&) { ++recognitionShows; };
        return result;
    }
};

std::unique_ptr<ScreenshotRecognitionSessionController>
makeTextSession(ControllableOcrRecognition& recognition, PromptRecorder& recorder,
                ScreenshotRecognitionWindow* window = nullptr) {
    auto actions = recorder.actions();
    if (window)
        actions.ensureContent = [window] { return window; };
    auto controller = std::make_unique<ScreenshotRecognitionSessionController>(
        &recognition, nullptr, nullptr, std::move(actions));
    ScreenshotRecognitionTarget target;
    target.key = QStringLiteral("session");
    target.image = QImage(64, 64, QImage::Format_ARGB32_Premultiplied);
    target.canvasRect = QRectF(QPointF(), QSizeF(target.image.size()));
    controller->setTarget(target);
    return controller;
}

void backgroundCopyWaitsForReplacementOcr() {
    const snow_shot::storage::TextRecognitionSettings settings;
    const auto savedModel = settings.modelType();
    const auto savedFormatting = settings.defaultFormatting();
    const auto restore = qScopeGuard([&] {
        settings.setModelType(savedModel);
        settings.setDefaultFormatting(savedFormatting);
    });
    require(settings.setDefaultFormatting(QStringLiteral("smart")), "use smart formatting");
    for (const bool running : {false, true}) {
        require(settings.setModelType(QStringLiteral("small")), "set the initial model");
        ControllableOcrRecognition recognition;
        recognition.m_ready = true;
        recognition.holdParagraphs = true;
        PromptRecorder recorder;
        BackgroundCopyResult copy;
        auto session = makeTextSession(recognition, recorder);
        session->activate(ScreenshotRecognitionSessionController::Mode::Text);
        auto old = std::make_shared<ScreenshotOcrPresentation>();
        old->selection = QRect(0, 0, 64, 64);
        old->lines = {{QStringLiteral("old"), 1, QPolygonF(QRectF(0, 0, 40, 10))},
                      {QStringLiteral("result"), 1, QPolygonF(QRectF(0, 15, 40, 10))}};
        old->prepareForRendering();
        auto completeInitial = recognition.takeCompletion();
        require(static_cast<bool>(completeInitial), "start initial OCR");
        completeInitial({old});
        require(session->applyTextRecognitionModel(QStringLiteral("medium"), false),
                "replace an already recognized result");
        if (running) {
            translation_tests::waitUntil([&] { return recognition.requests == 2; },
                                         "start replacement OCR before Copy");
            old->selectAll();
        }
        copy.start(*session);
        QCoreApplication::processEvents();
        require(!copy.ready && recognition.paragraphRequests == 0,
                "Copy must not format or publish the superseded text");
        translation_tests::waitUntil([&] { return recognition.requests == 2; },
                                     "start the queued replacement OCR");
        recognition.completeWithText(QStringLiteral("Replacement"));
        translation_tests::waitUntil([&] { return copy.ready; }, "complete the replacement copy");
        require(recognition.requests == 2 && copy.mime && copy.error.isEmpty() &&
                    copy.mime->text() == u"Replacement",
                "queued and running replacements supply exactly one fresh result");
    }
}

void changingTextRecognitionModelRefreshesOnlyTheCurrentResult() {
    using Mode = ScreenshotRecognitionSessionController::Mode;
    const snow_shot::storage::TextRecognitionSettings settings;
    const QString savedModel = settings.modelType();
    const auto restore = qScopeGuard([&] { settings.setModelType(savedModel); });
    require(settings.setModelType(QStringLiteral("small")), "start on Multilingual");
    ControllableOcrRecognition recognition;
    recognition.m_ready = true;
    PromptRecorder recorder;
    auto session = makeTextSession(recognition, recorder);
    session->activate(Mode::Text);
    recognition.completeWithText(QStringLiteral("Prior recognition"));
    session->beginTextEditing();
    session->setTextDraft(QStringLiteral("Edited result"));
    require(session->applyTextRecognitionModel(QStringLiteral("russian_v5"), false) &&
                settings.modelType() == QStringLiteral("russian_v5"),
            "toolbar model writes the app-wide model preference");
    QCoreApplication::processEvents();
    require(recognition.requests == 2 && session->textDraft() == QStringLiteral("Edited result"),
            "new OCR starts while the previous draft is still visible");
    recognition.completeWithError(QStringLiteral("Model download failed"));
    require(session->textDraft() == QStringLiteral("Edited result") &&
                recorder.statuses.contains(QStringLiteral("Model download failed")),
            "a model failure preserves the draft and reports the error");

    require(session->applyTextRecognitionModel(QStringLiteral("korean_v5"), false),
            "choose another model after failure");
    QCoreApplication::processEvents();
    auto superseded = recognition.takeCompletion();
    require(superseded && session->applyTextRecognitionModel(QStringLiteral("medium"), false),
            "change the model while the earlier request is pending");
    QCoreApplication::processEvents();
    ScreenshotOcrRecognitionResult stale;
    stale.error = QStringLiteral("Superseded error");
    superseded(std::move(stale));
    require(!recorder.statuses.contains(QStringLiteral("Superseded error")) &&
                session->textDraft() == QStringLiteral("Edited result"),
            "superseded recognition cannot publish over the current result");
    recognition.completeWithText(QStringLiteral("Refreshed OCR"));
    require(recognition.requests == 4 &&
                session->originalText() == QStringLiteral("Refreshed OCR") && !session->editing() &&
                session->workflowState().value(u"error").toString().isEmpty(),
            "successful replacement clears previous edits and publishes the new result");

    require(session->applyTextRecognitionModel(QStringLiteral("small"), false),
            "start recognition before switching to a different image");
    QCoreApplication::processEvents();
    auto priorImage = recognition.takeCompletion();
    require(static_cast<bool>(priorImage), "capture the old image completion");
    const QImage image(64, 64, QImage::Format_RGB32);
    session->setTarget({QStringLiteral("other-image"), image, QRectF(0, 0, 64, 64)});
    session->activate(Mode::Text);
    ScreenshotOcrRecognitionResult oldImage;
    oldImage.error = QStringLiteral("Outgoing image error");
    priorImage(std::move(oldImage));
    recognition.completeWithText(QStringLiteral("Other image"));
    require(session->originalText() == QStringLiteral("Other image") &&
                !recorder.statuses.contains(QStringLiteral("Outgoing image error")),
            "an outgoing screenshot cannot publish after changing targets");

    session->setTarget({QStringLiteral("image-without-result"), image, QRectF(0, 0, 64, 64)});
    session->activate(Mode::Text);
    require(session->applyTextRecognitionModel(QStringLiteral("korean_v5"), false),
            "queue a model refresh before the initial request completes");
    const int requestsBeforeReactivation = recognition.requests;
    session->activate(Mode::Text);
    require(recognition.requests == requestsBeforeReactivation,
            "same-image activation waits for the queued refresh");
    QCoreApplication::processEvents();
    require(recognition.requests == requestsBeforeReactivation + 1,
            "same-image activation starts exactly one replacement request");
    recognition.completeWithText(QStringLiteral("Refreshed after activation"));
    require(session->originalText() == QStringLiteral("Refreshed after activation"),
            "the queued refresh publishes after reactivating the same image");
}

#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
void backgroundCopyUsesSuccessfulTranslationRetry() {
    const snow_shot::storage::ScreenshotTranslationSettings settings;
    const auto saved = settings.configuration();
    const bool savedImageCopy = settings.copyTranslationResultsAsImage();
    const auto restore = qScopeGuard([&] {
        settings.setConfiguration(saved);
        settings.setCopyTranslationResultsAsImage(savedImageCopy);
    });
    require(settings.setCopyTranslationResultsAsImage(false) &&
                settings.setConfiguration({QStringLiteral("en"), QStringLiteral("zh-Hans"),
                                           QStringLiteral("general"), QStringLiteral("original")}),
            "configure translation retry");
    translation_tests::Server server;
    SnowShotApiClient client(server.url());
    ControllableOcrRecognition recognition;
    recognition.m_ready = true;
    PromptRecorder recorder;
    BackgroundCopyResult copy;
    auto session = makeTextSession(recognition, recorder);
    session->setProviders(&recognition, nullptr, &client);
    session->activate(ScreenshotRecognitionSessionController::Mode::Text);
    recognition.completeWithText(QStringLiteral("Source"));
    session->beginTextTranslation();
    translation_tests::waitUntil([&] { return server.streams.size() == 1; }, "start translation");
    server.fail(0);
    translation_tests::waitUntil(
        [&] { return !session->workflowState().value(u"error").toString().isEmpty(); },
        "record the first translation failure");
    session->applyTextTargetLanguage(QStringLiteral("fr"));
    translation_tests::waitUntil([&] { return server.streams.size() == 2; },
                                 "retry with a different target language");
    server.delta(1, QStringLiteral("Bonjour"));
    server.finish(1);
    translation_tests::waitUntil(
        [&] { return session->cachedCompletedTranslationText() == u"Bonjour"; },
        "complete the replacement translation");
    copy.start(*session);
    translation_tests::waitUntil([&] { return copy.ready; }, "copy the successful retry");
    require(copy.error.isEmpty() && copy.mime && copy.mime->text() == u"Bonjour" &&
                server.streams.size() == 2 &&
                session->workflowState().value(u"error").toString().isEmpty(),
            "the completed translation supersedes the previous error without another request");
}

void changingRecognitionModelRetranslatesTheNewText() {
    const snow_shot::storage::TextRecognitionSettings modelSettings;
    const snow_shot::storage::ScreenshotTranslationSettings translationSettings;
    const auto savedModel = modelSettings.modelType();
    const auto savedTranslation = translationSettings.configuration();
    const bool savedImageCopy = translationSettings.copyTranslationResultsAsImage();
    const bool savedOverlay = translationSettings.originalImageTranslationEnabled();
    const auto restore = qScopeGuard([&] {
        modelSettings.setModelType(savedModel);
        translationSettings.setConfiguration(savedTranslation);
        translationSettings.setCopyTranslationResultsAsImage(savedImageCopy);
        translationSettings.setOriginalImageTranslationEnabled(savedOverlay);
    });
    auto configuration = savedTranslation;
    configuration.modelId = QStringLiteral("free-translation");
    configuration.sourceLanguage = QStringLiteral("ru");
    configuration.targetLanguage = QStringLiteral("en");
    configuration.layoutProcessing = QStringLiteral("original");
    require(modelSettings.setModelType(QStringLiteral("small")) &&
                translationSettings.setOriginalImageTranslationEnabled(false) &&
                translationSettings.setCopyTranslationResultsAsImage(false) &&
                translationSettings.setConfiguration(configuration),
            "set the existing translation service and target language");
    translation_tests::Server server;
    server.streamPath = QByteArrayLiteral("/chat/completions");
    SnowShotApiClient client(server.url());
    SnowShotApiClientTestAccess::setFreeTranslationUrl(client, server.url());
    ControllableOcrRecognition recognition;
    recognition.m_ready = true;
    PromptRecorder recorder;
    auto session = makeTextSession(recognition, recorder);
    session->setProviders(&recognition, nullptr, &client);
    session->activate(ScreenshotRecognitionSessionController::Mode::Text);
    recognition.completeWithText(QStringLiteral("Старый текст"));
    session->beginTextTranslation();
    translation_tests::waitUntil([&] { return server.streams.size() == 1; },
                                 "start the original translation");
    require(session->applyTextRecognitionModel(QStringLiteral("russian_v5"), true),
            "choose Russian while the previous translation is streaming");
    QCoreApplication::processEvents();
    require(server.streams.size() == 1, "wait for the new OCR before translating");
    const QString refreshed = QStringLiteral("Новый текст");
    recognition.completeWithText(refreshed);
    translation_tests::waitUntil([&] { return server.streams.size() == 2; },
                                 "start translating the refreshed OCR");
    require(QJsonDocument(server.streams.at(1).body).toJson().contains(refreshed.toUtf8()) &&
                session->translating() && session->originalText() == refreshed &&
                translationSettings.configuration() == configuration,
            "the second translation uses the new source and existing preferences");
    bool translated = false;
    QObject::connect(session.get(), &ScreenshotRecognitionSessionController::translationCompleted,
                     [&] { translated = true; });
    server.delta(1, QStringLiteral("New text"));
    server.finish(1);
    translation_tests::waitUntil([&] { return translated; }, "refreshed translation completes");

    session->endTextTranslation();
    require(session->applyTextRecognitionModel(QStringLiteral("medium"), false),
            "start a model refresh in Text recognition");
    QCoreApplication::processEvents();
    const int requestsBeforeTranslation = recognition.requests;
    session->activate(ScreenshotRecognitionSessionController::Mode::Text);
    session->beginTextTranslation();
    require(recognition.requests == requestsBeforeTranslation && server.streams.size() == 2,
            "opening Text translation on the same image waits for the in-flight refresh");
    const QString latest = QStringLiteral("Третий текст");
    recognition.completeWithText(latest);
    translation_tests::waitUntil([&] { return server.streams.size() == 3; },
                                 "translate after the same image is reactivated");
    require(QJsonDocument(server.streams.at(2).body).toJson().contains(latest.toUtf8()) &&
                session->originalText() == latest,
            "the new translation receives the refreshed text from the same image");
    translated = false;
    server.delta(2, QStringLiteral("Third text"));
    server.finish(2);
    translation_tests::waitUntil([&] { return translated; }, "same-image translation completes");

    session->setTextDraft(QStringLiteral("Edited translation"));
    require(session->applyTextRecognitionModel(QStringLiteral("small"), true),
            "refresh OCR with an edited translation");
    translation_tests::waitUntil(
        [&] { return recognition.requests == requestsBeforeTranslation + 1; },
        "start the next model refresh");
    recognition.completeWithError(QStringLiteral("Model download failed"));
    require(!session->workflowState().value(u"error").toString().isEmpty() &&
                session->translating() && session->textDraft() == u"Edited translation",
            "the failed refresh leaves the edited translation visible");
    BackgroundCopyResult copy;
    copy.start(*session);
    translation_tests::waitUntil([&] { return copy.ready; }, "copy after a failed model refresh");
    require(copy.mime && copy.mime->text() == u"Edited translation" && copy.error.isEmpty() &&
                server.streams.size() == 3 && recognition.requests == requestsBeforeTranslation + 1,
            "copy preserves the edited translation without retrying the failed refresh");
}
#endif

void copyingBeforeOcrCompletesPreservesWorkflowResult() {
    ControllableOcrRecognition recognition;
    recognition.m_ready = true;
    PromptRecorder recorder;
    auto session = makeTextSession(recognition, recorder);
    session->activate(ScreenshotRecognitionSessionController::Mode::Text);
    require(recognition.requests == 1 && session->workflowState().value(u"busy").toBool(),
            "hold the OCR request open while attempting to copy");

    const auto previousClipboard = QStringLiteral("Previous clipboard");
    QApplication::clipboard()->setText(previousClipboard);
    require(!session->copyToClipboard(ScreenshotRecognitionCopy::Result) &&
                recorder.statuses.contains(session->clipboardUnavailableMessage()) &&
                QApplication::clipboard()->text() == previousClipboard,
            "an early Copy reports that no result is ready and preserves the clipboard");

    const auto text = QStringLiteral("Recognized text");
    recognition.completeWithText(text);
    const auto status = session->workflowState();
    require(!status.value(u"busy").toBool() && status.value(u"error").toString().isEmpty() &&
                session->workflowResult().value(u"text").toString() == text,
            "an early Copy does not turn the completed OCR workflow into a failure");
}

void sourceCopyRespectsRecognitionAvailability() {
    ControllableOcrRecognition recognition;
    PromptRecorder recorder;
    auto session = makeTextSession(recognition, recorder);
    const auto key = QStringLiteral("oversized");
    const QImage image(3840, 2161, QImage::Format_Grayscale8);
    session->setTarget({key, image, QRectF(QPointF{}, image.size())});
    QApplication::clipboard()->setText(QStringLiteral("Previous clipboard"));
    const auto activateCopy = [&] {
        session->activate(
            ScreenshotRecognitionSessionController::Mode::Text,
            ScreenshotClipboardService::reservePublication(QApplication::clipboard()));
    };
    activateCopy();
    require(!session->active() && recognition.requests == 0 &&
                QApplication::clipboard()->text() == QStringLiteral("Previous clipboard"),
            "an oversized uncached target cannot start OCR or copy");
    ScreenshotRecognitionResults cached;
    cached.key = key;
    auto source = std::make_shared<ScreenshotOcrPresentation>();
    source->lines.append({QStringLiteral("Cached text"), 1.0, QPolygonF(QRectF(0, 0, 50, 20))});
    cached.text = ScreenshotOcrRecognitionResult{source};
    session->seedRecognitionResults(std::move(cached));
    activateCopy();
    require(session->active() && recognition.requests == 0,
            "an oversized cached target requires no new OCR request");
    translation_tests::waitUntil(
        [] { return QApplication::clipboard()->text() == QStringLiteral("Cached text"); },
        "a cached source remains available even when the image exceeds the OCR limit");

    const snow_shot::storage::TextRecognitionSettings settings;
    const auto previousFormatting = settings.defaultFormatting();
    const auto previousPunctuation = settings.defaultPunctuation();
    const auto restore = qScopeGuard([&] {
        settings.setDefaultFormatting(previousFormatting);
        settings.setDefaultPunctuation(previousPunctuation);
    });
    require(settings.setDefaultFormatting(QStringLiteral("remove")) &&
                settings.setDefaultPunctuation(QStringLiteral("full")),
            "enable OCR transformations that would change imported text");
    auto document = std::make_shared<QTextDocument>();
    const auto original = QStringLiteral("First line!\nSecond line?");
    document->setHtml(QStringLiteral("<p><b>First line!</b></p><p>Second line?</p>"));
    session->setTarget(
        {QStringLiteral("formatted"), image, QRectF(QPointF{}, image.size()), document, original});
    activateCopy();
    require(QApplication::clipboard()->text() == original && recognition.requests == 0,
            "explicit copy preserves imported line breaks and punctuation");
}

void smartTypesettingUsesRecognizedLayout() {
    ControllableOcrRecognition recognition;
    PromptRecorder recorder;
    auto controller = makeTextSession(recognition, recorder);
    auto presentation = std::make_shared<ScreenshotOcrPresentation>();
    presentation->selection = QRect(0, 0, 400, 150);
    presentation->lines = {
        {QStringLiteral("This is trans-"), 1.0, {{0, 0}, {160, 0}, {160, 20}, {0, 20}}},
        {QStringLiteral("lation continued!"), 1.0, {{0, 24}, {180, 24}, {180, 44}, {0, 44}}},
        {QStringLiteral("Separate paragraph."), 1.0, {{0, 100}, {180, 100}, {180, 120}, {0, 120}}},
    };
    presentation->prepareForRendering();
    ScreenshotRecognitionResults cached;
    cached.key = QStringLiteral("session");
    cached.text = ScreenshotOcrRecognitionResult{presentation};
    controller->seedRecognitionResults(cached);
    controller->activate(ScreenshotRecognitionSessionController::Mode::Text);
    const QString original = controller->originalText();
    controller->applyTextFormatting(QStringLiteral("smart"));
    QCoreApplication::processEvents();
    const QString expected = QStringLiteral("This is translation continued!\nSeparate paragraph.");
    require(controller->editing() && controller->textDraft() == expected,
            "Smart Typesetting enters editing and uses OCR geometry to merge paragraphs");
    require(controller->originalText() == original && recognition.requests == 0,
            "Smart Typesetting preserves original recognition without requesting OCR again");
    controller->undoTextEdit();
    require(controller->textDraft() == original, "Smart Typesetting is a single undo step");
    controller->redoTextEdit();
    require(controller->textDraft() == expected, "Smart Typesetting can be redone");
    controller->applyTextFormatting(QStringLiteral("smart"));
    controller->applyTextPunctuation(QStringLiteral("full"));
    require(controller->textDraft() == QStringLiteral("This is translation continued") +
                                           QChar(0xFF01) + QStringLiteral("\nSeparate paragraph") +
                                           QChar(0xFF0E),
            "punctuation conversion preserves smart paragraph layout");
    controller->resetTextEditing();
    require(controller->textDraft() == original, "reset restores original OCR line breaks");

    const snow_shot::storage::TextRecognitionSettings settings;
    const QString priorFormatting = settings.defaultFormatting();
    const QString priorPunctuation = settings.defaultPunctuation();
    require(settings.setDefaultFormatting(QStringLiteral("smart")) &&
                settings.setDefaultPunctuation(QStringLiteral("full")),
            "Smart Typesetting is a supported OCR default");
    ScreenshotRecognitionWindow window({});
    auto defaultController = makeTextSession(recognition, recorder, &window);
    defaultController->seedRecognitionResults(cached);
    defaultController->activate(ScreenshotRecognitionSessionController::Mode::Text);
    require(recognition.paragraphRequests == 1, "recognition activation never groups paragraphs");
    QString copied;
    require(defaultController->prepareSmartClipboard(nullptr, true,
                                                     [&](auto mime) { copied = mime->text(); }),
            "smart copy is explicitly prepared");
    require(copied.isEmpty(), "smart copy waits for grouping");
    std::optional<bool> published;
    require(defaultController->copySourceTextToClipboard(
                0, [&](bool success) { published = success; }) &&
                !published.has_value(),
            "explicit smart copy waits for the same pending grouping");
    QApplication::clipboard()->setText(QStringLiteral("Newer clipboard"));
    QCoreApplication::processEvents();
    require(published == false &&
                QApplication::clipboard()->text() == QStringLiteral("Newer clipboard"),
            "supersession during grouping completes the copy without replacing newer text");
    const QString expectedDefault = snow_shot::presentation::convertOcrPunctuation(expected, true);
    require(defaultController->recognitionClipboardMimeData()->text() == expectedDefault,
            "default Smart Typesetting copy uses the same paragraphs as the toolbar");
    require(copied == expectedDefault && recognition.paragraphRequests == 2,
            "one on-demand request per source");
    window.setOcrPresentation(presentation);
    require(window.copyVisibleContentToClipboard(), "recognition window accepts smart copy");
    translation_tests::waitUntil(
        [&] { return QApplication::clipboard()->text() == expectedDefault; },
        "recognition window copy applies default Smart Typesetting and punctuation");
    presentation->beginTextSelection(ScreenshotOcrTextPosition{0, 8});
    presentation->updateTextSelection(ScreenshotOcrTextPosition{1, 6});
    presentation->finishTextSelection();
    const QString selection = QStringLiteral("trans-\nlation");
    require(window.copyVisibleContentToClipboard() &&
                QApplication::clipboard()->text() == selection &&
                defaultController->recognitionClipboardMimeData(presentation.get())->text() ==
                    selection &&
                defaultController->recognitionClipboardMimeData()->text() == selection,
            "copying an OCR selection keeps its line breaks and hyphen with Smart Typesetting set");
    published.reset();
    require(
        defaultController->copySourceTextToClipboard(0, [&](bool success) { published = success; }),
        "explicit source copy accepts the cached smart grouping");
    translation_tests::waitUntil([&] { return published.has_value(); },
                                 "explicit source copy finishes clipboard publication");
    require(*published && QApplication::clipboard()->text() == expectedDefault &&
                presentation->selectedText() == selection && recognition.paragraphRequests == 2,
            "explicit source copy reuses smart grouping and preserves the visible selection");
    const auto automaticCopy = defaultController->recognitionClipboardMimeData(
        presentation.get(), /*copyFullTextResult=*/true);
    require(automaticCopy && automaticCopy->text() == expectedDefault &&
                presentation->selectedText() == selection,
            "automatic copy uses both defaults on the complete result with a selection present");
    presentation->selectAll();
    require(window.copyVisibleContentToClipboard() && QApplication::clipboard()->text() == original,
            "selecting all and copying keeps the original OCR text");
    presentation->clearTextSelection();
    defaultController->beginTextEditing();
    require(defaultController->textDraft() == expectedDefault,
            "default Smart Typesetting applies on the first edit entry");
    defaultController->undoTextEdit();
    require(defaultController->textDraft() == original,
            "one undo reverses default Smart Typesetting and punctuation together");
    defaultController->redoTextEdit();
    require(defaultController->textDraft() == expectedDefault,
            "default Smart Typesetting can be redone");
    require(settings.setDefaultFormatting(priorFormatting) &&
                settings.setDefaultPunctuation(priorPunctuation),
            "restore OCR defaults after Smart Typesetting coverage");
}

std::shared_ptr<ScreenshotOcrPresentation> splitWordPresentation() {
    auto presentation = std::make_shared<ScreenshotOcrPresentation>();
    presentation->selection = QRect(0, 0, 64, 64);
    presentation->lines = {
        {QStringLiteral("Text recog-"), 1, {{0, 0}, {60, 0}, {60, 10}, {0, 10}}},
        {QStringLiteral("nition"), 1, {{0, 15}, {40, 15}, {40, 25}, {0, 25}}},
    };
    presentation->prepareForRendering();
    return presentation;
}

void pendingTypesettingUsesExplicitPunctuation() {
    const snow_shot::storage::TextRecognitionSettings settings;
    const auto formatting = settings.defaultFormatting();
    const auto punctuation = settings.defaultPunctuation();
    const auto restore = qScopeGuard([&] {
        settings.setDefaultFormatting(formatting);
        settings.setDefaultPunctuation(punctuation);
    });
    require(settings.setDefaultFormatting(QStringLiteral("smart")) &&
                settings.setDefaultPunctuation(QStringLiteral("full")),
            "use smart formatting with a deferred punctuation default");
    for (const auto& choice : {QStringLiteral("half"), QStringLiteral("none"), QString{}}) {
        ControllableOcrRecognition recognition;
        recognition.holdParagraphs = true;
        ScreenshotRecognitionWindow window({});
        ScreenshotRecognitionTextState state;
        ScreenshotRecognitionSessionActions actions;
        actions.ensureContent = [&] { return &window; };
        actions.setRecognitionTextState = [&](const auto& current) { state = current; };
        using Session = ScreenshotRecognitionSessionController;
        Session session(&recognition, nullptr, nullptr, std::move(actions));
        QImage image(64, 64, QImage::Format_ARGB32);
        image.fill(Qt::white);
        session.setTarget({QStringLiteral("punctuation"), image, QRectF(image.rect())});
        session.activate(Session::Mode::Text);
        auto preview = splitWordPresentation();
        preview->setLineText(1, QStringLiteral("nition!"));
        recognition.takeCompletion()({preview});
        session.beginTextEditing();
        require(bool(recognition.pendingParagraph), "hold default grouping until after a choice");
        if (choice.isEmpty()) {
            session.applyTextPunctuation(QStringLiteral("full"));
            require(session.textDraft() == u"Text recog\uFF0D\nnition\uFF01",
                    "a punctuation edit is immediately visible while grouping is pending");
        }
        session.applyTextPunctuation(choice);
        require(session.textDraft() == u"Text recog-\nnition!", "apply the latest choice");
        recognition.pendingParagraph({{{0, 1}}, {}});
        require(session.textDraft() == u"Text recognition!" && state.formatting == u"smart" &&
                    state.punctuation == (choice == u"half" ? choice : QString{}) &&
                    recognition.paragraphRequests == 1,
                "group once with the latest explicit punctuation, including a no-op or clear");
        session.undoTextEdit();
        require(session.textDraft() == u"Text recog-\nnition!" && state.canUndo == choice.isEmpty(),
                "only visible punctuation changes add separate undo steps");
    }
}

void workflowRejectsUnavailableTypesetting() {
    using Session = ScreenshotRecognitionSessionController;
    ControllableOcrRecognition recognition;
    recognition.holdParagraphs = true;
    PromptRecorder recorder;
    auto session = makeTextSession(recognition, recorder);
    session->activate(Session::Mode::Text);
    recognition.takeCompletion()({splitWordPresentation()});
    const QJsonObject typeset{{QStringLiteral("action"), QStringLiteral("format")},
                              {QStringLiteral("value"), QStringLiteral("smart")}};
    require(session->editWorkflow({{QStringLiteral("action"), QStringLiteral("set_text")},
                                   {QStringLiteral("text"), QStringLiteral("Manual\nedit")}}),
            "replace the recognized draft through the workflow");
    require(!session->editWorkflow(typeset) && session->textDraft() == u"Manual\nedit" &&
                recognition.paragraphRequests == 0,
            "a workflow cannot accept smart layout for a manually replaced draft");
    session->endTextEditing();
    require(!session->editWorkflow(typeset) && !session->editing(),
            "a rejected workflow command leaves the preview open");
    session->beginTextEditing();
    session->undoTextEdit();
    require(session->editWorkflow(typeset) && recognition.paragraphRequests == 1 &&
                recognition.pendingParagraph,
            "undo restores the source mapping and allows asynchronous smart layout");
    recognition.pendingParagraph({{{0, 1}}, {}});
    require(session->textDraft() == u"Text recognition", "apply the accepted workflow command");
}

void quickConversionUsesPreviewSelection() {
    const snow_shot::storage::TextRecognitionSettings settings;
    const auto formatting = settings.defaultFormatting();
    const auto punctuation = settings.defaultPunctuation();
    const auto restore = qScopeGuard([&] {
        settings.setDefaultFormatting(formatting);
        settings.setDefaultPunctuation(punctuation);
    });
    require(settings.setDefaultFormatting(QStringLiteral("remove")) &&
                settings.setDefaultPunctuation(QStringLiteral("full")),
            "configure defaults that would move a preview selection");
    ControllableOcrRecognition recognition;
    PromptRecorder recorder;
    ScreenshotRecognitionWindow window({});
    auto session = makeTextSession(recognition, recorder, &window);
    auto preview = std::make_shared<ScreenshotOcrPresentation>();
    preview->selection = QRect(0, 0, 64, 64);
    preview->lines = {
        {QStringLiteral("snow snow!"), 1, {{0, 0}, {60, 0}, {60, 10}, {0, 10}}},
        {QStringLiteral("middle"), 1, {{0, 20}, {60, 20}, {60, 30}, {0, 30}}},
        {QStringLiteral("ice"), 1, {{0, 40}, {60, 40}, {60, 50}, {0, 50}}},
    };
    preview->prepareForRendering();
    ScreenshotRecognitionResults cached;
    cached.key = QStringLiteral("session");
    cached.text = ScreenshotOcrRecognitionResult{preview};
    session->seedRecognitionResults(cached);
    session->activate(ScreenshotRecognitionSessionController::Mode::Text);
    const auto original = session->originalText();
    const auto selectSecondWord = [&] {
        preview->beginTextSelection(ScreenshotOcrTextPosition{0, 5});
        preview->updateTextSelection(ScreenshotOcrTextPosition{0, 9});
        preview->finishTextSelection();
    };
    selectSecondWord();
    session->setShowOriginalImage(true);
    session->convertTextCase(snow_shot::OcrCaseConversion::Uppercase);
    require(session->editing() && !session->showOriginalImage() &&
                session->textDraft() == u"snow SNOW!\nmiddle\nice" &&
                session->originalText() == original,
            "convert the second occurrence and leave unselected punctuation and lines intact");
    session->undoTextEdit();
    require(session->textDraft() == original, "one undo restores the exact preview text");

    session->endTextEditing();
    preview->beginTextSelection(ScreenshotOcrTextPosition{0, 5});
    preview->updateTextSelection(ScreenshotOcrTextPosition{1, 6});
    preview->finishTextSelection();
    session->convertTextCase(snow_shot::OcrCaseConversion::Uppercase);
    require(session->textDraft() == u"snow SNOW!\nMIDDLE\nice",
            "convert a continuous preview selection across lines");
    session->convertTextCase(snow_shot::OcrCaseConversion::TitleCase);
    require(session->textDraft() == u"snow Snow!\nMiddle\nice",
            "the next conversion keeps the same multiline selection in the editor");
    session->convertTextCase(snow_shot::OcrCaseConversion::Lowercase);
    require(session->textDraft() == original, "lowercase respects the transferred selection");

    session->endTextEditing();
    preview->clearTextSelection();
    for (const int top : {0, 40}) {
        preview->beginLineBoxSelection(QPointF(-1, top - 1));
        preview->updateLineBoxSelection(QRectF(-1, top - 1, 62, 12));
        preview->finishLineBoxSelection();
    }
    session->convertTextCase(snow_shot::OcrCaseConversion::TitleCase);
    require(session->textDraft() == u"Snow Snow!\nmiddle\nIce",
            "a box selection converts disjoint lines without touching skipped words");
    const auto selected = window.textSelectionClipboardMimeData();
    require(selected && selected->text() == u"Snow Snow!\nIce",
            "Copy follows the visible disjoint ranges");
    session->convertTextCase(snow_shot::OcrCaseConversion::Uppercase);
    require(session->textDraft() == u"SNOW SNOW!\nmiddle\nICE",
            "a second conversion still excludes the middle line");
    session->undoTextEdit();
    require(session->textDraft() == u"Snow Snow!\nmiddle\nIce",
            "repeated conversion remains independently undoable");
    session->undoTextEdit();
    require(session->textDraft() == original, "undo restores both ranges in one step");
    session->applyTextFormatting(QStringLiteral("remove"));
    session->endTextEditing();
    preview->beginTextSelection(ScreenshotOcrTextPosition{2, 0});
    preview->updateTextSelection(ScreenshotOcrTextPosition{2, 3});
    preview->finishTextSelection();
    session->convertTextCase(snow_shot::OcrCaseConversion::Uppercase);
    require(session->textDraft() == u"snow snow!middleICE",
            "map preview positions across removed line breaks");

    const auto changed = QStringLiteral("snow snow snow!");
    session->setTextDraft(changed);
    session->endTextEditing();
    selectSecondWord();
    recorder.statuses.clear();
    session->convertTextCase(snow_shot::OcrCaseConversion::Uppercase);
    require(session->editing() && session->textDraft() == changed &&
                recorder.statuses.size() == 1 && !recorder.statuses.front().isEmpty(),
            "an ambiguous selection prompts for reselection without changing the draft");
    session->undoTextEdit();
    require(session->textDraft() == u"snow snow!middleICE",
            "the prompt leaves the previous edit at the top of history");
}

void quickConversionEditsTheCurrentDraft() {
    ControllableOcrRecognition recognition;
    PromptRecorder recorder;
    ScreenshotRecognitionWindow window({});
    auto session = makeTextSession(recognition, recorder, &window);
    session->activate(ScreenshotRecognitionSessionController::Mode::Text);
    recognition.takeCompletion()({splitWordPresentation()});
    session->convertTextCase(snow_shot::OcrCaseConversion::Uppercase);
    require(session->editing() && session->textDraft() == u"TEXT RECOG-\nNITION",
            "a preview without a selection converts all recognized text");
    auto* editor = window.findChild<QTextEdit*>(QStringLiteral("screenshotOcrEditor"));
    require(editor, "quick conversion opens the editable draft");
    const auto edited = QStringLiteral("Keep straße Mixed");
    session->setTextDraft(edited);
    auto cursor = editor->textCursor();
    cursor.setPosition(11);
    cursor.setPosition(5, QTextCursor::KeepAnchor);
    editor->setTextCursor(cursor);
    session->convertTextCase(snow_shot::OcrCaseConversion::Uppercase);
    require(session->textDraft() == u"Keep STRASSE Mixed" &&
                editor->textCursor().selectedText() == u"STRASSE" &&
                editor->textCursor().anchor() == 12 && editor->textCursor().position() == 5,
            "a reversed selection tracks an uppercase expansion");
    session->convertTextCase(snow_shot::OcrCaseConversion::Uppercase);
    session->undoTextEdit();
    require(session->textDraft() == edited,
            "an unchanged command adds no history and one undo retains earlier edits");
    session->redoTextEdit();
    require(session->textDraft() == u"Keep STRASSE Mixed", "redo restores the entire conversion");
    session->setTextDraft(QStringLiteral("THE ART\nOF SNOW!"));
    session->applyTextFormatting(QStringLiteral("keep"));
    session->applyTextPunctuation(QStringLiteral("full"));
    editor->moveCursor(QTextCursor::Start);
    session->convertTextCase(snow_shot::OcrCaseConversion::TitleCase);
    session->applyTextPunctuation(QStringLiteral("half"));
    require(session->textDraft() == u"The Art\nOf Snow!",
            "later punctuation changes retain the converted capitalization");
    session->convertTextCase(snow_shot::OcrCaseConversion::Lowercase);
    require(session->textDraft() == u"the art\nof snow!", "lowercase applies to the whole draft");
    session->convertTextCase(snow_shot::OcrCaseConversion::Uppercase);
    session->undoTextEdit();
    session->convertTextCase(snow_shot::OcrCaseConversion::Lowercase);
    session->redoTextEdit();
    require(session->textDraft() == u"THE ART\nOF SNOW!", "unchanged conversion preserves redo");
}

void quickConversionCancelsPendingTypesetting() {
    const snow_shot::storage::TextRecognitionSettings settings;
    const auto saved = settings.defaultFormatting();
    const auto restore = qScopeGuard([&] { settings.setDefaultFormatting(saved); });
    require(settings.setDefaultFormatting(QStringLiteral("smart")), "enable smart formatting");
    for (const bool noChange : {false, true}) {
        ControllableOcrRecognition recognition;
        recognition.holdParagraphs = true;
        PromptRecorder recorder;
        auto session = makeTextSession(recognition, recorder);
        session->activate(ScreenshotRecognitionSessionController::Mode::Text);
        auto preview = splitWordPresentation();
        if (noChange) {
            preview->setLineText(0, QStringLiteral("TEXT RECOG-"));
            preview->setLineText(1, QStringLiteral("NITION"));
        }
        recognition.takeCompletion()({preview});
        session->beginTextEditing();
        require(bool(recognition.pendingParagraph), "hold the smart typesetting result");
        session->convertTextCase(snow_shot::OcrCaseConversion::Uppercase);
        recognition.pendingParagraph({{{0, 1}}, {}});
        QCoreApplication::processEvents();
        require(session->textDraft() == u"TEXT RECOG-\nNITION",
                "delayed Smart Typesetting cannot overwrite a case conversion");
    }
}

void caseConversionRespectsEditsDuringToolbarRefresh() {
    using Session = ScreenshotRecognitionSessionController;
    ControllableOcrRecognition recognition;
    recognition.holdParagraphs = true;
    PromptRecorder recorder;
    ScreenshotRecognitionWindow window({});
    auto session = makeTextSession(recognition, recorder, &window);
    session->activate(Session::Mode::Text);
    recognition.takeCompletion()({splitWordPresentation()});
    session->convertTextCase(snow_shot::OcrCaseConversion::Uppercase);
    auto* editor = window.findChild<QTextEdit*>(QStringLiteral("screenshotOcrEditor"));
    require(editor, "case conversion opens the editor");
    editor->selectAll();
    session->applyTextFormatting(QStringLiteral("smart"));
    require(bool(recognition.pendingParagraph), "wait for smart formatting");
    QObject::connect(
        session.get(), &Session::workflowStateChanged, editor,
        [&] {
            session->setTextDraft(QStringLiteral("Replacement by a state observer"));
            editor->moveCursor(QTextCursor::Start);
        },
        Qt::SingleShotConnection);
    session->convertTextCase(snow_shot::OcrCaseConversion::Uppercase);
    require(session->textDraft() == u"Replacement by a state observer" &&
                !editor->textCursor().hasSelection() && editor->textCursor().position() == 0,
            "canceling pending formatting must not reapply old ranges to a replacement draft");
}

void quickConversionComposesWithParagraphs() {
    using snow_shot::OcrCaseConversion;
    ControllableOcrRecognition recognition;
    recognition.paragraphResult.groups = {{0, 1}};
    PromptRecorder recorder;
    ScreenshotRecognitionWindow window({});
    auto session = makeTextSession(recognition, recorder, &window);
    session->activate(ScreenshotRecognitionSessionController::Mode::Text);
    auto preview = splitWordPresentation();
    preview->lines[0].text = QStringLiteral("straße recog-");
    preview->lines[1].text = QStringLiteral("nition!");
    preview->prepareForRendering();
    recognition.takeCompletion()({preview});
    session->convertTextCase(OcrCaseConversion::Uppercase);
    session->applyTextFormatting(QStringLiteral("smart"));
    QCoreApplication::processEvents();
    require(session->textDraft() == u"STRASSE RECOGNITION!",
            "smart uses the original join decision and current case after an expansion");
    session->applyTextPunctuation(QStringLiteral("full"));
    session->endTextEditing();
    preview->beginTextSelection(ScreenshotOcrTextPosition{0, 7});
    preview->updateTextSelection(ScreenshotOcrTextPosition{1, 6});
    preview->finishTextSelection();
    session->convertTextCase(OcrCaseConversion::TitleCase);
    require(session->textDraft() == u"STRASSE Recognition\uFF01",
            "source positions follow expansions, dehyphenation and punctuation");
    session->applyTextFormatting(QStringLiteral("keep"));
    session->applyTextPunctuation(QStringLiteral("none"));
    require(session->textDraft() == u"STRASSE Recog-\nnition!",
            "unformatting restores hidden characters while retaining the new capitalization");
    session->applyTextFormatting(QStringLiteral("smart"));
    require(session->textDraft() == u"STRASSE Recognition!" && recognition.paragraphRequests == 1,
            "cached paragraph layout projects the latest draft");
    session->setTextDraft(QStringLiteral("Manual\ncorrection"));
    session->applyTextFormatting(QStringLiteral("remove"));
    session->applyTextFormatting(QStringLiteral("smart"));
    require(session->textDraft() == u"Manualcorrection",
            "stale source layout must not replace manual edits");
}

void normalizedPreviewRetainsOcrCoordinates() {
    const snow_shot::storage::TextRecognitionSettings settings;
    const auto formatting = settings.defaultFormatting();
    const auto punctuation = settings.defaultPunctuation();
    const auto restore = qScopeGuard([&] {
        settings.setDefaultFormatting(formatting);
        settings.setDefaultPunctuation(punctuation);
    });
    require(settings.setDefaultFormatting(QStringLiteral("smart")) &&
                settings.setDefaultPunctuation(QStringLiteral("full")),
            "enable smart grouping and punctuation");
    ControllableOcrRecognition recognition;
    recognition.paragraphResult.groups = {{0, 1}};
    PromptRecorder recorder;
    ScreenshotRecognitionWindow window({});
    auto session = makeTextSession(recognition, recorder, &window);
    session->activate(ScreenshotRecognitionSessionController::Mode::Text);
    auto preview = splitWordPresentation();
    preview->lines[0].text = QStringLiteral("a\u00a0b!\r\nstraße recog-");
    preview->prepareForRendering();
    recognition.takeCompletion()({preview});
    session->beginTextEditing();
    QCoreApplication::processEvents();
    require(session->textDraft() == u"a b\uFF01\nstraße recognition",
            "Qt normalization preserves default grouping, dehyphenation and punctuation");

    const auto convert = [&](int line, int start, int end) {
        session->endTextEditing();
        preview->beginTextSelection(ScreenshotOcrTextPosition{line, start});
        preview->updateTextSelection(ScreenshotOcrTextPosition{line, end});
        preview->finishTextSelection();
        session->convertTextCase(snow_shot::OcrCaseConversion::Uppercase);
    };
    convert(0, 6, 12);
    convert(1, 0, 6);
    require(session->textDraft() == u"a b\uFF01\nSTRASSE recogNITION" &&
                recorder.statuses.isEmpty(),
            "preview offsets compose CRLF folding with case expansion across grouped lines");
    session->applyTextFormatting(QStringLiteral("keep"));
    require(session->textDraft() == u"a b\uFF01\nSTRASSE recog\uFF0D\nNITION" &&
                session->originalText() == u"a\u00a0b!\r\nstraße recog-\nnition",
            "restoring line breaks retains the exact recognition source and the edited draft");
}

void historyPublishesFormattingWithoutTextChanges() {
    ControllableOcrRecognition recognition;
    int changes = 0;
    ScreenshotRecognitionTextState state;
    ScreenshotRecognitionSessionActions actions;
    actions.setRecognitionTextState = [&](const auto& current) { state = current; };
    using Session = ScreenshotRecognitionSessionController;
    Session session(&recognition, nullptr, nullptr, std::move(actions));
    QImage image(64, 64, QImage::Format_ARGB32);
    image.fill(Qt::white);
    session.setTarget({QStringLiteral("history"), image, QRectF(image.rect())});
    session.activate(Session::Mode::Text);
    recognition.completeWithText(QStringLiteral("text"));
    session.beginTextEditing();
    session.setTextDraft(QStringLiteral("te\nxt"));
    session.applyTextFormatting(QStringLiteral("remove"));
    require(session.textDraft() == u"text" && !state.canTypeset, "hide the manually added break");
    QObject::connect(&session, &Session::textDraftChanged, &session, [&] { ++changes; });
    session.resetTextEditing();
    require(state.formatting.isEmpty() && state.canTypeset && !state.canRedo,
            "reset source mapping");
    session.undoTextEdit();
    require(state.formatting == u"remove" && !state.canTypeset && state.canRedo,
            "undo restores formatting and enables Redo without changing the draft");
    session.redoTextEdit();
    require(state.formatting.isEmpty() && state.canTypeset && !state.canRedo && changes == 0,
            "redo restores source mapping without emitting a spurious text change");
}

void verifySelectedTableCells(ScreenshotRecognitionWindow::PresentationMode mode) {
    using snow_shot::OcrCaseConversion;
    QWidget host;
    host.resize(360, 160);
    host.show();
    int resultsCopied = 0;
    ScreenshotRecognitionWindowActions actions;
    actions.resultCopied = [&] { ++resultsCopied; };
    ScreenshotRecognitionWindow window(std::move(actions), &host, mode);
    window.setOriginalImagePreviewSuppressed(true);
    require(window.present({QGuiApplication::primaryScreen(), &host, host.rect(),
                            QRectF(host.rect()), mode, 1.0}),
            "present the formatted preview");
    ControllableOcrRecognition recognition;
    PromptRecorder recorder;
    auto session = makeTextSession(recognition, recorder, &window);
    auto doc = std::make_shared<QTextDocument>();
    doc->setHtml(QStringLiteral("<table><tr><td>aa</td><td>bb</td></tr>"
                                "<tr><td>cc</td><td>dd</td></tr></table>"));
    QImage image(host.size(), QImage::Format_ARGB32);
    image.fill(Qt::white);
    auto source = doc->toPlainText();
    if (mode == ScreenshotRecognitionWindow::PresentationMode::EmbeddedChild)
        source.replace(u'\n', QStringLiteral("\r\n"));
    session->setTarget({QStringLiteral("table"), image, QRectF(host.rect()), doc, source});
    session->activate(ScreenshotRecognitionSessionController::Mode::Text);
    auto* view = window.findChild<QGraphicsView*>(QStringLiteral("screenshotClipboardText"));
    require(view && !view->scene()->items().isEmpty(), "formatted preview has a text item");
    auto* item = qgraphicsitem_cast<QGraphicsTextItem*>(view->scene()->items().first());
    require(item && item->document() == doc.get(), "formatted document is active");
    auto cursor = doc->find(QStringLiteral("aa"));
    const auto* table = cursor.currentTable();
    require(table, "formatted cells form a table");
    cursor.setPosition(table->cellAt(0, 0).firstPosition());
    cursor.setPosition(table->cellAt(1, 0).lastPosition(), QTextCursor::KeepAnchor);
    require(cursor.hasComplexSelection(), "first column is a complex selection");
    item->setTextCursor(cursor);
    session->convertTextCase(OcrCaseConversion::Uppercase);
    require(session->textDraft() == u"\nAA\nbb\nCC\ndd\n" && session->originalText() == source,
            "only the first column changes, preserving the imported source line endings");
    auto* editor = window.findChild<QTextEdit*>(QStringLiteral("screenshotOcrEditor"));
    require(editor && editor->extraSelections().size() == 2,
            "both selected cells remain highlighted");
    window.window()->activateWindow();
    editor->setFocus();
    QApplication::processEvents();
    require(editor->hasFocus(), "the OCR editor receives keyboard Copy");
    auto* clipboard = QApplication::clipboard();
    clipboard->setText(QStringLiteral("previous"));
    for (auto type : {QEvent::KeyPress, QEvent::KeyRelease}) {
        PhysicalKeyEvent copy(type, Qt::Key_C, Qt::ControlModifier);
        QApplication::sendEvent(editor, &copy);
    }
    translation_tests::waitUntil([&] { return clipboard->text() == u"AA\nCC"; },
                                 "keyboard Copy uses only the highlighted cells");
    require(resultsCopied == 0 && editor->extraSelections().size() == 2,
            "copying the disjoint selection stays local and preserves the editor");
    auto next = editor->textCursor();
    next.setPosition(4);
    next.setPosition(6, QTextCursor::KeepAnchor);
    editor->setTextCursor(next);
    session->convertTextCase(OcrCaseConversion::Uppercase);
    require(editor->extraSelections().isEmpty() && session->textDraft() == u"\nAA\nBB\nCC\ndd\n",
            "a native selection replaces the previous box ranges");
}

void quickConversionUsesSelectedTableCells() {
    using Mode = ScreenshotRecognitionWindow::PresentationMode;
    verifySelectedTableCells(Mode::TopLevelWindow);
    verifySelectedTableCells(Mode::EmbeddedChild);
}

void freshCopyChecksReservationBeforeRendering() {
    for (const bool superseded : {true, false}) {
        ControllableOcrRecognition recognition;
        PromptRecorder recorder;
        auto session = makeTextSession(recognition, recorder);
        session->setTarget({QStringLiteral("unrendered"), {}, QRectF(0, 0, 32, 32)});
        const auto id = ScreenshotClipboardService::reservePublication(QApplication::clipboard());
        session->detachForCopy(ScreenshotRecognitionCopy::SourceText, false, id);
        const auto rendered = std::make_shared<std::atomic_bool>(false);
        session->setCopySourceRenderer(
            [rendered](const ScreenshotExportCancellation&) {
                rendered->store(true);
                return ScreenshotExportTaskResult{};
            },
            4096);
        if (superseded)
            static_cast<void>(
                ScreenshotClipboardService::reservePublication(QApplication::clipboard()));
        int completions = 0;
        session->prepareBackgroundCopy([&](auto mime, const QString& error) {
            require(!mime && error.isEmpty() == superseded,
                    "only a current render failure reports an error");
            ++completions;
        });
        translation_tests::waitUntil([&] { return completions; }, "finish the source render");
        require(completions == 1 && rendered->load() == !superseded && !recognition.requests,
                "only the current publication can render and invalid input never starts OCR");
    }
}

void backgroundCopyObservesDraftRevision() {
    const snow_shot::storage::TextRecognitionSettings settings;
    const auto saved = settings.defaultFormatting();
    const auto restore = qScopeGuard([&] { settings.setDefaultFormatting(saved); });
    require(settings.setDefaultFormatting(QStringLiteral("smart")), "enable smart formatting");
    enum class Change { None, Punctuation, Text };
    for (const auto change : {Change::None, Change::Punctuation, Change::Text}) {
        ControllableOcrRecognition recognition;
        recognition.holdParagraphs = true;
        PromptRecorder recorder;
        BackgroundCopyResult copy;
        auto session = makeTextSession(recognition, recorder);
        session->activate(ScreenshotRecognitionSessionController::Mode::Text);
        auto preview = splitWordPresentation();
        if (change == Change::Punctuation)
            preview->setLineText(1, QStringLiteral("nition!"));
        recognition.takeCompletion()({preview});
        session->beginTextEditing();
        require(bool(recognition.pendingParagraph), "hold the initial editor formatting");
        auto expected = QStringLiteral("Text recognition");
        if (change == Change::Text) {
            expected = QStringLiteral("User edit");
            session->setTextDraft(expected);
        } else if (change == Change::Punctuation) {
            session->applyTextPunctuation(QStringLiteral("full"));
            expected += u'\uFF01';
        }
        copy.start(*session);
        translation_tests::flushEvents();
        require(copy.ready == (change == Change::Text),
                "copy waits for grouping across punctuation changes but not manual edits");
        recognition.pendingParagraph({{{0, 1}}, {}});
        translation_tests::waitUntil([&] { return copy.ready; }, "resolve the current draft");
        require(copy.mime && copy.mime->text() == expected,
                "copy retains edits and combines grouping with the selected punctuation");
    }
}

#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
void translationDocumentHonorsRasterBudget() {
    auto style = ScreenshotTranslationDocumentStyle::applicationDefault();
    const auto text = QStringLiteral("A translated line");
    style.devicePixelRatio = 2.0;
    qint64 requested = 0;
    const auto refused = style.render(text, [&](qint64 bytes) {
        requested = bytes;
        return false;
    });
    const auto rendered = style.render(text);
    require(refused.isNull() && !rendered.isNull() && requested == rendered.sizeInBytes() &&
                rendered.devicePixelRatio() == 2.0,
            "reserve all physical pixels before allocating a translation image");
    bool admitted = false;
    style.width = 12000;
    const auto oversized = style.render(QStringLiteral("Line\n").repeated(200), [&](qint64) {
        admitted = true;
        return false;
    });
    require(oversized.isNull() && !admitted,
            "reject oversized translations before requesting worker memory");
}

void caseCommandsRespectTranslationState() {
    const snow_shot::storage::ScreenshotTranslationSettings settings;
    const auto saved = settings.configuration();
    const auto overlay = settings.originalImageTranslationEnabled();
    const auto restore = qScopeGuard([&] {
        settings.setConfiguration(saved);
        settings.setOriginalImageTranslationEnabled(overlay);
    });
    require(settings.setOriginalImageTranslationEnabled(false) &&
                settings.setConfiguration({QStringLiteral("en"), QStringLiteral("fr"),
                                           QStringLiteral("general"), QStringLiteral("original")}),
            "configure an editable French translation");
    translation_tests::Server server;
    SnowShotApiClient client(server.url());
    ControllableOcrRecognition recognition;
    recognition.m_ready = true;
    PromptRecorder recorder;
    ScreenshotRecognitionWindow window({});
    auto session = makeTextSession(recognition, recorder, &window);
    session->setProviders(&recognition, nullptr, &client);
    session->activate(ScreenshotRecognitionSessionController::Mode::Text);
    recognition.completeWithText(QStringLiteral("Source"));
    session->beginTextTranslation();
    translation_tests::waitUntil([&] { return server.streams.size() == 1; }, "start translation");
    server.delta(0, QStringLiteral("Bonjour"));
    translation_tests::waitUntil([&] { return session->textDraft() == u"Bonjour"; },
                                 "show partial translation");
    session->convertTextCase(snow_shot::OcrCaseConversion::Uppercase);
    require(session->textDraft() == u"Bonjour", "streaming text is read-only");
    server.finish(0);
    translation_tests::waitUntil(
        [&] { return session->cachedCompletedTranslationText() == u"Bonjour"; },
        "finish translation");
    session->convertTextCase(snow_shot::OcrCaseConversion::Uppercase);
    require(session->textDraft() == u"BONJOUR" && session->sourceTextDraft() == u"Source",
            "completed translations have independent case edits");
    session->resetTextEditing();
    require(session->textDraft() == u"Bonjour", "reset returns to the successful translation");
    session->undoTextEdit();
    require(session->textDraft() == u"BONJOUR", "translation reset preserves case history");
}

void detachedTranslationCopyUsesEditorAndOutputSettings() {
    const snow_shot::storage::ScreenshotTranslationSettings settings;
    const auto saved = settings.configuration();
    const auto savedImage = settings.copyTranslationResultsAsImage();
    const auto savedOverlay = settings.originalImageTranslationEnabled();
    const auto restore = qScopeGuard([&] {
        settings.setConfiguration(saved);
        settings.setCopyTranslationResultsAsImage(savedImage);
        settings.setOriginalImageTranslationEnabled(savedOverlay);
    });
    require(settings.setOriginalImageTranslationEnabled(false) &&
                settings.setConfiguration({QStringLiteral("en"), QStringLiteral("zh-Hans"),
                                           QStringLiteral("general"), QStringLiteral("original")}),
            "configure translation in the text editor");
    enum class Case { Selection, Draft, Failed, Image, HeadlessImage };
    for (const auto test :
         {Case::Selection, Case::Draft, Case::Failed, Case::Image, Case::HeadlessImage}) {
        const bool image = test == Case::Image || test == Case::HeadlessImage;
        require(settings.setCopyTranslationResultsAsImage(image), "configure copy format");
        translation_tests::Server server;
        SnowShotApiClient client(server.url());
        ControllableOcrRecognition recognition;
        recognition.m_ready = true;
        PromptRecorder recorder;
        BackgroundCopyResult copy;
        auto window = test == Case::HeadlessImage ? nullptr
                                                  : std::make_unique<ScreenshotRecognitionWindow>(
                                                        ScreenshotRecognitionWindowActions{});
        auto session = makeTextSession(recognition, recorder, window.get());
        session->setProviders(&recognition, nullptr, &client);
        session->activate(ScreenshotRecognitionSessionController::Mode::Text);
        recognition.completeWithText(QStringLiteral("Source"));
        session->beginTextTranslation();
        translation_tests::waitUntil([&] { return server.streams.size() == 1; },
                                     "start translation");
        QImage expected;
        QPointer<QTextDocument> retiredDraft;
        if (image) {
            server.delta(0, QStringLiteral("Bonjour"));
            server.finish(0);
            translation_tests::waitUntil(
                [&] { return session->cachedCompletedTranslationText() == u"Bonjour"; },
                "finish translation");
            if (window)
                expected = window->translationDocumentImage();
        } else {
            server.fail(0);
            translation_tests::waitUntil(
                [&] { return !session->workflowState().value(u"error").toString().isEmpty(); },
                "report the provider failure");
            auto* editor = window->findChild<QTextEdit*>(QStringLiteral("screenshotOcrEditor"));
            require(editor && !editor->isReadOnly(), "allow correction after failure");
            if (test != Case::Failed)
                editor->setPlainText(QStringLiteral("Corrected manually"));
            if (test == Case::Draft)
                retiredDraft = editor->document();
            if (test == Case::Selection) {
                auto cursor = editor->textCursor();
                cursor.setPosition(9, QTextCursor::KeepAnchor);
                editor->setTextCursor(cursor);
            }
        }
        copy.start(*session);
        if (retiredDraft)
            retiredDraft->setPlainText(QStringLiteral("Late change during teardown"));
        window.reset();
        translation_tests::waitUntil([&] { return copy.ready; }, "finish the detached result copy");
        require(server.streams.size() == 1, "copy never retries a settled editor");
        if (image) {
            const auto result =
                copy.mime ? qvariant_cast<QImage>(copy.mime->imageData()) : QImage{};
            require(!result.isNull() && copy.error.isEmpty() &&
                        (test == Case::HeadlessImage || result == expected),
                    "image output survives editor teardown and also works without a view");
        } else if (test == Case::Failed) {
            require(!copy.mime && !copy.error.isEmpty(), "reject unedited failed translations");
        } else {
            require(copy.error.isEmpty() && copy.mime &&
                        copy.mime->text() ==
                            (test == Case::Selection ? u"Corrected" : u"Corrected manually"),
                    "explicit selection and corrected draft survive a previous translation error");
        }
    }
}

void detachedTranslationTracksProviderChanges() {
    using snow_shot::translation::TranslationService;
    const snow_shot::storage::ApiConfigurationSettings apiSettings;
    const snow_shot::storage::ScreenshotTranslationSettings settings;
    const auto savedModels = apiSettings.customModels();
    const auto savedTranslation = settings.configuration();
    const auto restore = qScopeGuard([&] {
        apiSettings.setCustomModels(savedModels);
        settings.setConfiguration(savedTranslation);
    });
    enum class Case { Closing, Recognizing, Grouping, Streaming, Rename };
    for (const auto test :
         {Case::Closing, Case::Recognizing, Case::Grouping, Case::Streaming, Case::Rename}) {
        translation_tests::Server original;
        translation_tests::Server replacement;
        snow_shot::CustomAiModelConfiguration model{
            QStringLiteral("321abcde-1111-4111-8111-111111111111"),
            QStringLiteral("Translator"),
            original.url() + QStringLiteral("/api/v1"),
            {},
            QStringLiteral("test-translator")};
        const bool grouping = test == Case::Grouping;
        const bool streaming = test == Case::Streaming;
        require(apiSettings.setCustomModels({model}) &&
                    settings.setConfiguration(
                        {QStringLiteral("en"), QStringLiteral("zh-Hans"), model.selectionId(),
                         grouping ? QStringLiteral("smart_merge") : QStringLiteral("original")}),
                "choose a custom translation connection");
        SnowShotApiClient client(original.url());
        ControllableOcrRecognition recognition;
        recognition.m_ready = true;
        recognition.holdParagraphs = grouping;
        PromptRecorder recorder;
        BackgroundCopyResult copy;
        auto session = makeTextSession(recognition, recorder);
        session->setProviders(&recognition, nullptr, &client);
        session->activate(ScreenshotRecognitionSessionController::Mode::Text);
        if (grouping || streaming) {
            if (grouping)
                recognition.takeCompletion()({splitWordPresentation()});
            else
                recognition.completeWithText(QStringLiteral("Source"));
            session->beginTextTranslation();
            if (grouping)
                require(bool(recognition.pendingParagraph), "hold the paragraph request");
            else
                translation_tests::waitUntil([&] { return original.streams.size() == 1; },
                                             "start streaming from the selected provider");
        }
        const auto publication =
            ScreenshotClipboardService::reservePublication(QApplication::clipboard());
        session->detachForCopy(ScreenshotRecognitionCopy::SourceText, true, publication);
        if (test != Case::Closing) {
            copy.prepare(*session);
            translation_tests::flushEvents();
            require(!copy.ready, "the detached translation is pending");
        }
        if (test == Case::Rename)
            model.name = QStringLiteral("New display name");
        else
            model.baseUrl = replacement.url() + QStringLiteral("/api/v1");
        require(apiSettings.setCustomModels({model}), "edit the model without changing its ID");
        if (test == Case::Closing)
            copy.prepare(*session);
        if (grouping)
            recognition.pendingParagraph({{{0, 1}}, {}});
        else if (!streaming)
            recognition.completeWithText(QStringLiteral("Source"));
        if (test == Case::Rename) {
            translation_tests::waitUntil([&] { return copy.ready || !original.streams.isEmpty(); },
                                         "a display name change preserves the request");
            require(original.streams.size() == 1, "use the original translation connection");
            original.delta(0, QStringLiteral("Translated"));
            original.finish(0);
        }
        translation_tests::waitUntil([&] { return copy.ready || !replacement.streams.isEmpty(); },
                                     "finish the copy after the model edit");
        require(copy.ready && replacement.streams.isEmpty() &&
                    ScreenshotClipboardService::publicationCurrent(publication),
                "the copy never sends OCR text to a replacement provider or loses its feedback");
        if (test == Case::Rename)
            require(copy.mime && copy.mime->text() == u"Translated" && copy.error.isEmpty(),
                    "a display name change still allows translation");
        else
            require(!copy.mime &&
                        copy.error == TranslationService::modelConfigurationChangedText() &&
                        original.streams.size() == (streaming ? 1 : 0),
                    "an invalidated connection fails once without resubmitting the text");
    }
}

void supersededCopyRetiresPendingTranslation() {
    const snow_shot::storage::ScreenshotTranslationSettings settings;
    const auto saved = settings.configuration();
    const auto restore = qScopeGuard([&] { settings.setConfiguration(saved); });
    require(settings.setConfiguration({QStringLiteral("en"), QStringLiteral("zh-Hans"),
                                       QStringLiteral("general"), QStringLiteral("smart_merge")}),
            "hold translation before the provider starts");
    enum class Case { CompletionFirst, CancellationFirst, SourceEditor };
    for (const auto test : {Case::CompletionFirst, Case::CancellationFirst, Case::SourceEditor}) {
        translation_tests::Server server;
        SnowShotApiClient client(server.url());
        ControllableOcrRecognition recognition;
        recognition.m_ready = true;
        recognition.holdParagraphs = true;
        PromptRecorder recorder;
        BackgroundCopyResult copy;
        auto session = makeTextSession(recognition, recorder);
        session->setProviders(&recognition, nullptr, &client);
        session->activate(ScreenshotRecognitionSessionController::Mode::Text);
        recognition.takeCompletion()({splitWordPresentation()});
        session->beginTextTranslation();
        require(bool(recognition.pendingParagraph), "translation is waiting for grouping");
        if (test == Case::SourceEditor) {
            session->endTextTranslation();
            session->beginTextEditing();
            session->setTextDraft(QStringLiteral("Source correction"));
            copy.start(*session);
            translation_tests::flushEvents();
            require(copy.ready && copy.mime && copy.mime->text() == u"Source correction",
                    "source copies bypass outstanding translation grouping");
            continue;
        }
        copy.start(*session);
        translation_tests::flushEvents();
        require(!copy.ready, "copy joins outstanding grouping");
        const auto newer =
            ScreenshotClipboardService::reservePublication(QApplication::clipboard());
        const bool lateCompletion = test == Case::CancellationFirst;
        if (lateCompletion)
            translation_tests::flushEvents();
        require(!lateCompletion || (copy.ready && recognition.cancelled.contains(101)),
                "a reservation alone retires the pending provider");
        recognition.pendingParagraph({{{0, 1}}, {}});
        translation_tests::flushEvents();
        require(copy.ready && !copy.mime && copy.error.isEmpty() && server.streams.isEmpty() &&
                    ScreenshotClipboardService::publicationCurrent(newer),
                "superseded preparation cannot start translation or retire the newer reservation");
    }
}
#endif

void backgroundCopySkipsParagraphsForOcrSelection() {
    const snow_shot::storage::TextRecognitionSettings settings;
    const auto saved = settings.defaultFormatting();
    const auto restore = qScopeGuard([&] { settings.setDefaultFormatting(saved); });
    require(settings.setDefaultFormatting(QStringLiteral("smart")), "enable smart formatting");
    ControllableOcrRecognition recognition;
    recognition.holdParagraphs = true;
    PromptRecorder recorder;
    ScreenshotRecognitionWindow window({});
    BackgroundCopyResult copy;
    auto session = makeTextSession(recognition, recorder, &window);
    auto presentation = splitWordPresentation();
    ScreenshotRecognitionResults cached;
    cached.key = QStringLiteral("session");
    cached.text = ScreenshotOcrRecognitionResult{presentation};
    session->seedRecognitionResults(std::move(cached));
    session->activate(ScreenshotRecognitionSessionController::Mode::Text);
    presentation->beginTextSelection(ScreenshotOcrTextPosition{0, 5});
    presentation->updateTextSelection(ScreenshotOcrTextPosition{1, 6});
    presentation->finishTextSelection();
    copy.start(*session);
    presentation->clearTextSelection();
    translation_tests::waitUntil([&] { return copy.ready || recognition.paragraphRequests; },
                                 "copy the OCR selection");
    require(recognition.paragraphRequests == 0 && copy.mime && copy.error.isEmpty() &&
                copy.mime->text() == u"recog-\nnition",
            "selected OCR text retains its original layout without requesting paragraphs");
}

void smartTypesettingShortcutWaitsForClipboard() {
    const snow_shot::storage::TextRecognitionSettings settings;
    const auto previousFormatting = settings.defaultFormatting();
    const auto previousPunctuation = settings.defaultPunctuation();
    const auto restore = qScopeGuard([&] {
        settings.setDefaultFormatting(previousFormatting);
        settings.setDefaultPunctuation(previousPunctuation);
    });
    require(settings.setDefaultFormatting(QStringLiteral("smart")) &&
                settings.setDefaultPunctuation(QStringLiteral("none")),
            "configure smart formatting for Ctrl+C");

    ControllableOcrRecognition recognition;
    recognition.holdParagraphs = true;
    PromptRecorder recorder;
    std::unique_ptr<ScreenshotRecognitionSessionController> session;
    auto* clipboard = QApplication::clipboard();
    int finishes = 0;
    QString copiedAtFinish;
    ScreenshotRecognitionWindowActions actions;
    actions.resultCopied = [&] {
        ++finishes;
        copiedAtFinish = clipboard->text();
        session->invalidate();
    };
    ScreenshotRecognitionWindow window(std::move(actions));
    session = makeTextSession(recognition, recorder, &window);

    const auto presentation = splitWordPresentation();
    const auto bounds = presentation->selection;
    ScreenshotRecognitionResults cached;
    cached.key = QStringLiteral("session");
    cached.text = ScreenshotOcrRecognitionResult{presentation};
    session->seedRecognitionResults(cached);
    require(window.present({QGuiApplication::primaryScreen(), nullptr, bounds, QRectF(bounds)}),
            "present a top-level OCR window that receives Ctrl+C");
    session->activate(ScreenshotRecognitionSessionController::Mode::Text);
    window.activateWindow();
    window.setFocus();
    QCoreApplication::processEvents();
    const auto pressCopy = [&] {
        for (auto type : {QEvent::KeyPress, QEvent::KeyRelease}) {
            PhysicalKeyEvent event(type, Qt::Key_C, Qt::ControlModifier);
            QApplication::sendEvent(&window, &event);
        }
    };

    const auto previous = QStringLiteral("Previous clipboard");
    clipboard->setText(previous);
    pressCopy();
    require(recognition.paragraphRequests == 1 && session->active() && finishes == 0 &&
                clipboard->text() == previous,
            "Ctrl+C keeps the screenshot open while Smart Typesetting is pending");
    const auto newer = QStringLiteral("Newer clipboard");
    clipboard->setText(newer);
    std::exchange(recognition.pendingParagraph, {})({{{0, 1}}, {}});
    QCoreApplication::processEvents();
    require(session->active() && finishes == 0 && clipboard->text() == newer,
            "a superseded Ctrl+C preserves the clipboard and leaves the screenshot open");

    pressCopy();
    QObject replacement;
    const auto replacementToken = window.attachSession(&replacement, {});
    QCoreApplication::processEvents();
    require(window.ownsAttachment(&replacement, replacementToken) && finishes == 0 &&
                clipboard->text() == newer,
            "a prepared copy cannot write or finish after another owner takes the same window");
    session->activate(ScreenshotRecognitionSessionController::Mode::Text);
    pressCopy();
    translation_tests::waitUntil([&] { return finishes != 0; },
                                 "successful Ctrl+C ends the screenshot");
    require(finishes == 1 && !session->active() && recognition.paragraphRequests == 1 &&
                copiedAtFinish == QStringLiteral("Text recognition"),
            "Ctrl+C writes the smart-formatted text before ending the screenshot");
}

void paragraphFailuresAndStaleEdits() {
    ControllableOcrRecognition recognition;
    recognition.holdParagraphs = true;
    PromptRecorder recorder;
    auto controller = makeTextSession(recognition, recorder);
    auto presentation = std::make_shared<ScreenshotOcrPresentation>();
    presentation->selection = QRect(0, 0, 64, 64);
    presentation->lines = {{QStringLiteral("first"), 1, {{0, 0}, {40, 0}, {40, 10}, {0, 10}}},
                           {QStringLiteral("second"), 1, {{0, 15}, {40, 15}, {40, 25}, {0, 25}}}};
    presentation->prepareForRendering();
    ScreenshotRecognitionResults cached;
    cached.key = QStringLiteral("session");
    cached.text = ScreenshotOcrRecognitionResult{presentation};
    controller->seedRecognitionResults(cached);
    controller->activate(ScreenshotRecognitionSessionController::Mode::Text);
    require(recognition.paragraphRequests == 0, "ordinary recognition has no grouping side effect");
    controller->applyTextFormatting(QStringLiteral("smart"));
    controller->applyTextFormatting(QStringLiteral("smart"));
    require(recognition.paragraphRequests == 1, "pending grouping is shared");
    controller->setTextDraft(QStringLiteral("new edit"));
    recognition.pendingParagraph({{{1, 0}}, {}});
    require(controller->textDraft() == QStringLiteral("new edit"),
            "late grouping cannot overwrite edits");
    controller->invalidate();
    controller = makeTextSession(recognition, recorder);
    controller->seedRecognitionResults(cached);
    controller->activate(ScreenshotRecognitionSessionController::Mode::Text);
    controller->applyTextFormatting(QStringLiteral("smart"));
    recognition.pendingParagraph({{}, QStringLiteral("download failed")});
    require(recorder.statuses.size() == 1 &&
                recorder.statuses.front().contains(QStringLiteral("original OCR lines")),
            "failed paragraph request reports one actionless status Message");
    require(controller->textDraft() == QStringLiteral("first\nsecond"),
            "failed grouping preserves every unmerged source line");
    controller->applyTextFormatting(QStringLiteral("smart"));
    recognition.pendingParagraph({{{0, 0}}, {}});
    require(controller->textDraft() == QStringLiteral("first\nsecond"),
            "invalid grouping never invokes heuristic merging");
}

void fullTextCopySettlesWhenParagraphProviderIsDestroyed() {
    const snow_shot::storage::TextRecognitionSettings settings;
    const auto previousFormatting = settings.defaultFormatting();
    const auto previousPunctuation = settings.defaultPunctuation();
    const auto restore = qScopeGuard([&] {
        settings.setDefaultFormatting(previousFormatting);
        settings.setDefaultPunctuation(previousPunctuation);
    });
    require(settings.setDefaultFormatting(QStringLiteral("smart")) &&
                settings.setDefaultPunctuation(QStringLiteral("full")),
            "configure Smart Typesetting and punctuation for full-text copy");

    auto* clipboard = QApplication::clipboard();
    for (const bool superseded : {false, true}) {
        auto recognition = std::make_unique<ControllableOcrRecognition>();
        recognition->holdParagraphs = true;
        QString progress;
        ScreenshotRecognitionSessionActions actions;
        actions.setFullTextCopyMessage = [&](const QString& message) { progress = message; };
        ScreenshotRecognitionSessionController session(recognition.get(), nullptr, nullptr,
                                                       std::move(actions));
        const QString key = QStringLiteral("session");
        const QRect bounds(0, 0, 64, 64);
        QImage image(bounds.size(), QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::white);
        session.setTarget({key, image, QRectF(bounds)});
        auto presentation = std::make_shared<ScreenshotOcrPresentation>();
        presentation->selection = bounds;
        presentation->lines = {
            {QStringLiteral("First!"), 1, {{0, 0}, {40, 0}, {40, 10}, {0, 10}}},
            {QStringLiteral("Second."), 1, {{0, 15}, {40, 15}, {40, 25}, {0, 25}}},
        };
        presentation->prepareForRendering();
        ScreenshotRecognitionResults cached;
        cached.key = key;
        cached.text = ScreenshotOcrRecognitionResult{presentation};
        session.seedRecognitionResults(cached);

        QList<bool> results;
        auto previous = QStringLiteral("Previous clipboard");
        clipboard->setText(previous);
        const auto publication = ScreenshotClipboardService::reservePublication(clipboard);
        session.copyFullTextToClipboard(
            ScreenshotRecognitionSessionController::FullTextResult::Recognition, publication,
            [&](bool published) { results.append(published); });
        require(recognition->paragraphRequests == 1 && results.isEmpty() && !progress.isEmpty(),
                "the copy waits for the pending paragraph request");
        if (superseded) {
            previous = QStringLiteral("Newer clipboard");
            clipboard->setText(previous);
        }
        auto late = std::move(recognition->pendingParagraph);
        recognition.reset();
        QCoreApplication::processEvents();
        const auto expected =
            snow_shot::presentation::convertOcrPunctuation(QStringLiteral("First!\nSecond."), true);
        require(results == QList<bool>{!superseded} && progress.isEmpty() &&
                    clipboard->text() == (superseded ? previous : expected),
                "provider loss settles the copy once and preserves a newer clipboard write");
        late({{{0, 1}}, {}});
        require(results.size() == 1 && clipboard->text() == (superseded ? previous : expected),
                "late paragraph results cannot publish after provider loss");
    }
}

void recognizedTextDefaultsApplyOnFirstEditAndOriginalCopy() {
    const snow_shot::storage::TextRecognitionSettings settings;
    const snow_shot::storage::ScreenshotTranslationSettings translationSettings;
    const bool priorCopyAsImage = translationSettings.copyTranslationResultsAsImage();
    const auto restoreTranslationCopy = qScopeGuard(
        [&] { translationSettings.setCopyTranslationResultsAsImage(priorCopyAsImage); });
    const QString priorFormatting = settings.defaultFormatting();
    const QString priorPunctuation = settings.defaultPunctuation();
    require(settings.setDefaultFormatting(QStringLiteral("remove")) &&
                settings.setDefaultPunctuation(QStringLiteral("full")) &&
                translationSettings.setCopyTranslationResultsAsImage(false),
            "set OCR defaults for the recognition session");

    QString selectedFormatting;
    QString selectedPunctuation;
    ScreenshotRecognitionWindow window({});
    ScreenshotRecognitionSessionActions actions;
    actions.ensureContent = [&window]() { return &window; };
    actions.setRecognitionTextState = [&](const ScreenshotRecognitionTextState& text) {
        selectedFormatting = text.formatting;
        selectedPunctuation = text.punctuation;
    };
    ScreenshotRecognitionSessionController session(nullptr, nullptr, nullptr, actions);
    QImage image(80, 60, QImage::Format_ARGB32);
    image.fill(Qt::white);
    session.setTarget({QStringLiteral("defaults"), image, QRectF(0, 0, 80, 60)});
    auto presentation = std::make_shared<ScreenshotOcrPresentation>();
    presentation->selection = QRect(0, 0, 80, 60);
    presentation->lines = {
        ScreenshotOcrLine{QStringLiteral("A,"), 1.0, QPolygonF(QRectF(0, 0, 60, 20))},
        ScreenshotOcrLine{QStringLiteral("B!"), 1.0, QPolygonF(QRectF(0, 30, 60, 20))},
    };
    presentation->prepareForRendering();
    ScreenshotRecognitionResults cached;
    cached.key = QStringLiteral("defaults");
    cached.text = ScreenshotOcrRecognitionResult{presentation};
    cached.translatedText = std::make_shared<ScreenshotOcrPresentation>(*presentation);
    cached.translatedText->setLineText(0, QStringLiteral("Translated,"));
    cached.translatedText->setLineText(1, QStringLiteral("overlay!"));
    session.seedRecognitionResults(cached);
    session.activate(ScreenshotRecognitionSessionController::Mode::Text);
    session.setShowOriginalImage(true);
    require(window.copyVisibleContentToClipboard() &&
                QApplication::clipboard()->text() ==
                    QStringLiteral("A") + QChar(0xFF0C) + QStringLiteral("B") + QChar(0xFF01),
            "original-image window copy applies defaults before edit mode");
    require(session.recognitionClipboardMimeData()->text() ==
                    QStringLiteral("A") + QChar(0xFF0C) + QStringLiteral("B") + QChar(0xFF01) &&
                session.originalText() == QStringLiteral("A,\nB!"),
            "full original-image copy uses defaults without changing the OCR source");
    presentation->beginTextSelection(ScreenshotOcrTextPosition{0, 1});
    presentation->updateTextSelection(ScreenshotOcrTextPosition{1, 1});
    presentation->finishTextSelection();
    require(window.copyVisibleContentToClipboard() &&
                QApplication::clipboard()->text() == QStringLiteral(",\nB"),
            "original-image window selection copy preserves punctuation and line breaks");
    require(session.recognitionClipboardMimeData(presentation.get())->text() ==
                QStringLiteral(",\nB"),
            "session selection copy preserves punctuation and line breaks");
    presentation->clearTextSelection();
    session.beginTextEditing();
    require(session.textDraft() ==
                    QStringLiteral("A") + QChar(0xFF0C) + QStringLiteral("B") + QChar(0xFF01) &&
                selectedFormatting == QStringLiteral("remove") &&
                selectedPunctuation == QStringLiteral("full"),
            "first edit entry transforms the draft and selects both toolbar options");
    session.undoTextEdit();
    require(session.textDraft() == QStringLiteral("A,\nB!"),
            "one undo reverses both default transformations");
    session.redoTextEdit();
    session.setTextDraft(QStringLiteral("User\n?"));
    session.endTextEditing();
    session.beginTextEditing();
    require(session.textDraft() == QStringLiteral("User\n?"),
            "re-entering edit mode preserves the manually changed draft");
    session.endTextEditing();
    require(session.activateCachedTextTranslation() && session.originalImageTranslationActive(),
            "activate the cached translated overlay");
    const auto translatedCopy = session.recognitionClipboardMimeData();
    require(translatedCopy && translatedCopy->text() == QStringLiteral("Translated,\noverlay!"),
            "translated overlay copy bypasses OCR defaults");
    require(window.copyVisibleContentToClipboard(), "the translated overlay accepts Copy");
    translation_tests::waitUntil(
        [] { return QApplication::clipboard()->text() == QStringLiteral("Translated,\noverlay!"); },
        "translated overlay window copy bypasses OCR defaults");
    session.setTarget({QStringLiteral("other"), image, QRectF(0, 0, 80, 60)});
    session.setTarget({QStringLiteral("defaults"), image, QRectF(0, 0, 80, 60)});
    session.activate(ScreenshotRecognitionSessionController::Mode::Text);
    session.beginTextEditing();
    require(session.textDraft() ==
                QStringLiteral("A") + QChar(0xFF0C) + QStringLiteral("B") + QChar(0xFF01),
            "discarding a target draft allows defaults on its next first edit entry");
    require(settings.setDefaultFormatting(priorFormatting) &&
                settings.setDefaultPunctuation(priorPunctuation),
            "restore OCR defaults after the recognition session");
}

// A cached launch pays asset re-verification and helper start-up before the
// first recognition can run; none of that may surface the download prompt.
void originalImagePreviewFollowsTextSessionLifecycle() {
    using Mode = ScreenshotRecognitionSessionController::Mode;
    const snow_shot::storage::TextRecognitionSettings settings;
    const bool previousEnabled = settings.showOriginalImagePreview();
    const snow_shot::storage::ScreenshotTranslationSettings translationSettings;
    const bool previousTranslationMode = translationSettings.originalImageTranslationEnabled();
    const auto restore = qScopeGuard([&]() {
        static_cast<void>(settings.setShowOriginalImagePreview(previousEnabled));
        static_cast<void>(
            translationSettings.setOriginalImageTranslationEnabled(previousTranslationMode));
    });
    require(settings.setShowOriginalImagePreview(true), "enable the preview fixture");
    QPointer<ScreenshotRecognitionWindow> window;
    ScreenshotRecognitionSessionActions actions;
    actions.ensureContent = [&]() -> ScreenshotRecognitionWindow* {
        if (window == nullptr) {
            window = new ScreenshotRecognitionWindow({});
            require(window->present({QGuiApplication::primaryScreen(), nullptr,
                                     QRect(300, 180, 96, 72), QRectF(10, 20, 64, 48)}),
                    "present the recognition preview fixture");
        }
        return window.data();
    };
    ScreenshotRecognitionSessionController session(nullptr, nullptr, nullptr, actions);
    const auto installTarget = [&](const QString& key, const QColor& color) {
        QImage image(64, 48, QImage::Format_ARGB32_Premultiplied);
        image.fill(color);
        session.setTarget({key, image, QRectF(10, 20, 64, 48)});
        auto presentation = std::make_shared<ScreenshotOcrPresentation>();
        presentation->selection = QRect(10, 20, 64, 48);
        ScreenshotOcrLine line;
        line.text = QStringLiteral("Source text");
        line.quad = {QPointF(15, 25), QPointF(65, 25), QPointF(65, 45), QPointF(15, 45)};
        presentation->lines.push_back(line);
        presentation->prepareForRendering();
        ScreenshotRecognitionResults cached;
        cached.key = key;
        cached.text = ScreenshotOcrRecognitionResult{presentation, {}, {}, {}};
        session.seedRecognitionResults(std::move(cached));
    };
    const auto preview = [&]() -> QWidget* {
        return window != nullptr ? window->findChild<QWidget*>(
                                       QStringLiteral("screenshotOriginalImagePreviewWindow"))
                                 : nullptr;
    };
    const auto requirePreviewVisible = [&](const char* message) {
        processFor(5);
        require(window != nullptr && window->originalImagePreviewEnabled() &&
                    preview() != nullptr && preview()->isVisible(),
                message);
    };
    const auto requirePreviewDestroyed = [&](const char* message) {
        processFor(5);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        require(preview() == nullptr, message);
    };
    installTarget(QStringLiteral("preview-first"), Qt::blue);
    session.activate(Mode::Text);
    requirePreviewVisible("default text recognition shows its original input preview");
    const QPointer<QWidget> firstPreview = preview();
    session.beginTextEditing();
    session.setTextDraft(QStringLiteral("Edited source"));
    require(session.editing(), "source editor fixture is active");
    requirePreviewVisible("source text editing retains the preview");
    session.endTextEditing();
    require(translationSettings.setOriginalImageTranslationEnabled(true),
            "select image translation fixture");
    session.beginTextTranslation();
    require(session.originalImageTranslationActive(), "image translation fixture is active");
    const auto overlayText = session.textDraft();
    session.convertTextCase(snow_shot::OcrCaseConversion::Uppercase);
    require(session.originalImageTranslationActive() && session.textDraft() == overlayText,
            "a case command cannot replace the translated image or switch to source editing");
    requirePreviewVisible("original-image translation retains the original input preview");
    session.endTextTranslation();
    require(translationSettings.setOriginalImageTranslationEnabled(false),
            "select translation editor fixture");
    session.beginTextTranslation();
    require(session.translating() && session.editing() && !session.originalImageTranslationActive(),
            "translation editor fixture is active");
    requirePreviewVisible("translation editing retains the original input preview");
    require(preview() == firstPreview, "visible text submodes reuse the same companion window");
    session.setShowOriginalImage(true);
    requirePreviewDestroyed("original-image viewing destroys the separate companion");
    require(firstPreview.isNull(), "original-image viewing releases the preceding companion");
    session.setShowOriginalImage(false);
    requirePreviewVisible("leaving original-image viewing creates a new companion");
    const QPointer<QWidget> suppressedPreview = preview();
    window->setOriginalImagePreviewSuppressed(true);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(suppressedPreview && suppressedPreview->isHidden(),
            "temporary host interaction suspends the companion window");
    require(settings.setShowOriginalImagePreview(false), "disable preview during host interaction");
    window->setOriginalImagePreviewSuppressed(false);
    require(!window->originalImagePreviewEnabled(), "live setting change disables the preview");
    requirePreviewDestroyed("interaction completion does not override a disabled preference");
    window->setOriginalImagePreviewSuppressed(true);
    require(settings.setShowOriginalImagePreview(true), "enable preview during host interaction");
    requirePreviewDestroyed("enabling the preference respects interaction suppression");
    window->setOriginalImagePreviewSuppressed(false);
    requirePreviewVisible("interaction completion restores an enabled preview");
    window->hide();
    requirePreviewDestroyed("hiding the recognition host destroys its preview");
    window->show();
    requirePreviewVisible("showing an active recognition host restores its preview");
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
    session.activate(Mode::Table);
    requirePreviewVisible("table activation displays its source before a result is available");
    require(preview()->geometry().right() < window->geometry().left(),
            "table activation places the source on the left when space allows");
    require(settings.setShowOriginalImagePreview(false),
            "disable the shared table preview setting");
    requirePreviewDestroyed("table preview follows the shared setting when disabled");
    require(settings.setShowOriginalImagePreview(true), "enable the shared table preview setting");
    requirePreviewVisible("table preview follows the shared setting when enabled");
#endif
    session.activate(Mode::Qr);
    require(!window->originalImagePreviewEnabled(), "nontext recognition disables the preview");
    requirePreviewDestroyed("nontext recognition cannot retain a text preview");
    session.activate(Mode::Text);
    requirePreviewVisible("returning to text recognition restores its preview");
    session.deactivate();
    require(!window->originalImagePreviewEnabled(), "deactivation disables the preview");
    requirePreviewDestroyed("deactivation cannot retain a separate preview");
    installTarget(QStringLiteral("preview-second"), Qt::red);
    session.activate(Mode::Text);
    requirePreviewVisible("a replacement target restores its own preview");
    const QImage displayed = preview()->grab().toImage();
    require(displayed.pixelColor(displayed.width() / 2, displayed.height() / 2) == QColor(Qt::red),
            "preview content must come from the replacement original image");
    const QPointer<QWidget> replacedPreview = preview();
    delete window.data();
    require(window == nullptr && replacedPreview == nullptr,
            "destroying recognition content also destroys its separate companion");
    session.activate(Mode::Text);
    requirePreviewVisible("recreated recognition content restores active preview state");
    session.invalidate();
    requirePreviewDestroyed("invalidation tears down the active preview");
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
    installTarget(QStringLiteral("preview-table-first"), Qt::blue);
    session.activate(Mode::Table);
    requirePreviewVisible("the first table target displays its source");
    installTarget(QStringLiteral("preview-table-second"), Qt::green);
    requirePreviewDestroyed("replacing the table target releases the old preview");
    session.activate(Mode::Table);
    requirePreviewVisible("the replacement table target displays its source");
    const QImage tableSource = preview()->grab().toImage();
    require(tableSource.pixelColor(tableSource.width() / 2, tableSource.height() / 2) ==
                QColor(Qt::green),
            "the table preview shows pixels from the replacement target");
#endif
    delete window.data();
    ScreenshotRecognitionSessionActions headlessActions;
    headlessActions.ensureContent = []() -> ScreenshotRecognitionWindow* { return nullptr; };
    ScreenshotRecognitionSessionController headless(nullptr, nullptr, nullptr, headlessActions);
    QImage headlessImage(8, 8, QImage::Format_ARGB32_Premultiplied);
    headlessImage.fill(Qt::green);
    headless.setTarget({QStringLiteral("preview-headless"), headlessImage, QRectF(0, 0, 8, 8)});
    headless.activate(Mode::Text);
    require(headless.active(), "headless text recognition remains usable with preview enabled");
}

void originalImageOverridePreservesSessionState() {
    using Mode = ScreenshotRecognitionSessionController::Mode;
    ControllableOcrRecognition recognition;
    ScreenshotRecognitionWindow window({});
    window.resize(320, 200);
    window.show();
    bool original = false;
    ScreenshotRecognitionSessionActions actions;
    actions.ensureContent = [&]() { return &window; };
    actions.setShowOriginalImage = [&](bool show) { original = show; };
    ScreenshotRecognitionSessionController session(&recognition, nullptr, nullptr, actions);
    QImage image(64, 64, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::blue);
    session.setTarget({QStringLiteral("original-toggle"), image, QRectF(0, 0, 64, 64)});
    session.activate(Mode::Text);
    session.setShowOriginalImage(true);
    recognition.completeWithText();
    auto* content = window.findChild<QWidget*>(QStringLiteral("screenshotRecognitionContent"));
    require(session.showOriginalImage() && original && content->isHidden(),
            "asynchronous recognition completion cannot reveal hidden content");
    session.beginTextEditing();
    session.setTextDraft(QStringLiteral("Edited OCR"));
    auto* editor = window.findChild<QTextEdit*>();
    require(session.editing() && editor && !editor->isVisible(),
            "original image takes precedence over newly activated edit mode");
    session.setShowOriginalImage(false);
    require(session.editing() && editor->isVisible() &&
                session.textDraft() == QStringLiteral("Edited OCR"),
            "revealing content preserves the editor and draft");
    session.setShowOriginalImage(true);
    const auto clipboard = session.recognitionClipboardMimeData();
    require(clipboard && clipboard->text() == QStringLiteral("Edited OCR"),
            "show original image preserves recognized-text clipboard commands");
    session.setShowOriginalImage(false);
    require(window.findChild<QTextEdit*>() == editor && session.editing(),
            "toggling never rebuilds the text editor");
    session.undoTextEdit();
    require(session.textDraft().isEmpty(), "text undo history survives original-image viewing");
    session.redoTextEdit();
    require(session.textDraft() == QStringLiteral("Edited OCR"), "redo history survives");
    require(recognition.requests == 1, "toggling never repeats recognition");
    for (const auto mode : {Mode::Table, Mode::Qr, Mode::Markdown, Mode::Html, Mode::Text}) {
        session.setShowOriginalImage(true);
        session.activate(mode);
        require(!session.showOriginalImage() && !original && !content->isHidden(),
                "switching recognition tools resets original-image mode");
    }
    session.setShowOriginalImage(true);
    session.deactivate();
    require(!session.showOriginalImage() && !original, "deactivation resets original-image mode");
    session.activate(Mode::Text);
    session.setShowOriginalImage(true);
    session.setTarget({QStringLiteral("next-image"), image, QRectF(0, 0, 64, 64)});
    require(!session.showOriginalImage() && !original, "new target resets original-image mode");
    auto presentation = std::make_shared<ScreenshotOcrPresentation>();
    presentation->selection = QRect(0, 0, 64, 64);
    presentation->lines.push_back(
        {QStringLiteral("Source"), 0.99,
         QPolygonF{QPointF(5, 5), QPointF(55, 5), QPointF(55, 25), QPointF(5, 25)}});
    presentation->prepareForRendering();
    ScreenshotRecognitionResults cached;
    cached.key = QStringLiteral("next-image");
    cached.text = ScreenshotOcrRecognitionResult{presentation, {}, {}, {}};
    cached.translatedText = std::make_shared<ScreenshotOcrPresentation>(*presentation);
    cached.translatedText->setLineText(0, QStringLiteral("Translated OCR"));
    session.seedRecognitionResults(cached);
    session.activate(Mode::Text);
    require(session.activateCachedTextTranslation(), "activate cached translation fixture");
    require(session.workflowResult().value(QStringLiteral("text")) ==
                QStringLiteral("Translated OCR"),
            "workflow exports in-image translation through the active text draft");
    session.setShowOriginalImage(true);
    require(session.translating() && session.originalImageTranslationActive() &&
                !session.originalImageVisible() && content->isHidden() &&
                session.textDraft() == QStringLiteral("Translated OCR"),
            "original-image override preserves translation without exporting its overlay");
    session.setShowOriginalImage(false);
    require(session.originalImageVisible() && session.translating() && !content->isHidden(),
            "disabling original-image override restores translation presentation");
}

void deactivationNotifiesOnlyOnStateTransition() {
    ScreenshotRecognitionWindow content({});
    int visualExits = 0;
    int modeExits = 0;
    ScreenshotRecognitionSessionActions actions;
    actions.ensureContent = [&]() { return &content; };
    actions.setRecognitionVisualState = [&](bool active) { visualExits += !active; };
    actions.setActiveMode = [&](int mode) { modeExits += mode == -1; };
    ScreenshotRecognitionSessionController session(nullptr, nullptr, nullptr, actions);
    QImage image(32, 32, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::white);
    session.setTarget({QStringLiteral("deactivation"), image, QRectF(0, 0, 32, 32)});
    ScreenshotRecognitionResults results;
    results.key = QStringLiteral("deactivation");
    results.qr = ScreenshotQrRecognitionResult{{QStringLiteral("Cached QR")}, {}, {}};
    session.seedRecognitionResults(results);
    for (int cycle = 1; cycle <= 2; ++cycle) {
        session.activate(ScreenshotRecognitionSessionController::Mode::Qr);
        session.deactivate();
        require(!session.active() && visualExits == cycle && modeExits == cycle,
                "leaving an active session must notify the host exactly once");
        session.deactivate();
        session.deactivate();
        require(visualExits == cycle && modeExits == cycle,
                "retained recognition content must not cause repeated exit notifications");
    }
}

void cachedVerificationStaysSilent() {
    ControllableOcrRecognition recognition;
    PromptRecorder recorder;
    auto controller = makeTextSession(recognition, recorder);
    controller->activate(ScreenshotRecognitionSessionController::Mode::Text);
    require(recognition.requests == 1, "activating text mode should queue one request");
    require(recorder.modelDownloadShows == 0,
            "asset verification alone must not surface the download prompt");
    require(recorder.recognitionShows == 1,
            "active text recognition should show the plain recognition message");

    processFor(350);
    require(recorder.modelDownloadShows == 0 && recorder.modelDownloadHides == 0,
            "cache verification must never touch the download prompt");

    recognition.m_ready = true;
    recognition.m_status = {ScreenshotOcrAssetPhase::ReadyCached, QStringLiteral("assets")};
    recognition.completeWithText();
    processFor(250);
    require(recorder.modelDownloadShows == 0 && recorder.modelDownloadHides == 0,
            "a cached launch must never touch the download prompt");
    require(recognition.requests == 1, "a cached launch must not requeue recognition");
}

class BackgroundOcrRecognition final : public ScreenshotOcrRecognitionPort {
  public:
    RequestToken recognize(ScreenshotOcrRequest request, QObject*, Completion completion) override {
        requests.push_back(std::move(request));
        completions.push_back(std::move(completion));
        return static_cast<RequestToken>(requests.size());
    }
    RequestToken render(ScreenshotOcrRequest request, QObject*, Completion completion) override {
        renders.push_back(std::move(request));
        renderCompletions.push_back(std::move(completion));
        return static_cast<RequestToken>(100 + renders.size());
    }
    bool setRendering(RequestToken token, ScreenshotOcrRendering rendering, const QColor&,
                      bool backgroundFill) override {
        auto& request = requests[static_cast<qsizetype>(token - 1)];
        request.rendering = rendering;
        request.backgroundFill = request.rendersBackground() && backgroundFill;
        return true;
    }
    void cancel(RequestToken token) override {
        cancelled.push_back(token);
    }
    bool reprioritize(RequestToken, ScreenshotOcrRequestPriority) override {
        return true;
    }
    QVector<ScreenshotOcrRequest> requests;
    QVector<Completion> completions;
    QVector<ScreenshotOcrRequest> renders;
    QVector<Completion> renderCompletions;
    QVector<RequestToken> cancelled;
};

void detachedCopySkipsTextPresentation() {
    using Mode = ScreenshotRecognitionSessionController::Mode;
    enum class Scenario { Fresh, Cached, InFlight, Prefetch, Rendering };
    auto& configuration = snow_shot::storage::ApplicationStorage::instance().configuration();
    const auto previousFill = configuration.value(QStringLiteral("text_recognition/fill_style"));
    const auto restore = qScopeGuard([&] {
        static_cast<void>(
            configuration.setValue(QStringLiteral("text_recognition/fill_style"), previousFill));
    });
    for (const auto& fill : {QStringLiteral("blur"), QStringLiteral("background_fill")}) {
        require(configuration.setValue(QStringLiteral("text_recognition/fill_style"), fill),
                "select the background policy fixture fill style");
        for (const auto scenario : {Scenario::Fresh, Scenario::Cached, Scenario::InFlight,
                                    Scenario::Prefetch, Scenario::Rendering}) {
            BackgroundOcrRecognition recognition;
            BackgroundCopyResult copy;
            int publications = 0;
            int preparations = 0;
            ScreenshotRecognitionSessionActions actions;
            actions.applyOcrPresentation = [&](auto) { ++publications; };
            actions.applyOcrBackground = [&](auto) { ++publications; };
            actions.applyOcrBackgroundImage = [&](auto, QImage, QRectF) { ++publications; };
            actions.ocrBackgroundColor = [&] {
                ++preparations;
                return QColor(Qt::white);
            };
            actions.prepareOcrRenderRequest = [&](auto&) { ++preparations; };
            ScreenshotRecognitionSessionController session(&recognition, nullptr, nullptr, actions);
            QObject::connect(&session, &ScreenshotRecognitionSessionController::textResultChanged,
                             &session, [&](bool available) { publications += available; });
            QImage image(64, 64, QImage::Format_RGB32);
            image.fill(QColor(30, 40, 50));
            session.setTarget({QStringLiteral("background-policy"), image, QRectF(0, 0, 64, 64)});
            auto presentation = std::make_shared<ScreenshotOcrPresentation>();
            presentation->selection = QRect(0, 0, 64, 64);
            presentation->lines.push_back(
                {QStringLiteral("Recognized text"), 1.0,
                 QPolygonF{QPointF(10, 10), QPointF(50, 10), QPointF(50, 30), QPointF(10, 30)}});
            presentation->prepareForRendering();
            const bool cached = scenario == Scenario::Cached || scenario == Scenario::Rendering;
            if (cached || scenario == Scenario::Prefetch) {
                session.prefetchText();
                if (cached)
                    recognition.completions[0]({presentation});
            } else if (scenario == Scenario::InFlight) {
                session.activate(Mode::Text);
                require(recognition.requests[0].rendersBackground() &&
                            recognition.requests[0].backgroundFill ==
                                (fill == QStringLiteral("background_fill")),
                        "interactive recognition initially requests the selected worker effect");
            }
            if (scenario == Scenario::Rendering) {
                session.activate(Mode::Text);
                require(publications > 0 && preparations > 0 && recognition.renders.size() == 1 &&
                            recognition.renders[0].backgroundFill ==
                                (fill == QStringLiteral("background_fill")),
                        "interactive cached OCR starts the selected worker effect");
            }
            const auto renders = recognition.renders.size();
            publications = preparations = 0;
            copy.start(session, ScreenshotRecognitionCopy::SourceText);
            translation_tests::waitUntil([&] { return !recognition.requests.isEmpty(); },
                                         "start or reuse OCR for detached copy");
            require(
                recognition.requests.size() == 1 &&
                    (cached || recognition.requests[0].rendering == ScreenshotOcrRendering::None),
                "detaching reuses recognition and disables its worker effect");
            if (!cached) {
                // An effect completed before detachment may still arrive with recognition.
                recognition.completions[0]({presentation, {}, image, QRectF(0, 0, 64, 64)});
            } else if (scenario == Scenario::Rendering) {
                require(recognition.cancelled.contains(101),
                        "detachment cancels the active render");
                recognition.renderCompletions[0]({presentation, {}, image, QRectF(0, 0, 64, 64)});
            }
            translation_tests::waitUntil([&] { return copy.ready; }, "prepare detached text");
            require(copy.mime && copy.error.isEmpty() && copy.mime->text() == u"Recognized text" &&
                        recognition.requests.size() == 1 && !session.busy(),
                    "the detached copy returns the recognized text once");
            session.renderTextBackground();
            require(publications == 0 && preparations == 0 &&
                        recognition.renders.size() == renders &&
                        !presentation->lines[0].backgroundFillColor.isValid(),
                    "the detached session never prepares or publishes a display layer");
        }
    }
}

void cachedRecognitionUsesTheSelectedFillStyle() {
    auto& configuration = snow_shot::storage::ApplicationStorage::instance().configuration();
    require(configuration.setValue(QStringLiteral("text_recognition/fill_style"),
                                   QStringLiteral("background_fill")),
            "select background fill");
    BackgroundOcrRecognition recognition;
    std::shared_ptr<ScreenshotOcrPresentation> displayed;
    ScreenshotRecognitionSessionActions actions;
    actions.applyOcrPresentation = [&](const auto& presentation) { displayed = presentation; };
    ScreenshotRecognitionSessionController controller(&recognition, nullptr, nullptr, actions);
    ScreenshotRecognitionTarget target;
    target.key = QStringLiteral("fill-session");
    target.image = QImage(64, 64, QImage::Format_ARGB32_Premultiplied);
    target.image.fill(QColor(30, 40, 50));
    target.canvasRect = QRectF(0, 0, 64, 64);
    controller.setTarget(target);
    ScreenshotRecognitionResults cached;
    cached.key = target.key;
    cached.text = ScreenshotOcrRecognitionResult{};
    cached.text->presentation = std::make_shared<ScreenshotOcrPresentation>();
    cached.text->presentation->selection = QRect(0, 0, 64, 64);
    cached.text->presentation->lines.push_back(
        {QStringLiteral("Text"), 1.0,
         QPolygonF{QPointF(10, 10), QPointF(50, 10), QPointF(50, 30), QPointF(10, 30)}});
    cached.text->presentation->prepareForRendering();
    controller.seedRecognitionResults(cached);
    controller.activate(ScreenshotRecognitionSessionController::Mode::Text);
    require(displayed && !displayed->lines[0].backgroundFillColor.isValid() &&
                recognition.renders.size() == 1 && recognition.renders[0].prepareVisualColors &&
                !recognition.renders[0].rendersBackground(),
            "cached OCR requests worker colors independently of a filtered image");
    const auto prepared = recognition.renders[0].presentation;
    prepared->lines[0].backgroundFillColor = QColor(30, 40, 50);
    prepared->solidBackgroundFill = true;
    displayed->selectAll();
    recognition.renderCompletions[0]({prepared});
    require(displayed->lines[0].backgroundFillColor == QColor(30, 40, 50) &&
                displayed->selectedText() == QStringLiteral("Text"),
            "worker colors update the live presentation and preserve selection");
    require(configuration.setValue(QStringLiteral("text_recognition/fill_style"),
                                   QStringLiteral("blur")),
            "restore Blur");
    require(displayed != nullptr && !displayed->lines[0].backgroundFillColor.isValid() &&
                recognition.requests.isEmpty(),
            "switching visible OCR back to Blur clears solid colors without recognizing again");
    controller.deactivate();
}

void failedBackgroundRefreshKeepsDisplayedColors() {
    BackgroundOcrRecognition recognition;
    int colors = 0;
    int backgrounds = 0;
    ScreenshotRecognitionSessionActions actions;
    actions.applyOcrPresentation = [](auto) {};
    actions.applyOcrColors = [&](const auto&) { ++colors; };
    actions.applyOcrBackgroundImage = [&](auto, QImage, QRectF) { ++backgrounds; };
    ScreenshotRecognitionSessionController session(&recognition, nullptr, nullptr, actions);
    QImage image(64, 64, QImage::Format_RGB32);
    image.fill(Qt::white);
    session.setTarget({QStringLiteral("refresh"), image, image.rect()});
    session.activate(ScreenshotRecognitionSessionController::Mode::Text);
    auto original = std::make_shared<ScreenshotOcrPresentation>();
    original->selection = image.rect();
    original->lines.push_back({QStringLiteral("Text"), 1.0, {{5, 5}, {55, 5}, {55, 25}, {5, 25}}});
    original->lines[0].sourceTextColor = Qt::white;
    const ScreenshotOcrLuminanceRange initial{0.8, 1.0};
    original->lines[0].blurredBackground = initial;
    original->solidBackgroundFill = recognition.requests.at(0).backgroundFill;
    recognition.completions[0]({original, {}, image, image.rect()});
    require(backgrounds == 1, "the initial render must publish the background");
    for (int attempt = 0; attempt < 3; ++attempt) {
        session.renderTextBackground();
        const auto& request = recognition.renders.constLast();
        require(request.rendersBackground(), "the refresh must expect an image");
        auto prepared = request.presentation;
        prepared->lines[0].blurredBackground = {};
        prepared->lines[0].sourceTextColor = Qt::red;
        recognition.renderCompletions.last()({prepared,
                                              attempt == 0 ? QStringLiteral("failed") : QString(),
                                              attempt == 1 ? QImage() : image, image.rect()});
        if (attempt < 2)
            require(colors == 0 && backgrounds == 1 &&
                        original->lines.at(0).blurredBackground == initial &&
                        original->lines.at(0).sourceTextColor == Qt::white && !session.busy(),
                    "a failed or missing background must leave the displayed colors intact");
    }
    require(colors == 1 && backgrounds == 2 && original->lines.at(0).sourceTextColor == Qt::red,
            "a subsequent successful render must publish both colors and pixels");
}

void recognitionSnapshotsRetainPreparedColors() {
    ControllableOcrRecognition recognition;
    PromptRecorder recorder;
    auto controller = makeTextSession(recognition, recorder);
    QImage source(64, 64, QImage::Format_RGB32);
    source.fill(Qt::white);
    auto original = std::make_shared<ScreenshotOcrPresentation>();
    original->selection = source.rect();
    original->lines.push_back({QStringLiteral("Text"), 1.0, {{5, 5}, {55, 5}, {55, 25}, {5, 25}}});
    prepareScreenshotOcrTextColors(*original, source, source.rect());
    prepareScreenshotOcrFillColors(*original, source, source.rect(), true);
    ScreenshotRecognitionResults cached;
    cached.key = QStringLiteral("session");
    cached.text = ScreenshotOcrRecognitionResult{original, {}, {}, {}};
    cached.translatedText = std::make_shared<ScreenshotOcrPresentation>(*original);
    cached.translatedText->lines[0].text = QStringLiteral("Translated");
    controller->seedRecognitionResults(cached);
    const auto frozen = controller->recognitionResultsSnapshot();
    require(frozen.text.has_value(), "a snapshot must include cached source text");
    for (const auto& copy : {frozen.text->presentation, frozen.translatedText}) {
        require(copy && copy->solidBackgroundFill, "snapshots must preserve the fill policy");
        const auto shared = copy->lines;
        prepareScreenshotOcrTextColors(*copy, source, source.rect());
        prepareScreenshotOcrFillColors(*copy, source, source.rect(), true);
        require(copy->lines.constData() == shared.constData(),
                "original and translated snapshots must reuse colors without detaching");
    }
}

void displayedRecognitionSnapshotPreservesCachedResults() {
    ControllableOcrRecognition recognition;
    PromptRecorder recorder;
    auto controller = makeTextSession(recognition, recorder);
    require(!controller->originalImageVisible(),
            "inactive recognition is not an original-image view");
    auto presentation = std::make_shared<ScreenshotOcrPresentation>();
    presentation->selection = QRect(0, 0, 64, 64);
    presentation->lines.push_back(
        {QStringLiteral("Visible OCR"), 0.95,
         QPolygonF{QPointF(5, 5), QPointF(55, 5), QPointF(55, 25), QPointF(5, 25)}});
    presentation->prepareForRendering();
    ScreenshotRecognitionResults cached;
    cached.key = QStringLiteral("session");
    cached.text = ScreenshotOcrRecognitionResult{presentation, {}, {}, {}};
    SnowShotTableResult table;
    table.html = QStringLiteral("<table><tr><td>Cached table</td></tr></table>");
    cached.table = table;
    cached.qr = ScreenshotQrRecognitionResult{{QStringLiteral("Cached QR")}, {}, {}};
    cached.translatedText = std::make_shared<ScreenshotOcrPresentation>();
    cached.translatedText->selection = presentation->selection;
    cached.translatedText->lines = presentation->lines;
    cached.translatedText->lines[0].text = QStringLiteral("Translated OCR");
    cached.translatedText->prepareForRendering();
    controller->seedRecognitionResults(cached);
    require(controller->recognitionResultsSnapshot().text->presentation->lines[0].text ==
                QStringLiteral("Visible OCR"),
            "an inactive session must fall back to its cached source result");
    controller->activate(ScreenshotRecognitionSessionController::Mode::Text);
    require(controller->originalImageVisible(), "active OCR is an original-image view");
    presentation->selectAll();
    const auto snapshot = controller->recognitionResultsSnapshot();
    controller->deactivate();
    require(!controller->originalImageVisible(),
            "deactivation immediately excludes recognition export");
    require(
        snapshot.text.has_value() && snapshot.text->presentation != presentation &&
            snapshot.text->presentation->lines.front().text == QStringLiteral("Visible OCR") &&
            snapshot.text->presentation->selection == presentation->selection &&
            snapshot.text->presentation->lines.front().quad == presentation->lines.front().quad &&
            snapshot.text->presentation->selectedText().isEmpty(),
        "capturing before deactivation must preserve visible text and geometry without selection");
    require(snapshot.table.has_value() && snapshot.table->html == table.html &&
                snapshot.qr.has_value() && snapshot.qr->contents == cached.qr->contents &&
                snapshot.translatedText != nullptr &&
                snapshot.translatedText != cached.translatedText &&
                snapshot.translatedText->lines[0].text == QStringLiteral("Translated OCR"),
            "a display snapshot must preserve the session's table and QR results");
    controller->activate(ScreenshotRecognitionSessionController::Mode::Text);
    controller->beginTextEditing();
    require(controller->editing() && !controller->originalImageVisible() &&
                controller->sourceTextDraft() == QStringLiteral("Visible OCR") &&
                controller->recognitionResultsSnapshot().text->presentation->lines[0].text ==
                    QStringLiteral("Visible OCR"),
            "text editor panels must snapshot cached OCR instead of transient editor content");
    controller->setTextDraft(QStringLiteral("Edited\nOCR"));
    controller->applyTextFormatting(QStringLiteral("remove"));
    require(controller->sourceTextDraft() == QStringLiteral("EditedOCR"),
            "translation-page source must include current OCR edits and transforms");
    require(recognition.requests == 0, "capturing cached display results must not request OCR");
    controller->endTextEditing();
    require(controller->activateCachedTextTranslation() &&
                controller->activateCachedTextTranslation() &&
                controller->originalImageTranslationActive() &&
                controller->originalImageVisible() &&
                controller->originalText() == QStringLiteral("Visible OCR") &&
                controller->sourceTextDraft() == QStringLiteral("EditedOCR") &&
                controller->textDraft() == QStringLiteral("Translated OCR"),
            "restoring cached translation must retain the edited source separately from output");
    controller->endTextTranslation();
    require(controller->textDraft() == QStringLiteral("EditedOCR") &&
                controller->sourceTextDraft() == QStringLiteral("EditedOCR") &&
                controller->recognitionResultsSnapshot().translatedText != nullptr,
            "canceling translation must restore the source while retaining its translation cache");
    const snow_shot::storage::ScreenshotTranslationSettings translationSettings;
    const auto previousConfiguration = translationSettings.configuration();
    auto hidden = makeTextSession(recognition, recorder);
    hidden->seedRecognitionResults(cached);
    int invalidatedResults = 0;
    QObject::connect(controller.get(),
                     &ScreenshotRecognitionSessionController::recognitionResultsChanged,
                     [&]() { ++invalidatedResults; });
    require(translationSettings.setConfiguration(
                {QStringLiteral("ja"), QStringLiteral("en"), QStringLiteral("qwen")}),
            "change translation settings after restoring a captured translation");
    require(
        controller->recognitionResultsSnapshot().translatedText == nullptr &&
            controller->textDraft() == QStringLiteral("EditedOCR") &&
            controller->sourceTextDraft() == QStringLiteral("EditedOCR") && invalidatedResults > 0,
        "an explicit translation settings change must invalidate the capture without changing OCR");
    hidden->activate(ScreenshotRecognitionSessionController::Mode::Text);
    hidden->beginTextTranslation();
    require(!hidden->activateCachedTextTranslation() &&
                hidden->originalText() == QStringLiteral("Visible OCR"),
            "first activation of a hidden translation must honor changed translation settings");
    hidden->deactivate();
    require(translationSettings.setConfiguration(previousConfiguration),
            "restore translation settings after the invalidation test");
    for (const bool wrongGeometry : {false, true}) {
        auto invalid = makeTextSession(recognition, recorder);
        if (wrongGeometry) {
            cached.translatedText->lines = presentation->lines;
            cached.translatedText->lines[0].quad.translate(QPointF(1, 0));
        } else {
            cached.translatedText->lines.clear();
        }
        invalid->seedRecognitionResults(cached);
        invalid->activate(ScreenshotRecognitionSessionController::Mode::Text);
        require(
            !invalid->activateCachedTextTranslation() && invalid->hasTextResult() &&
                invalid->recognitionResultsSnapshot().translatedText == nullptr,
            "translation with mismatched source lines or coordinates must not replace valid OCR");
    }
}

void liveDownloadsStillSurfaceThePrompt() {
    ControllableOcrRecognition recognition;
    PromptRecorder recorder;
    auto controller = makeTextSession(recognition, recorder);
    controller->activate(ScreenshotRecognitionSessionController::Mode::Text);
    require(recorder.modelDownloadShows == 0,
            "verification before the download starts must stay silent");
    processFor(250);
    require(recorder.modelDownloadShows == 0,
            "verification before the download starts must stay silent");

    recognition.m_status = {ScreenshotOcrAssetPhase::Downloading, QStringLiteral("models"),
                            qint64(25), qint64(100)};
    processFor(250);
    require(recorder.modelDownloadShows >= 1,
            "an active model download must surface the download prompt");
    require(recorder.modelDownloadMessages.last() ==
                QStringLiteral("Preparing text recognition components (25%)"),
            "the download prompt should report download progress");
    const int recognitionShowsDuringDownload = recorder.recognitionShows;

    recognition.m_ready = true;
    recognition.m_status = {ScreenshotOcrAssetPhase::ReadyCached, QStringLiteral("assets")};
    processFor(250);
    require(recorder.modelDownloadHides == 1,
            "a completed download should hide the download prompt");
    require(recorder.recognitionShows == recognitionShowsDuringDownload + 1,
            "the plain recognition message should return once the download finishes");

    const int showsAfterDownload = recorder.modelDownloadShows;
    recognition.completeWithText();
    processFor(250);
    require(recorder.modelDownloadShows == showsAfterDownload && recorder.modelDownloadHides >= 1,
            "recognition completion must not leave the download prompt behind");
}

// Pinned windows prefetch recognition in the background; that prefetch must
// stay silent while assets verify but still report a real download.
void prefetchVerificationStaysSilentWhileDownloadsSurface() {
    ControllableOcrRecognition recognition;
    PromptRecorder recorder;
    auto controller = makeTextSession(recognition, recorder);
    controller->prefetchText();
    require(recognition.requests == 1, "prefetch should queue one request");
    require(recorder.modelDownloadShows == 0 && recorder.recognitionShows == 0,
            "an inactive prefetch during verification must stay silent");
    processFor(250);
    require(recorder.modelDownloadShows == 0,
            "an inactive prefetch during verification must stay silent");

    recognition.m_status = {ScreenshotOcrAssetPhase::Downloading, QStringLiteral("models"),
                            qint64(0), qint64(100)};
    processFor(250);
    require(recorder.modelDownloadShows >= 1,
            "a background download must still surface the download prompt");

    recognition.m_ready = true;
    recognition.m_status = {ScreenshotOcrAssetPhase::ReadyCached, QStringLiteral("assets")};
    processFor(250);
    require(recorder.modelDownloadHides == 1,
            "a completed background download should hide the download prompt");
    require(recorder.recognitionShows == 0,
            "an inactive prefetch must not show the recognition message");
    recognition.completeWithText();
}

void prefetchDownloadPromptsFollowCurrentHost() {
    for (const bool fallback : {false, true}) {
        for (const bool currentHost : {false, true}) {
            ControllableOcrRecognition recognition;
            PromptRecorder recorder;
            auto actions = recorder.actions();
            actions.isCurrentSession = [currentHost] { return currentHost; };
            if (fallback) {
                actions.showModelDownload = {};
                actions.hideModelDownload = {};
                actions.showStatus = [&](const QString& message, bool error) {
                    require(!error, "asset download fallback remains an informational prompt");
                    ++recorder.modelDownloadShows;
                    recorder.modelDownloadMessages.append(message);
                };
                actions.hideLoading = [&] { ++recorder.modelDownloadHides; };
            }
            ScreenshotRecognitionSessionController controller(&recognition, nullptr, nullptr,
                                                              std::move(actions));
            QImage image(64, 64, QImage::Format_ARGB32_Premultiplied);
            image.fill(Qt::white);
            controller.setTarget({QStringLiteral("prefetch-host"), image, QRectF(0, 0, 64, 64)});
            const int initialDownloadHides = recorder.modelDownloadHides;
            controller.prefetchText();
            require(!controller.active() && !controller.ownsContentAttachment() &&
                        recorder.modelDownloadShows == 0,
                    "prefetch asset verification does not require or acquire a view");
            recognition.m_status = {ScreenshotOcrAssetPhase::Downloading, QStringLiteral("models"),
                                    qint64(25), qint64(100)};
            processFor(250);
            require(currentHost ? recorder.modelDownloadShows > 0
                                : recorder.modelDownloadShows == 0,
                    "background asset prompts publish only for the host's current controller");
            recognition.m_ready = true;
            recognition.m_status = {ScreenshotOcrAssetPhase::ReadyCached, QStringLiteral("assets")};
            processFor(250);
            require(recorder.modelDownloadHides == initialDownloadHides + (currentHost ? 1 : 0) &&
                        recorder.recognitionShows == 0,
                    "asset prompt cleanup preserves inactive non-current host UI");
            recognition.completeWithText();
        }
    }
}

void prefetchDownloadFailuresFollowCurrentHost() {
    for (const bool transferHost : {false, true}) {
        ControllableOcrRecognition recognition;
        PromptRecorder recorder;
        bool currentHost = true;
        int errors = 0;
        QString lastError;
        auto actions = recorder.actions();
        actions.isCurrentSession = [&] { return currentHost; };
        actions.showStatus = [&](const QString& message, bool error) {
            if (error) {
                ++errors;
                lastError = message;
            }
        };
        ScreenshotRecognitionSessionController controller(&recognition, nullptr, nullptr,
                                                          std::move(actions));
        QImage image(64, 64, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::white);
        controller.setTarget({QStringLiteral("prefetch-failure"), image, QRectF(0, 0, 64, 64)});
        controller.prefetchText();
        recognition.m_status = {ScreenshotOcrAssetPhase::Downloading, QStringLiteral("models"),
                                qint64(25), qint64(100)};
        processFor(250);
        require(recorder.modelDownloadShows > 0 && !controller.active() &&
                    !controller.ownsContentAttachment(),
                "failed-prefetch fixture visibly downloads before acquiring a view");
        currentHost = !transferHost;
        recognition.completeWithError(QStringLiteral("Test OCR asset download failed"));
        processFor(150);
        require(errors == (transferHost ? 0 : 1) &&
                    (transferHost || lastError == QStringLiteral("Test OCR asset download failed")),
                "visible background download failures notify only the controller's current host");
        require(recorder.modelDownloadHides == (transferHost ? 0 : 1),
                "retired background download cleanup cannot hide the incoming host's prompt");
    }
}

void translationLanguageSelectsUseCodePrefixGroups() {
    const snow_shot::storage::ScreenshotTranslationSettings settings;
    const auto previousConfiguration = settings.configuration();
    require(settings.setLayoutProcessing(QStringLiteral("original")),
            "select Original layout before opening language settings");
    QApplication::setQuitOnLastWindowClosed(false);
    QWidget owner;
    SnowShotApiClient apiClient(QStringLiteral("http://127.0.0.1:1"));
    const snow_shot::CustomAiModelConfiguration model{
        QStringLiteral("11111111-1111-4111-8111-111111111111"),
        QStringLiteral("Test model"),
        QStringLiteral("http://127.0.0.1:1"),
        {},
        QStringLiteral("test-model"),
        true};
    const auto previousModels = snow_shot::storage::ApiConfigurationSettings().customModels();
    require(snow_shot::storage::ApiConfigurationSettings().setCustomModels({model}),
            "configure custom model through the shared settings boundary");
    ScreenshotRecognitionSessionActions actions;
    actions.translationSettingsOwner = [&owner]() { return &owner; };
    auto controller = std::make_unique<ScreenshotRecognitionSessionController>(
        nullptr, nullptr, &apiClient, std::move(actions));

    controller->openTranslationSettings();
    auto* modal = controller->findChild<adqt::widgets::AdModal*>(
        QStringLiteral("screenshotTranslationSettingsModal"));
    require(modal && modal->ownerWindow() == &owner && modal->windowModality() == Qt::WindowModal,
            "translation settings are modal to their source window");
    QWidget* content = modal->contentWidget();
    auto* source = content == nullptr ? nullptr
                                      : content->findChild<adqt::widgets::AdSelect*>(
                                            QStringLiteral("screenshotTranslationSourceLanguage"));
    auto* target = content == nullptr ? nullptr
                                      : content->findChild<adqt::widgets::AdSelect*>(
                                            QStringLiteral("screenshotTranslationTargetLanguage"));
    require(source != nullptr && target != nullptr,
            "translation settings should expose source and target language selects");
    auto* originalImage = content->findChild<adqt::widgets::AdSwitch*>(
        QStringLiteral("screenshotTranslationOriginalImage"));
    const bool previousOriginalImage = settings.originalImageTranslationEnabled();
    require(originalImage != nullptr && originalImage->isChecked() == previousOriginalImage,
            "translation settings should reflect the shared original image translation setting");
    originalImage->setChecked(!previousOriginalImage);
    require(settings.originalImageTranslationEnabled() == previousOriginalImage,
            "editing the original image toggle should wait for OK before saving");
    require(source->popupLayerMode() == adqt::widgets::AdSelect::PopupLayerMode::QtTool &&
                target->popupLayerMode() == adqt::widgets::AdSelect::PopupLayerMode::QtTool,
            "translation language selects should use Qt tool popups");

    for (auto* select : content->findChildren<adqt::widgets::AdSelect*>()) {
        require(select->searchEnabled(), "translation settings selects support input filtering");
        const auto previous = select->currentValue();
        select->setSearchText(QStringLiteral("no-matching-translation-option-1937"));
        require(select->currentValue() == previous,
                "filtering translation options cannot change the value");
        select->setSearchText(QString());
    }

    const auto sourceOptions = source->options();
    const auto targetOptions = target->options();
    const auto& languages = snow_shot::translation::translationLanguages();
    require(sourceOptions.size() == languages.size() + 1 &&
                targetOptions.size() == languages.size(),
            "language selects should contain the canonical catalog plus source auto-detection");
    require(sourceOptions.constFirst().value == QStringLiteral("auto") &&
                sourceOptions.constFirst().group.isEmpty(),
            "auto-detect should remain outside language groups");
    const auto groupFor = [](const auto& options, const QString& code) {
        const auto option = std::find_if(options.cbegin(), options.cend(),
                                         [&](const auto& item) { return item.value == code; });
        return option == options.cend() ? QString{} : option->group;
    };
    require(groupFor(sourceOptions, QStringLiteral("ar")) == QStringLiteral("A") &&
                groupFor(sourceOptions, QStringLiteral("de")) == QStringLiteral("D") &&
                groupFor(sourceOptions, QStringLiteral("en")) == QStringLiteral("E") &&
                groupFor(sourceOptions, QStringLiteral("zh-Hans")) == QStringLiteral("Z"),
            "source language options should group by the first character of their code");
    require(targetOptions.constFirst().group == QStringLiteral("A") &&
                targetOptions.constLast().group == QStringLiteral("Z") &&
                groupFor(targetOptions, QStringLiteral("zh-Hans")) == QStringLiteral("Z"),
            "target language options should group by the first character of their code");

    adqt::widgets::AdSelect* service = nullptr;
    for (auto* select : content->findChildren<adqt::widgets::AdSelect*>()) {
        if (select != source && select != target)
            service = select;
    }
    require(service != nullptr, "language settings include a service selector");
    require(service->isEnabled(), "configured custom models enable the service selector");
    service->setCurrentValue(model.selectionId());
    source->setCurrentValue(QStringLiteral("en"));
    target->setCurrentValue(QStringLiteral("zh-Hans"));

    QWidget otherOwner;
    otherOwner.show();
    ScreenshotRecognitionSessionActions otherActions;
    otherActions.translationSettingsOwner = [&otherOwner] { return &otherOwner; };
    ScreenshotRecognitionSessionController otherController(nullptr, nullptr, &apiClient,
                                                           std::move(otherActions));
    otherController.openTranslationSettings();
    auto* otherModal = otherController.findChild<adqt::widgets::AdModal*>(
        QStringLiteral("screenshotTranslationSettingsModal"));
    require(otherModal && otherModal->isOpen() && otherModal->ownerWindow() == &otherOwner,
            "another owner can open its own translation settings");
    auto* otherContents = otherModal->contentWidget();
    auto* otherImage = otherContents->findChild<adqt::widgets::AdSwitch*>(
        QStringLiteral("screenshotTranslationOriginalImage"));
    auto* otherTarget = otherContents->findChild<adqt::widgets::AdSelect*>(
        QStringLiteral("screenshotTranslationTargetLanguage"));
    require(otherImage && otherImage->isChecked() == previousOriginalImage && otherTarget,
            "the second dialog loads the persisted setting while the first has a draft");

    modal->closeRequested(adqt::widgets::AdModal::CloseReason::OkAction);
    require(settings.layoutProcessing() == QStringLiteral("original") &&
                settings.configuration().modelId == model.selectionId(),
            "accepting translation languages preserves the separate layout processing choice");
    require(settings.originalImageTranslationEnabled() == !previousOriginalImage,
            "OK should persist the original image translation toggle");
    otherTarget->setCurrentValue(QStringLiteral("de"));
    otherModal->closeRequested(adqt::widgets::AdModal::CloseReason::OkAction);
    require(!otherModal->isOpen() &&
                settings.configuration().targetLanguage == QStringLiteral("de") &&
                settings.originalImageTranslationEnabled() == !previousOriginalImage,
            "saving a language from the second window preserves the saved original image setting");
    require(settings.setConfiguration(previousConfiguration), "restore translation configuration");
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    controller->openTranslationSettings();
    modal = controller->findChild<adqt::widgets::AdModal*>(
        QStringLiteral("screenshotTranslationSettingsModal"));
    require(modal != nullptr, "translation settings should reopen after accepting");
    originalImage = modal->contentWidget()->findChild<adqt::widgets::AdSwitch*>(
        QStringLiteral("screenshotTranslationOriginalImage"));
    require(originalImage != nullptr && originalImage->isChecked() == !previousOriginalImage,
            "reopening the popup should load the saved toggle");
    originalImage->setChecked(previousOriginalImage);
    modal->closeRequested(adqt::widgets::AdModal::CloseReason::CancelAction);
    require(settings.originalImageTranslationEnabled() == !previousOriginalImage,
            "Cancel should discard edits to the original image translation toggle");
    require(settings.setOriginalImageTranslationEnabled(previousOriginalImage),
            "restore original image translation setting");
    require(snow_shot::storage::ApiConfigurationSettings().setCustomModels(previousModels),
            "restore custom models");
    QCoreApplication::sendPostedEvents();
    QCoreApplication::processEvents();
}
} // namespace

void runLatexRecognitionTests();

void documentSessionCancelsPendingRequestOnAccountChange() {
    using Mode = ScreenshotRecognitionSessionController::Mode;
    QTcpServer server;
    require(server.listen(QHostAddress::LocalHost), "document test server listens");
    auto client = std::make_unique<SnowShotApiClient>(
        QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort()));
    ScreenshotRecognitionSessionController session(nullptr, nullptr, client.get(), {});
    QImage original(64, 48, QImage::Format_ARGB32);
    original.fill(Qt::white);
    session.setTarget({QStringLiteral("document-account"), original, QRectF(0, 0, 64, 48)});

    session.activate(Mode::Document);
    require(session.busy(Mode::Document), "document request is still preparing");
    client->setAccountAccessToken(QByteArrayLiteral("new-account"));
    require(!session.busy(Mode::Document) &&
                !session.workflowState().value(QStringLiteral("error")).toString().isEmpty(),
            "account change settles the cancelled request");
    require(QThreadPool::globalInstance()->waitForDone(5000), "document encoding settles");
    QCoreApplication::sendPostedEvents(client.get(), QEvent::MetaCall);
    QCoreApplication::processEvents();
    require(!server.hasPendingConnections(), "cancelled encoding cannot upload");

    session.retryRecognition();
    require(session.busy(Mode::Document), "retry starts under the current account");
    client.reset();
    require(!session.busy(Mode::Document), "provider destruction clears the document busy state");
}

void backgroundDocumentCopyIgnoresRetiredActions() {
    using Mode = ScreenshotRecognitionSessionController::Mode;
    const snow_shot::storage::ScreenshotSettings settings;
    const bool saved = settings.copyImageFileToClipboard();
    const auto restore = qScopeGuard([&] { settings.setCopyImageFileToClipboard(saved); });
    require(settings.setCopyImageFileToClipboard(false), "copy the document as rich text");
    SpreadsheetOpenTestReceiver launcher;
    for (const bool opening : {false, true}) {
        BackgroundCopyResult copy;
        bool opened = false;
        ScreenshotRecognitionSessionController session(nullptr, nullptr, nullptr, {});
        ScreenshotRecognitionResults cached;
        cached.key = QStringLiteral("document-copy");
        auto document = std::make_shared<ScreenshotRecognizedDocument>();
        document->html = QStringLiteral("<p>Cached document</p>");
        cached.document = document;
        session.setTarget({cached.key, QImage(64, 64, QImage::Format_RGB32), QRectF(0, 0, 64, 64)});
        if (opening) {
            session.seedRecognitionResults(cached);
            session.activate(Mode::Document);
            require(session.openDocumentFile([&] { opened = true; }) &&
                        session.busy(Mode::Document),
                    "start opening the document before Copy");
            require(QThreadPool::globalInstance()->waitForDone(5000), "queue the open callback");
        } else {
            session.activate(Mode::Document);
            session.seedRecognitionResults(cached);
            require(!session.workflowState().value(u"error").toString().isEmpty(),
                    "a previous service error is still present when the cache arrives");
        }
        copy.start(session);
        require(!session.busy(Mode::Document), "copy immediately retires pending document opens");
        QCoreApplication::sendPostedEvents(&session, QEvent::MetaCall);
        translation_tests::waitUntil([&] { return copy.ready; }, "copy the cached document");
        require(!opened && launcher.calls == 0 && copy.error.isEmpty() && copy.mime &&
                    copy.mime->hasHtml() && copy.mime->text().trimmed() == u"Cached document",
                "only the cached document copy survives capture teardown");
    }
}

void documentSessionUsesImmutableCacheAndPreservesSelection() {
    using Mode = ScreenshotRecognitionSessionController::Mode;
    QPointer<ScreenshotRecognitionWindow> window;
    ScreenshotRecognitionSessionActions actions;
    actions.ensureContent = [&]() -> ScreenshotRecognitionWindow* {
        if (!window) {
            window = new ScreenshotRecognitionWindow({});
            require(window->present({QGuiApplication::primaryScreen(), nullptr,
                                     QRect(300, 180, 300, 220), QRectF(0, 0, 300, 220)}),
                    "document fixture presented");
        }
        return window;
    };
    ScreenshotRecognitionSessionController session(nullptr, nullptr, nullptr, actions);
    QImage original(300, 220, QImage::Format_ARGB32);
    original.fill(Qt::white);
    session.setTarget({QStringLiteral("document-target"), original, QRectF(0, 0, 300, 220)});
    auto document = std::make_shared<ScreenshotRecognizedDocument>();
    document->html = QStringLiteral("<h1>Title</h1><p>Editable export, read-only preview.</p>");
    ScreenshotRecognitionResults cached;
    cached.key = QStringLiteral("document-target");
    cached.document = document;
    session.seedRecognitionResults(cached);
    session.activate(Mode::Document);
    require(window && !session.busy() && session.fileExportSnapshot()->document == document,
            "cache reused without a provider or recognition charge");
    auto* editor = window->findChild<QTextEdit*>();
    require(editor && editor->isReadOnly(), "document preview read-only");
    auto cursor = editor->textCursor();
    cursor.setPosition(0);
    cursor.setPosition(5, QTextCursor::KeepAnchor);
    editor->setTextCursor(cursor);
    session.setShowOriginalImage(true);
    session.setShowOriginalImage(false);
    require(editor->textCursor().selectedText() == QStringLiteral("Title"),
            "image toggle preserves document selection");
    auto mime = session.recognitionClipboardMimeData();
    require(mime && mime->hasHtml() && mime->text() == QStringLiteral("Title"),
            "selected rich copy");
    QApplication::clipboard()->setText(QStringLiteral("previous contents"));
    require(window->copyVisibleContentToClipboard(), "document selection schedules copy");
    require(QApplication::clipboard()->text() == QStringLiteral("previous contents"),
            "document copy does not publish synchronously");
    translation_tests::waitUntil(
        [&] { return QApplication::clipboard()->text() == QStringLiteral("Title"); },
        "asynchronous document copy preserves selected text");
    require(QApplication::clipboard()->mimeData()->hasHtml(), "document copy preserves rich text");

    editor->setTextCursor(cursor);
    require(window->copyVisibleContentToClipboard(), "document selection schedules another copy");
    static_cast<void>(ScreenshotClipboardService::reservePublication());
    QApplication::clipboard()->setText(QStringLiteral("newer copy"));
    session.deactivate();
    session.activate(Mode::Document);
    translation_tests::flushEvents();
    require(QApplication::clipboard()->text() == QStringLiteral("newer copy"),
            "superseded document copy does not overwrite the clipboard");
    require(session.fileExportSnapshot()->document == document,
            "session reentry reuses immutable result");
    session.setTarget({QStringLiteral("different-target"), original, QRectF(0, 0, 300, 220)});
    require(!session.cachedRecognitionResults().document,
            "different selection cannot reuse stale document");
    session.deactivate();
    delete window.data();
}

void documentCacheEvictsLeastRecentlyUsedResults() {
    ScreenshotRecognitionSessionController session(nullptr, nullptr, nullptr, {});
    QImage original(20, 20, QImage::Format_RGB32);
    original.fill(Qt::white);
    const auto setTarget = [&](const QString& key) {
        session.setTarget({key, original, QRectF(0, 0, 20, 20)});
    };
    auto document = std::make_shared<ScreenshotRecognizedDocument>();
    document->html = QStringLiteral("<p>Document cache</p>");
    // Qt shares the image allocation. Count each distinct key against cache admission.
    const QImage image(4096, 4096, QImage::Format_RGB32);
    document->images.insert(QStringLiteral("image"), image);
    for (int i = 0; i < 3; ++i) {
        const auto key = QString::number(i);
        setTarget(key);
        ScreenshotRecognitionResults cached;
        cached.key = key;
        cached.document = document;
        session.seedRecognitionResults(std::move(cached));
    }
    setTarget(QStringLiteral("0"));
    require(session.cachedRecognitionResults().document == document, "touch the oldest entry");
    setTarget(QStringLiteral("3"));
    ScreenshotRecognitionResults cached;
    cached.key = QStringLiteral("3");
    cached.document = document;
    session.seedRecognitionResults(std::move(cached));
    setTarget(QStringLiteral("1"));
    require(!session.cachedRecognitionResults().document, "evict the least recently used entry");
    setTarget(QStringLiteral("0"));
    require(session.cachedRecognitionResults().document == document,
            "keep the recently used entry");
}

void documentPreviewDisplaysBeforeFormulaAssetsAreReady() {
    using Mode = ScreenshotRecognitionSessionController::Mode;
    QTcpServer server;
    require(server.listen(QHostAddress::LocalHost), "document preview fixture listens");
    SnowShotApiClient client(QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort()));
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
        auto* socket = server.nextPendingConnection();
        const auto respond = [socket, request = QByteArray{}]() mutable {
            request += socket->readAll();
            const auto end = request.indexOf("\r\n\r\n");
            if (end < 0)
                return;
            for (const auto& line : request.left(end).split('\n')) {
                if (line.toLower().startsWith("content-length:") &&
                    request.size() - end - 4 < line.mid(15).trimmed().toLongLong())
                    return;
            }
            const QByteArray body =
                R"({"code":0,"data":{"md_results":"# Preview\n\n$x^2$ and $x^2$"}})";
            socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                          QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
            socket->disconnectFromHost();
        };
        QObject::connect(socket, &QTcpSocket::readyRead, socket, respond);
    });
    ScreenshotRecognitionWindow window({});
    require(window.present({QGuiApplication::primaryScreen(), nullptr, QRect(300, 180, 300, 220),
                            QRectF(0, 0, 300, 220)}),
            "present document preview");
    ScreenshotRecognitionSessionActions actions;
    actions.ensureContent = [&] { return &window; };
    ScreenshotRecognitionSessionController session(nullptr, nullptr, &client, actions);
    QImage image(64, 48, QImage::Format_RGB32);
    image.fill(Qt::white);
    session.setTarget({QStringLiteral("formula-preview"), image, QRectF(0, 0, 64, 48)});
    bool previewWhileBusy = false;
    QPointer<QTextDocument> preview;
    QObject::connect(&window, &ScreenshotRecognitionWindow::resultPageChanged, &window, [&] {
        auto* editor = window.findChild<QTextEdit*>();
        if (editor && editor->toPlainText().contains(QStringLiteral("Preview")) &&
            session.busy(Mode::Document)) {
            previewWhileBusy = true;
            preview = editor->document();
        }
    });
    session.activate(Mode::Document);
    translation_tests::waitUntil([&] { return !session.busy(Mode::Document); },
                                 "document formulas finish");
    const auto snapshot = session.fileExportSnapshot();
    require(previewWhileBusy && preview && snapshot && snapshot->document->images.size() == 2,
            "publish a first frame before rendering both formula occurrences");
    require(window.findChild<QTextEdit*>()->document() == preview,
            "the final assets update the existing preview");
    const auto& images = snapshot->document->images;
    require(images.value(QStringLiteral("snow-document-formula-0")).cacheKey() ==
                images.value(QStringLiteral("snow-document-formula-1")).cacheKey(),
            "identical formulas share a raster");
    require(session.workflowResult()
                .value(QStringLiteral("html"))
                .toString()
                .contains(QStringLiteral("data:image/png;base64,")),
            "the completed workflow exposes embedded images");
}

int main(int argc, char** argv) {
    QApplication application(argc, argv);
    QTemporaryDir temporary;
    require(temporary.isValid(), "create isolated recognition test storage");
    const QString executable = QDir(temporary.path()).filePath(QStringLiteral("bin"));
    require(QDir().mkpath(executable), "create test executable directory");
    snow_shot::storage::initializeStorageLayout({executable, temporary.path()});
    snow_shot::storage::StorageInitializationOptions options;
    options.debounceMilliseconds = 60000;
    require(snow_shot::storage::ApplicationStorage::instance().initialize(options).success,
            "initialize recognition test storage");
    if (application.arguments().contains(QStringLiteral("--content-attachment-only"))) {
        sharedContentAttachmentLifecycle();
        snow_shot::storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--asset-prompts-only"))) {
        cachedVerificationStaysSilent();
        liveDownloadsStillSurfaceThePrompt();
        prefetchVerificationStaysSilentWhileDownloadsSurface();
        prefetchDownloadPromptsFollowCurrentHost();
        prefetchDownloadFailuresFollowCurrentHost();
        snow_shot::storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--latex-only"))) {
        runLatexRecognitionTests();
        snow_shot::storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--cached-text-only")) ||
        application.arguments().contains(QStringLiteral("--cached-text-benchmark"))) {
        cachedTextResultAccess(
            application.arguments().contains(QStringLiteral("--cached-text-benchmark")));
        snow_shot::storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--notification-lifetime-only"))) {
        runRecognitionNotificationLifetimeTests();
        snow_shot::storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--recognition-model-only"))) {
        runRecognitionModelTests();
        snow_shot::storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--document-only"))) {
        documentSessionCancelsPendingRequestOnAccountChange();
        backgroundDocumentCopyIgnoresRetiredActions();
        documentSessionUsesImmutableCacheAndPreservesSelection();
        documentCacheEvictsLeastRecentlyUsedResults();
        documentPreviewDisplaysBeforeFormulaAssetsAreReady();
        snow_shot::storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--original-image-only"))) {
        originalImageOverridePreservesSessionState();
        snow_shot::storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--original-image-preview-only"))) {
        originalImagePreviewFollowsTextSessionLifecycle();
        snow_shot::storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--ocr-defaults-only"))) {
        pendingTypesettingUsesExplicitPunctuation();
        workflowRejectsUnavailableTypesetting();
        normalizedPreviewRetainsOcrCoordinates();
        historyPublishesFormattingWithoutTextChanges();
        quickConversionUsesPreviewSelection();
        quickConversionEditsTheCurrentDraft();
        quickConversionCancelsPendingTypesetting();
        caseConversionRespectsEditsDuringToolbarRefresh();
        quickConversionComposesWithParagraphs();
        quickConversionUsesSelectedTableCells();
        freshCopyChecksReservationBeforeRendering();
        backgroundCopyObservesDraftRevision();
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
        translationDocumentHonorsRasterBudget();
        caseCommandsRespectTranslationState();
        detachedTranslationCopyUsesEditorAndOutputSettings();
        detachedTranslationTracksProviderChanges();
        supersededCopyRetiresPendingTranslation();
#endif
        backgroundCopySkipsParagraphsForOcrSelection();
        backgroundCopyWaitsForReplacementOcr();
        changingTextRecognitionModelRefreshesOnlyTheCurrentResult();
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
        backgroundCopyUsesSuccessfulTranslationRetry();
        changingRecognitionModelRetranslatesTheNewText();
#endif
        copyingBeforeOcrCompletesPreservesWorkflowResult();
        sourceCopyRespectsRecognitionAvailability();
        smartTypesettingUsesRecognizedLayout();
        // The competing write needs the offscreen clipboard to avoid native clipboard locks.
        smartTypesettingShortcutWaitsForClipboard();
        paragraphFailuresAndStaleEdits();
        fullTextCopySettlesWhenParagraphProviderIsDestroyed();
        recognizedTextDefaultsApplyOnFirstEditAndOriginalCopy();
        snow_shot::storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--ocr-background-only"))) {
        detachedCopySkipsTextPresentation();
        cachedRecognitionUsesTheSelectedFillStyle();
        failedBackgroundRefreshKeepsDisplayedColors();
        recognitionSnapshotsRetainPreparedColors();
        snow_shot::storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--table-only"))) {
        backgroundCopyPreservesBlankTableStructure();
        tableSelectionCopyPreservesMergedCells();
        tablePreparationPreservesSessionAndSiblingPopovers();
        snow_shot::storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--image-conversion-network-only"))) {
        runImageConversionNetworkTests();
        snow_shot::storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--image-conversion-only"))) {
        runImageConversionTests();
        snow_shot::storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--image-conversion-clipboard-only"))) {
        runImageConversionClipboardTests();
        snow_shot::storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    runOriginalImageTranslationTests();
    if (application.arguments().contains(QStringLiteral("--translation-only"))) {
        snow_shot::storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    copyingBeforeOcrCompletesPreservesWorkflowResult();
    sourceCopyRespectsRecognitionAvailability();
    freshCopyChecksReservationBeforeRendering();
    backgroundCopyObservesDraftRevision();
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    translationDocumentHonorsRasterBudget();
    caseCommandsRespectTranslationState();
    detachedTranslationCopyUsesEditorAndOutputSettings();
    detachedTranslationTracksProviderChanges();
    supersededCopyRetiresPendingTranslation();
#endif
    backgroundCopySkipsParagraphsForOcrSelection();
    backgroundCopyWaitsForReplacementOcr();
    changingTextRecognitionModelRefreshesOnlyTheCurrentResult();
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    backgroundCopyUsesSuccessfulTranslationRetry();
    changingRecognitionModelRetranslatesTheNewText();
#endif
    pendingTypesettingUsesExplicitPunctuation();
    workflowRejectsUnavailableTypesetting();
    normalizedPreviewRetainsOcrCoordinates();
    historyPublishesFormattingWithoutTextChanges();
    quickConversionUsesPreviewSelection();
    quickConversionEditsTheCurrentDraft();
    quickConversionCancelsPendingTypesetting();
    caseConversionRespectsEditsDuringToolbarRefresh();
    quickConversionComposesWithParagraphs();
    quickConversionUsesSelectedTableCells();
    smartTypesettingUsesRecognizedLayout();
    headlessWorkflowResultsAndEdits();
    cachedTextResultAccess();
    originalImagePreviewFollowsTextSessionLifecycle();
    deactivationNotifiesOnlyOnStateTransition();
    backgroundCopyPreservesBlankTableStructure();
    tableSelectionCopyPreservesMergedCells();
    tablePreparationPreservesSessionAndSiblingPopovers();
    detachedCopySkipsTextPresentation();
    cachedRecognitionUsesTheSelectedFillStyle();
    failedBackgroundRefreshKeepsDisplayedColors();
    translationLanguageSelectsUseCodePrefixGroups();
    recognitionSnapshotsRetainPreparedColors();
    displayedRecognitionSnapshotPreservesCachedResults();
    cachedVerificationStaysSilent();
    liveDownloadsStillSurfaceThePrompt();
    prefetchVerificationStaysSilentWhileDownloadsSurface();
    prefetchDownloadPromptsFollowCurrentHost();
    prefetchDownloadFailuresFollowCurrentHost();
    snow_shot::storage::ApplicationStorage::instance().shutdown();
    return 0;
}
