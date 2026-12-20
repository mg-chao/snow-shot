#include "snow_shot/presentation/screenshotocrpresentation.h"
#include "../src/presentation/ocr/screenshotocrtranslationcoordinator_p.h"
#include "snow_shot/presentation/screenshotocrtextlayout.h"
#include "snow_shot/presentation/screenshotrecognitionsessioncontroller.h"
#include "snow_shot/presentation/screenshotrecognitionwindow.h"
#include "snow_shot/presentation/translationpagecontroller.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/settingsadapters.h"
#include "snow_shot/translation/translationservice.h"
#include "translation_image_copy_test_support.h"
#include "theme/theme_manager.h"
#include "widgets/modal.h"
#include "widgets/switch.h"

#include <QCoreApplication>
#include <QClipboard>
#include <QApplication>
#include <QScrollBar>
#include <QScopeGuard>
#include <QTextEdit>
#include <QDataStream>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMimeData>
#include <QNetworkReply>
#include <QSignalBlocker>
#include <QSemaphore>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTextDocument>
#include <QThread>
#include <QThreadPool>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>

#if defined(SNOW_SHOT_TEST_PINNED_TRANSLATION)
#include "recognition_attachment_test_access.h"
#include "snow_shot/presentation/screenshotpinnedwindow.h"
#include "snow_shot/presentation/screenshotpinnedrenderpreparation.h"
#include "snow_shot/presentation/screenshotpinnededitcontroller.h"
#include "snow_shot/presentation/screenshotfloatingtoolpalettewindow.h"
#include "snow_shot/presentation/screenshottoolpalette.h"
#include "snow_shot/presentation/screenshotgeometry.h"
#include "snow_draw_qt/snow_canvas_widget.h"
#include "widgets/context_menu.h"
#include "widgets/button.h"
#include <QAction>
#include <QApplication>
#include <QContextMenuEvent>
#include <QGraphicsItem>
#include <QGraphicsScene>
#include <QGraphicsView>
#include <QScreen>
#include <QWheelEvent>
#endif

namespace {
// The built-in eight-slot policy is independently covered by TranslationService tests. Only
// scenarios that need queued work use this boundary; presentation fixtures use fixed small inputs.
constexpr int kBuiltInTranslationConcurrency = 8;

#if defined(SNOW_SHOT_TEST_PINNED_TRANSLATION)
QList<QGraphicsItem*> ocrGlyphItems(QGraphicsView* layer) {
    if (layer == nullptr || layer->scene() == nullptr) {
        return {};
    }
    auto items = layer->scene()->items();
    items.erase(std::remove_if(items.begin(), items.end(),
                               [](const QGraphicsItem* item) { return item->zValue() != 0.0; }),
                items.end());
    return items;
}
#endif

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::_Exit(EXIT_FAILURE);
    }
}

qreal renderedFontSize(const ScreenshotOcrLine& line) {
    ScreenshotOcrTextLayout layout;
    QTransform transform;
    qreal size = 0;
    require(configureScreenshotOcrTextLayout(layout, line, {}, QApplication::font(), Qt::black, {},
                                             &transform, &size),
            "translated OCR font size must be measurable");
    return size;
}

void waitUntil(const std::function<bool()>& condition, const char* message) {
    QElapsedTimer timer;
    timer.start();
    while (!condition() && timer.elapsed() < 5000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(1);
    }
    require(condition(), message);
}

#if defined(SNOW_SHOT_TEST_PINNED_TRANSLATION)
QImage renderPinSnapshot(const ScreenshotPinnedImageSnapshot& snapshot, QObject& receiver) {
    auto artifact = std::make_shared<ScreenshotExportArtifact>(snapshot.source);
    std::optional<ScreenshotExportImageResult> rendered;
    require(
        snapshot.error.isEmpty() &&
            artifact->requestImage(&receiver, [&](auto result) { rendered = std::move(result); }),
        "request the source-resolution image of the merged pin");
    waitUntil([&] { return rendered.has_value(); }, "render the merged pin");
    require(rendered->succeeded(), "the merged pin renders successfully");
    return rendered->image;
}
#endif

QTimer* translationUpdateTimer(const ScreenshotRecognitionSessionController& controller) {
    auto* timer = controller.findChild<QTimer*>(QStringLiteral("screenshotTranslationUpdateTimer"));
    require(timer != nullptr, "the translation controller owns a batching timer");
    return timer;
}

void configureTranslation(bool overlay = true, const QString& model = QStringLiteral("model-a")) {
    const snow_shot::storage::ScreenshotTranslationSettings settings;
    require(settings.setOriginalImageTranslationEnabled(overlay) &&
                settings.setCopyTranslationResultsAsImage(false),
            "set translation display mode and use text for clipboard assertions");
    require(settings.setConfiguration({QStringLiteral("en"), QStringLiteral("zh-Hans"), model,
                                       QStringLiteral("original")}),
            "set translation languages and model");
}

class TranslationServer final : public QObject {
  public:
    struct Stream {
        QPointer<QTcpSocket> socket;
        QJsonObject body;
        QString text;
        bool headersSent = false;
    };

    TranslationServer() {
        require(server.listen(QHostAddress::LocalHost), "listen on a local translation test port");
        connect(&server, &QTcpServer::newConnection, this, [this]() {
            while (server.hasPendingConnections()) {
                QTcpSocket* socket = server.nextPendingConnection();
                connect(socket, &QTcpSocket::readyRead, this,
                        [this, socket]() { readRequest(socket); });
                connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            }
        });
    }

    QString url() const {
        return QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort());
    }

    void waitForStreams(int count) {
        waitUntil([&]() { return streams.size() >= count; },
                  qPrintable(QStringLiteral("expected %1 translation requests").arg(count)));
        require(streams.size() == count, "translation queue must not dispatch extra requests");
        // Parallel HTTP connections can arrive in any order. Address each received batch
        // by its source text so response ordering is controlled by the test, not the OS.
        std::stable_sort(
            streams.begin() + orderedStreams, streams.end(),
            [](const Stream& first, const Stream& second) { return first.text < second.text; });
        orderedStreams = count;
    }

    static QByteArray deltaEvent(const QString& text) {
        const QJsonObject body{
            {QStringLiteral("choices"),
             QJsonArray{QJsonObject{
                 {QStringLiteral("delta"), QJsonObject{{QStringLiteral("content"), text}}}}}}};
        return QByteArrayLiteral("data: ") + QJsonDocument(body).toJson(QJsonDocument::Compact) +
               QByteArrayLiteral("\n\n");
    }

    void send(int index, const QByteArray& data) {
        const auto socket = streams.at(index).socket;
        require(socket != nullptr && socket->state() == QAbstractSocket::ConnectedState,
                "stream should remain connected");
        startStream(index);
        socket->write(data);
        socket->flush();
    }

    void delta(int index, const QString& text) {
        send(index, deltaEvent(text));
    }

    void finish(int index) {
        send(index, QByteArrayLiteral("data: [DONE]\n\n"));
        streams.at(index).socket->disconnectFromHost();
    }

    void fail(int index) {
        // Leave HTTP open: the client must close a terminal SSE error itself.
        send(index, QByteArrayLiteral("event: error\ndata: {\"message\":\"test failure\"}\n\n"));
    }

    void rateLimit(int index) {
        auto& stream = streams[index];
        require(!stream.headersSent && stream.socket != nullptr,
                "rate-limit response must precede stream headers");
        const QByteArray body = QByteArrayLiteral("{\"detail\":\"rate limited\"}");
        stream.headersSent = true;
        stream.socket->write(
            QByteArrayLiteral("HTTP/1.1 429 Too Many Requests\r\nRetry-After: 60\r\n"
                              "Content-Type: application/json\r\nContent-Length: ") +
            QByteArray::number(body.size()) + QByteArrayLiteral("\r\nConnection: close\r\n\r\n") +
            body);
        stream.socket->disconnectFromHost();
    }

    bool disconnected(int index) const {
        const auto socket = streams.at(index).socket;
        return socket == nullptr || socket->state() == QAbstractSocket::UnconnectedState;
    }

    QVector<Stream> streams;
    int modelRequests = 0;
    bool rejectModels = false;
    bool holdModels = false;
    bool holdStreamHeaders = false;

  private:
    void startStream(qsizetype index) {
        auto& stream = streams[index];
        if (stream.headersSent)
            return;
        stream.headersSent = true;
        stream.socket->write(QByteArrayLiteral(
            "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n"));
        stream.socket->flush();
    }

    void readRequest(QTcpSocket* socket) {
        if (socket->property("handled").toBool()) {
            return;
        }
        QByteArray input = socket->property("input").toByteArray() + socket->readAll();
        socket->setProperty("input", input);
        const qsizetype headerEnd = input.indexOf("\r\n\r\n");
        if (headerEnd < 0) {
            return;
        }
        int contentLength = 0;
        for (const QByteArray& header : input.left(headerEnd).split('\n')) {
            if (header.toLower().startsWith("content-length:")) {
                contentLength = header.mid(header.indexOf(':') + 1).trimmed().toInt();
            }
        }
        if (input.size() - headerEnd - 4 < contentLength) {
            return;
        }
        socket->setProperty("handled", true);
        const bool typesRequest = input.startsWith("GET /api/v2/translation/types ");
        if (typesRequest || input.startsWith("GET /api/v2/chat/models ")) {
            if (!typesRequest) {
                ++modelRequests;
                if (holdModels)
                    return;
            }
            const bool rejected = !typesRequest && rejectModels;
            const QByteArray body =
                typesRequest ? QByteArrayLiteral("{\"code\":0,\"data\":[{\"type\":0}]}")
                : rejected
                    ? QByteArrayLiteral("{\"detail\":\"unavailable\"}")
                    : QByteArrayLiteral(
                          "{\"code\":0,\"data\":[{\"model\":\"model-a\",\"name\":\"Model A\","
                          "\"supports_vision\":false,\"translation_mode\":\"default\"},"
                          "{\"model\":\"qwen\",\"name\":\"Qwen\",\"supports_vision\":false,"
                          "\"translation_mode\":\"qwen-mt\"}]}");
            const QByteArray status =
                rejected ? QByteArrayLiteral("503 Unavailable") : QByteArrayLiteral("200 OK");
            socket->write(
                QByteArrayLiteral("HTTP/1.1 ") + status +
                QByteArrayLiteral("\r\nContent-Type: application/json\r\nContent-Length: ") +
                QByteArray::number(body.size()) +
                QByteArrayLiteral("\r\nConnection: close\r\n\r\n") + body);
            socket->disconnectFromHost();
            return;
        }
        const QJsonObject body = QJsonDocument::fromJson(input.mid(headerEnd + 4)).object();
        require(!body.isEmpty(), "translation request should contain a JSON object");
        const QJsonArray messages = body.value(QStringLiteral("messages")).toArray();
        streams.push_back(
            {socket, body, messages.last().toObject().value(QStringLiteral("content")).toString()});
        if (!holdStreamHeaders)
            startStream(streams.size() - 1);
    }

    QTcpServer server;
    int orderedStreams = 0;
};

class ParagraphFixture final : public ScreenshotOcrRecognitionPort {
  public:
    RequestToken requests = 0;
    RequestToken recognize(ScreenshotOcrRequest, QObject*, Completion) override {
        return 0;
    }
    RequestToken groupParagraphs(ScreenshotOcrParagraphRequest request, QObject* receiver,
                                 ParagraphCompletion completion) override {
        QVector<int> group;
        for (int i = static_cast<int>(request.quads.size()) - 1; i >= 0; --i)
            group.push_back(i);
        QTimer::singleShot(0, receiver, [completion = std::move(completion), group] {
            completion({{group}, {}});
        });
        return ++requests;
    }
    void cancel(RequestToken) override {}
    bool reprioritize(RequestToken, ScreenshotOcrRequestPriority) override {
        return true;
    }
};

struct SessionProbe {
    ParagraphFixture paragraphFixture;
    std::shared_ptr<ScreenshotOcrPresentation> source =
        std::make_shared<ScreenshotOcrPresentation>();
    std::shared_ptr<ScreenshotOcrPresentation> displayed;
    std::unique_ptr<ScreenshotRecognitionSessionController> controller;
    QStringList errors;
    QString primaryTarget;
    QString translationService;
    QVector<SnowShotChatModel> translationServices;
    int textUpdates = 0;
    int placementUpdates = 0;
    int backgrounds = 0;
    bool streaming = false;
    bool overlayState = false;
    std::function<std::optional<ScreenshotRecognitionImageSnapshot>()> copySnapshot;

    ~SessionProbe() {
        controller.reset();
    }

    SessionProbe(SnowShotApiClient* api, int boxes, QString key = QStringLiteral("image"),
                 bool formatted = false, ScreenshotOcrRecognitionPort* ocr = nullptr,
                 QWidget* settingsOwner = nullptr,
                 ScreenshotRecognitionWindow* recognitionWindow = nullptr,
                 const QStringList& sourceTexts = {}) {
        ScreenshotRecognitionSessionActions actions;
        actions.translationCopySnapshot = [this] {
            return copySnapshot ? copySnapshot() : std::nullopt;
        };
        if (recognitionWindow != nullptr) {
            actions.ensureContent = [recognitionWindow]() { return recognitionWindow; };
        }
        actions.setTextTargetLanguage = [this](const QString& language) {
            primaryTarget = language;
        };
        actions.setTextTranslationServices = [this](const QVector<SnowShotChatModel>& models,
                                                    const QString& selection, bool) {
            translationServices = models;
            translationService = selection;
        };
        actions.translationSettingsOwner = [settingsOwner]() { return settingsOwner; };
        actions.applyOcrPresentation = [this, recognitionWindow](auto presentation) {
            displayed = std::move(presentation);
            if (recognitionWindow != nullptr) {
                recognitionWindow->setOcrPresentation(displayed);
            }
        };
        actions.applyOcrBackground = [this](auto) { ++backgrounds; };
        if (ocr != nullptr) {
            actions.applyOcrBackgroundImage = [](auto, QImage, QRectF) {};
        }
        actions.updateOcrLines =
            [this, recognitionWindow](const ScreenshotOcrPresentation& presentation,
                                      const QVector<int>& indices, ScreenshotOcrLineChange change) {
                require(&presentation == displayed.get() && displayed != source,
                        "updates belong to the displayed overlay only");
                (change == ScreenshotOcrLineChange::Text ? textUpdates : placementUpdates) +=
                    static_cast<int>(indices.size());
                if (recognitionWindow)
                    recognitionWindow->refreshOcrLines(indices);
            };
        actions.showStatus = [this](const QString& text, bool error) {
            if (error) {
                errors.push_back(text);
            }
        };
        actions.setRecognitionTextState = [this](const ScreenshotRecognitionTextState& text) {
            streaming = text.streaming;
            overlayState = text.mode == ScreenshotRecognitionTextState::Mode::OverlayTranslation;
            if (overlayState) {
                require(!text.canUndo && !text.canRedo && !text.canReset,
                        "overlay translation has no editing history");
            }
        };
        controller = std::make_unique<ScreenshotRecognitionSessionController>(
            ocr ? ocr : &paragraphFixture, nullptr, api, std::move(actions));
        const int imageHeight = std::max(240, boxes * 25);
        source->selection = QRect(0, 0, 160, imageHeight);
        for (int index = 0; index < boxes; ++index) {
            const qreal top = index * 25.0;
            source->lines.push_back(
                {sourceTexts.value(index, QStringLiteral("source %1").arg(index)), 0.95,
                 QPolygonF{QPointF(0, top), QPointF(150, top), QPointF(150, top + 20),
                           QPointF(0, top + 20)}});
        }
        source->prepareForRendering();
        ScreenshotRecognitionTarget target;
        target.key = key;
        target.image = QImage(160, imageHeight, QImage::Format_ARGB32_Premultiplied);
        target.image.fill(Qt::white);
        target.canvasRect = source->selection;
        if (formatted) {
            target.formattedTextDocument =
                std::make_shared<QTextDocument>(QStringLiteral("formatted source"));
        }
        controller->setTarget(std::move(target));
        ScreenshotOcrRecognitionResult text;
        text.presentation = source;
        ScreenshotRecognitionResults results;
        results.key = key;
        results.text = std::move(text);
        controller->seedRecognitionResults(std::move(results));
        controller->activate(ScreenshotRecognitionSessionController::Mode::Text);
    }
};

void translationImageCopyHonorsSelectionAndSnapshots() {
    const snow_shot::storage::ScreenshotTranslationSettings settings;
    const bool previousCopy = settings.copyTranslationResultsAsImage();
    const auto restore = qScopeGuard(
        [&] { static_cast<void>(settings.setCopyTranslationResultsAsImage(previousCopy)); });
    for (const bool overlay : {true, false}) {
        configureTranslation(overlay);
        TranslationServer server;
        SnowShotApiClient api(server.url());
        ScreenshotRecognitionWindow window({});
        SessionProbe session(&api, 1, QStringLiteral("image-copy"), false, nullptr, nullptr,
                             &window);
        window.resize(240, 90);
        window.show();
        session.copySnapshot = [&] {
            QImage background(160, 240, QImage::Format_ARGB32_Premultiplied);
            background.fill(Qt::white);
            return window.imageSnapshot(background, session.source->selection, {}, {}, true);
        };
        session.controller->beginTextTranslation();
        server.waitForStreams(1);
        const QString result = QString::fromUtf8("Translated text \xE4\xB8\xAD\xE6\x96\x87\n") +
                               QStringLiteral("Another translated paragraph\n").repeated(40);
        server.delta(0, result);
        waitUntil([&] { return session.controller->textDraft() == result; },
                  "stream image-copy result");
        require(session.controller->recognitionClipboardMimeData()->text() == result,
                "disabled image copying preserves translation text");
        const qsizetype requests = server.streams.size();
        require(settings.setCopyTranslationResultsAsImage(true),
                "enable translation image copying");
        auto* editor = window.findChild<QTextEdit*>();
        int scroll = 0;
        int revision = 0;
        if (!overlay) {
            require(editor != nullptr, "text translation owns an editor");
            editor->verticalScrollBar()->setValue(editor->verticalScrollBar()->maximum());
            scroll = editor->verticalScrollBar()->value();
            revision = editor->document()->revision();
        }
        const QImage image = translation_tests::prepareClipboardImage(*session.controller);
        require(!image.isNull() && (overlay ? image.size() == QSize(160, 240)
                                            : image.height() > editor->viewport()->height()),
                "image export covers the full source image or complete scrolled document");
        QApplication::clipboard()->setText(QStringLiteral("before translation copy"));
        require(window.copyVisibleContentToClipboard(), "start recognition-window image copy");
        waitUntil([] { return QApplication::clipboard()->mimeData()->hasImage(); },
                  "recognition-window copying shares the translation image policy");
        if (overlay) {
            session.displayed->beginTextSelection(ScreenshotOcrTextPosition{0, 0});
            session.displayed->updateTextSelection(ScreenshotOcrTextPosition{0, 10});
            session.displayed->finishTextSelection();
        } else {
            require(editor->document()->revision() == revision &&
                        editor->verticalScrollBar()->value() == scroll &&
                        editor->toPlainText() == result,
                    "full-document rendering preserves live content, revision and scroll");
            auto cursor = editor->textCursor();
            cursor.setPosition(0);
            cursor.setPosition(10, QTextCursor::KeepAnchor);
            editor->setTextCursor(cursor);
        }
        auto mime = session.controller->recognitionClipboardMimeData();
        require(mime && !mime->hasImage() && mime->text() == QStringLiteral("Translated"),
                "selected translation text takes precedence over image copying");
        if (overlay) {
            session.displayed->clearTextSelection();
            session.displayed->selectAll();
            mime = session.controller->recognitionClipboardMimeData();
            require(mime && mime->hasText() && !mime->hasImage(), "OCR box selection copies text");
            session.displayed->clearTextSelection();
            session.copySnapshot = {};
            QApplication::clipboard()->setText(QStringLiteral("keep clipboard"));
            require(!window.copyVisibleContentToClipboard() &&
                        QApplication::clipboard()->text() == QStringLiteral("keep clipboard"),
                    "a missing snapshot rejects the copy without changing the clipboard");
            session.copySnapshot = [] { return ScreenshotRecognitionImageSnapshot{}; };
            const auto errors = session.errors.size();
            std::optional<bool> published;
            require(
                session.controller->copyToClipboard(ScreenshotRecognitionCopy::Result, nullptr,
                                                    [&](bool success) { published = success; }) &&
                    !published.has_value(),
                "submit a snapshot whose worker render will fail");
            waitUntil([&] { return published.has_value(); }, "finish the failed image copy");
            require(!*published && session.errors.size() == errors + 1 &&
                        QApplication::clipboard()->text() == QStringLiteral("keep clipboard"),
                    "a failed render reports one error and preserves the clipboard");
        }
        require(session.streaming && server.streams.size() == requests,
                "image copy and preference changes leave the streaming job intact");
        server.finish(0);
        waitUntil([&] { return !session.streaming; }, "finish image-copy translation");
        require(settings.setCopyTranslationResultsAsImage(false), "restore image-copy preference");
    }
}

void copyWhilePlacementIsPending() {
    const snow_shot::storage::ScreenshotTranslationSettings settings;
    const bool previousCopy = settings.copyTranslationResultsAsImage();
    const auto restore = qScopeGuard(
        [&] { static_cast<void>(settings.setCopyTranslationResultsAsImage(previousCopy)); });
    configureTranslation();
    require(settings.setCopyTranslationResultsAsImage(true), "enable translation image copies");
    TranslationServer server;
    SnowShotApiClient api(server.url());
    ScreenshotRecognitionWindow window({});
    SessionProbe session(&api, 1, QStringLiteral("pending-copy"), false, nullptr, nullptr, &window);
    window.resize(160, 240);
    window.show();
    QImage filtered(session.source->selection.size(), QImage::Format_RGB32);
    filtered.fill(Qt::white);
    session.copySnapshot = [&] {
        return session.controller->translationImageSnapshot(filtered, filtered.rect());
    };
    session.controller->beginTextTranslation();
    server.waitForStreams(1);
    waitUntil([&] { return session.displayed && session.displayed->translationSpace; },
              "finish the initial placement analysis");
    const QSignalBlocker timerBlocked(translationUpdateTimer(*session.controller));
    const auto text =
        QStringLiteral("This translated label will need a much larger area than the original one.");
    server.delta(0, text);
    waitUntil([&] { return session.controller->textDraft() == text; }, "queue translated text");
    auto& exports = ScreenshotExportCoordinator::shared();
    const auto gate = std::make_shared<QSemaphore>();
    const auto blocker = exports.submit(
        &window, ScreenshotExportCoordinator::Priority::Foreground,
        [gate](const auto&) {
            gate->acquire();
            return ScreenshotExportTaskResult{};
        },
        [](auto) {}, std::numeric_limits<qint64>::max());
    require(blocker.isValid(), "hold render admission until after the UI has updated");
    const int pending = exports.pendingJobCount();
    const auto startCopy = [&](auto ready) {
        return session.controller->prepareClipboardCopy(
            ScreenshotRecognitionCopy::Result, nullptr,
            ScreenshotClipboardService::reservePublication(QApplication::clipboard()),
            std::move(ready));
    };
    require(startCopy([](auto, const QString&) {
                require(false, "a superseded preparation must never deliver a result");
            }),
            "accept the first queued image copy");
    QImage copied;
    require(startCopy([&](auto mime, const QString& error) {
                require(error.isEmpty() && mime && mime->hasImage(), "render the queued image");
                copied = qvariant_cast<QImage>(mime->imageData());
            }),
            "accept a replacement image copy");
    require(copied.isNull() && exports.pendingJobCount() == pending + 1,
            "only the current copy remains queued behind the blocker");
    require(session.displayed->lines.first().text == text && session.placementUpdates == 0 &&
                session.displayed->lines.first().translationRect.isEmpty(),
            "copy flushes text without mutating the displayed placement");
    const auto visible = session.copySnapshot();
    waitUntil([&] { return session.placementUpdates > 0; }, "publish the new placement");
    require(visible && copied.isNull(), "placement can finish while copying is queued");
    filtered.fill(Qt::red);
    gate->release();
    waitUntil([&] { return !copied.isNull(); }, "deliver the queued image");
    require(renderScreenshotRecognitionImage(*visible) != copied,
            "ordinary image snapshots preserve the placement visible at capture time");
    filtered.fill(Qt::white);
    require(translation_tests::prepareClipboardImage(*session.controller) == copied,
            "the copy fits pending text and retains the background captured at request time");
    server.finish(0);
    waitUntil([&] { return !session.streaming; }, "finish pending-copy translation");
}

void themeChangesRefitFallbackInk() {
    auto& themes = adqt::theme::ThemeManager::instance();
    const auto saved = themes.config();
    const auto restore = qScopeGuard([&] { themes.setConfig(saved); });
    themes.setColorScheme(adqt::theme::ThemeScheme::Light);
    configureTranslation();
    TranslationServer server;
    SnowShotApiClient api(server.url());
    ScreenshotRecognitionWindow window({});
    SessionProbe session(&api, 1, QStringLiteral("theme"), false, nullptr, nullptr, &window);
    window.resize(160, 240);
    window.show();
    session.controller->beginTextTranslation();
    server.waitForStreams(1);
    server.delta(0,
                 QStringLiteral(
                     "This translated label will need a much larger area than the original one."));
    server.finish(0);
    waitUntil([&] { return !session.streaming && session.placementUpdates > 0; },
              "fit dark fallback ink on the white page");
    const auto space = session.displayed->translationSpace;
    const auto extended = session.displayed->lines.first().translationRect;
    require(!extended.isEmpty() && !session.displayed->lines.first().sourceTextColor.isValid(),
            "the fixture borrows space using the theme text color");
    themes.setColorScheme(adqt::theme::ThemeScheme::Dark);
    require(session.displayed->lines.first().translationRect.isEmpty(),
            "light fallback ink immediately leaves the white extension");
    require(QThreadPool::globalInstance()->waitForDone(5000), "finish the dark theme placement");
    QCoreApplication::processEvents();
    require(session.displayed->lines.first().translationRect.isEmpty(),
            "the worker cannot restore unreadable placement");
    themes.setColorScheme(adqt::theme::ThemeScheme::Light);
    waitUntil([&] { return session.displayed->lines.first().translationRect == extended; },
              "readable fallback ink restores the original extension");
    require(session.displayed->translationSpace == space && server.streams.size() == 1,
            "theme changes reuse the image analysis and translated text");
}

void customModelPageAndScreenshotParity(bool originalImage) {
    TranslationServer server;
    server.holdModels = true;
    snow_shot::CustomAiModelConfiguration model{
        QStringLiteral("44444444-4444-4444-8444-444444444444"),
        QStringLiteral("Shared custom translator"),
        server.url() + QStringLiteral("/v1"),
        {},
        QStringLiteral("provider-model"),
        true};
    const snow_shot::storage::ApiConfigurationSettings apiSettings;
    const auto previousModels = apiSettings.customModels();
    require(apiSettings.setCustomModels({model}), "configure cross-view custom model");
    configureTranslation(originalImage, model.selectionId());
    SnowShotApiClient api(server.url());
    ScreenshotRecognitionWindow window({});
    SessionProbe screenshot(&api, 1, QStringLiteral("image"), false, nullptr, nullptr, &window);
    snow_shot::presentation::TranslationPageController page(
        api, snow_shot::storage::ApplicationStorage::instance().configuration(), QLocale::English,
        nullptr, 0);
    page.activate();
    page.setSourceText(QStringLiteral("source 0"));
    screenshot.controller->beginTextTranslation();
    server.waitForStreams(2);
    require(server.streams[0].body == server.streams[1].body &&
                server.streams[0].body.value(QStringLiteral("model")) == model.model,
            "page and screenshot use identical custom-provider payloads during held discovery");
    for (int index = 0; index < 2; ++index)
        server.delta(index, QStringLiteral("translated"));
    waitUntil(
        [&] {
            return page.resultText() == QStringLiteral("translated") &&
                   screenshot.controller->textDraft() == QStringLiteral("translated");
        },
        "both views display streamed custom translation");
    require(screenshot.controller->sourceTextDraft() == QStringLiteral("source 0"),
            "streamed translation output must not replace the OCR source draft");
    model.name = QStringLiteral("Renamed translator");
    model.supportsVision = false;
    require(apiSettings.setCustomModels({model}), "edit custom model display metadata");
    require(page.translating() && screenshot.streaming,
            "metadata edits leave both translation views running");
    for (int index = 0; index < 2; ++index)
        server.finish(index);
    waitUntil([&] { return !page.translating() && !screenshot.streaming; },
              "both views complete custom translation");
    model.model = QStringLiteral("updated-provider-model");
    require(apiSettings.setCustomModels({model}), "edit shared custom connection");
    QCoreApplication::processEvents();
    require(page.resultText().isEmpty() && !page.errorText().isEmpty() &&
                (originalImage ? screenshot.displayed->lines[0].text == QStringLiteral("source 0")
                               : screenshot.controller->textDraft().isEmpty()) &&
                !screenshot.errors.isEmpty() && !screenshot.streaming && server.streams.size() == 2,
            "connection edits clear both completed views without automatic submission");
    page.retry();
    screenshot.controller->endTextTranslation();
    screenshot.controller->beginTextTranslation();
    server.waitForStreams(4);
    require(server.streams[2].body == server.streams[3].body &&
                server.streams[2].body.value(QStringLiteral("model")) == model.model,
            "explicit retries in both views use the updated custom connection");

    if (originalImage)
        screenshot.controller->toggleTextEditing();
    const QPointer<QTextEdit> editor =
        window.findChild<QTextEdit*>(QStringLiteral("screenshotOcrEditor"));
    const QPointer<QWidget> spinner =
        window.findChild<QWidget*>(QStringLiteral("screenshotOcrTranslationSpin"));
    require(screenshot.controller->editing() && screenshot.streaming && editor &&
                editor->isReadOnly() && spinner && !spinner->isHidden(),
            "the translation editor is read-only and shows progress during the retry");
    model.model = QStringLiteral("replacement-provider-model");
    require(apiSettings.setCustomModels({model}), "edit the active streaming connection");
    waitUntil([&] { return !screenshot.streaming; }, "the connection change cancels translation");
    require(screenshot.controller->translating() && screenshot.controller->editing() && editor &&
                !editor->isReadOnly() && spinner && spinner->isHidden() &&
                server.streams.size() == 4,
            "invalidating the job clears progress and unlocks the open translation editor");
    require(apiSettings.setCustomModels(previousModels), "restore cross-view custom models");
}

void imageCopyReusesOnlyTheMatchingBackground(bool groupedBeforeCopy) {
    configureTranslation();
    const snow_shot::storage::ScreenshotTranslationSettings settings;
    const auto restore = qScopeGuard([&] { settings.setCopyTranslationResultsAsImage(false); });
    require(settings.setLayoutProcessing(QStringLiteral("smart_merge")) &&
                settings.setCopyTranslationResultsAsImage(true),
            "copy a merged translation as an image");
    TranslationServer server;
    SnowShotApiClient api(server.url());
    SessionProbe session(&api, 2);
    session.controller->beginTextTranslation();
    require(session.paragraphFixture.requests == 1 && session.displayed == session.source,
            "the source rows are still displayed while grouping is queued");
    if (groupedBeforeCopy) {
        server.waitForStreams(1);
        require(session.displayed != session.source && session.displayed->lines.size() == 1,
                "the translated paragraph layout is visible before copying");
    }

    // Mark a gap between the source rows that belongs inside the merged paragraph.
    QImage preview(session.source->selection.size(), QImage::Format_ARGB32_Premultiplied);
    preview.fill(Qt::white);
    const QPoint gap(135, 22);
    preview.setPixelColor(gap, Qt::magenta);
    const auto publication =
        ScreenshotClipboardService::reservePublication(QApplication::clipboard());
    session.controller->detachForCopy(ScreenshotRecognitionCopy::Result, true, publication,
                                      std::move(preview), session.source->selection);
    QImage copied;
    session.controller->prepareBackgroundCopy([&](auto mime, const QString& error) {
        require(mime && mime->hasImage() && error.isEmpty(), "copy the translated image");
        copied = qvariant_cast<QImage>(mime->imageData());
    });
    server.waitForStreams(1);
    server.delta(0, QStringLiteral("Merged"));
    server.finish(0);
    waitUntil([&] { return !copied.isNull(); }, "render the merged paragraph");
    require(copied.size() == session.source->selection.size() &&
                (copied.pixelColor(gap) == Qt::magenta) == groupedBeforeCopy,
            "reuse the preview filter only when it belongs to the merged layout");
}

void smartLayoutStreamsParagraphsAndSwitchesModes() {
    configureTranslation();
    const snow_shot::storage::ScreenshotTranslationSettings settings;
    require(settings.setLayoutProcessing(QStringLiteral("smart_merge")), "enable Smart Merge");
    TranslationServer server;
    SnowShotApiClient api(server.url());
    SessionProbe session(&api, 3);
    session.controller->beginTextTranslation();
    server.waitForStreams(1);
    require(server.streams[0].text == QStringLiteral("source 0 source 1 source 2") &&
                session.displayed->lines.size() == 1 && session.displayed->lines[0].paragraph &&
                session.displayed->lines[0].sourceLineQuads.size() == 3 &&
                session.source->lines.size() == 3 &&
                session.source->lines[0].text == QStringLiteral("source 0"),
            "Smart Merge sends one paragraph with combined geometry and preserves original OCR");
    const auto paragraphQuad = session.displayed->lines[0].quad;
    const auto sourceQuads = session.displayed->lines[0].sourceLineQuads;
    require(session.displayed->lines[0].smartMergeTranslation &&
                session.displayed->lines[0].fontSizeCapRatio &&
                session.displayed->lines[0].sourceTextMetrics &&
                session.displayed->lines[0].sourceTextMetrics->inkThicknessEm > 0 &&
                !session.source->lines[0].smartMergeTranslation,
            "the Smart Merge overlay retains the rendered OCR metrics for streaming");
    server.delta(0, QStringLiteral("partial paragraph"));
    waitUntil([&]() { return session.textUpdates == 1; },
              "merged paragraph streams into its block");
    require(session.displayed->lines[0].smartMergeTranslation &&
                session.displayed->lines[0].quad == paragraphQuad &&
                session.displayed->lines[0].sourceLineQuads == sourceQuads,
            "streaming updates preserve original paragraph and source row geometry");
    require(settings.setLayoutProcessing(QStringLiteral("original")),
            "switch layout while streaming");
    server.waitForStreams(4);
    waitUntil([&]() { return server.disconnected(0); },
              "layout change cancels stale paragraph request");
    require(session.displayed->lines.size() == 3 &&
                !session.displayed->lines[0].smartMergeTranslation &&
                session.displayed->lines[0].fontSizeCapRatio &&
                session.displayed->lines[0].text == QStringLiteral("source 0") &&
                server.streams[1].text == QStringLiteral("source 0") &&
                server.streams[3].text == QStringLiteral("source 2"),
            "Original restores OCR unit boundaries and discards old partial text");
    for (int i = 1; i < 4; ++i) {
        server.delta(i, QStringLiteral("translated %1").arg(i));
        server.finish(i);
    }
    waitUntil([&]() { return !session.streaming; }, "original units finish");
    require(settings.setLayoutProcessing(QStringLiteral("smart_merge")),
            "rebuild completed original cache as paragraphs");
    server.waitForStreams(5);
    require(server.streams[4].text == QStringLiteral("source 0 source 1 source 2"),
            "switching back merges source OCR rather than cached translated text");
    server.fail(4);
    waitUntil([&]() { return !session.streaming; }, "merged request fails");
    session.controller->endTextTranslation();
    session.controller->beginTextTranslation();
    server.waitForStreams(6);
    require(server.streams[5].text == QStringLiteral("source 0 source 1 source 2"),
            "retry reuses immutable paragraph source");
    server.delta(5, QStringLiteral("finished paragraph"));
    server.finish(5);
    waitUntil([&]() { return !session.streaming; }, "merged retry finishes");
    require(session.displayed->lines[0].text == QStringLiteral("finished paragraph") &&
                session.source->lines[2].text == QStringLiteral("source 2"),
            "merged output and original remain independent");
    require(session.displayed->lines[0].smartMergeTranslation &&
                session.displayed->lines[0].quad == paragraphQuad &&
                session.displayed->lines[0].sourceLineQuads == sourceQuads,
            "layout changes and retries must recover the same paragraph fit geometry");
}

void smartLayoutTranslatesVerticalColumnsInReadingOrder() {
    configureTranslation();
    const snow_shot::storage::ScreenshotTranslationSettings settings;
    require(settings.setLayoutProcessing(QStringLiteral("smart_merge")), "enable Smart Merge");
    TranslationServer server;
    SnowShotApiClient api(server.url());
    SessionProbe session(&api, 3);
    const QVector<QRectF> boxes{{20, 0, 14, 110}, {43, 68, 14, 48}, {42, 12, 14, 48}};
    for (int i = 0; i < boxes.size(); ++i) {
        auto& line = session.source->lines[i];
        const auto& bounds = boxes[i];
        line.quad = {bounds.topLeft(), bounds.topRight(), bounds.bottomRight(),
                     bounds.bottomLeft()};
        line.direction = ScreenshotOcrTextDirection::Vertical;
    }
    session.source->prepareForRendering();

    session.controller->beginTextTranslation();
    server.waitForStreams(1);
    require(server.streams[0].text == QStringLiteral("source 2 source 1 source 0") &&
                session.displayed->lines.size() == 1 &&
                session.displayed->lines[0].direction == ScreenshotOcrTextDirection::Vertical &&
                session.displayed->lines[0].sourceLineIndices == QVector<int>{2, 1, 0},
            "Smart Merge sends the full right column before the left column");
    server.delta(0, QStringLiteral("translated vertical paragraph"));
    server.finish(0);
    waitUntil([&] { return !session.streaming; }, "vertical translation finishes");
    require(session.displayed->lines[0].text == QStringLiteral("translated vertical paragraph"),
            "the translated text streams back into the vertical paragraph");
}

void sourceSelectionSurvivesOriginalImageTranslation() {
    configureTranslation();
    TranslationServer server;
    SnowShotApiClient api(server.url());
    ScreenshotRecognitionWindow window({});
    SessionProbe session(&api, 3, QStringLiteral("selection-refresh"), false, nullptr, nullptr,
                         &window);
    for (const int line : {0, 2}) {
        session.source->beginLineBoxSelection(QPointF(-1, line * 25 - 1));
        session.source->updateLineBoxSelection(QRectF(-1, line * 25 - 1, 152, 22));
        session.source->finishLineBoxSelection();
    }
    session.source->beginLineBoxSelection(QPointF(-1, -1));
    session.source->updateLineBoxSelection(QRectF(-1, -1, 152, 47));
    require(
        session.source->lineSelectionPreview(0) == ScreenshotOcrLineSelectionPreview::Deselect &&
            session.source->lineSelectionPreview(1) == ScreenshotOcrLineSelectionPreview::Select,
        "source refresh fixture has a committed sparse selection and an uncommitted preview");
    session.controller->beginTextTranslation();
    require(session.displayed != session.source &&
                session.displayed->selectedText() == QStringLiteral("source 0\nsource 2") &&
                !session.source->lineBoxSelectionActive() &&
                !session.displayed->lineBoxSelectionActive() &&
                !session.displayed->textSelectionActive(),
            "compatible source-to-overlay replacement transfers committed sparse selection only");
    server.waitForStreams(3);
    server.delta(0, QStringLiteral("first translated block"));
    server.delta(2, QStringLiteral("third translated block"));
    waitUntil([&] { return session.textUpdates == 2; }, "selected overlay blocks receive deltas");
    require(session.controller->recognitionClipboardMimeData()->text() ==
                    QStringLiteral("first translated block\nthird translated block") &&
                session.source->selectedText() == QStringLiteral("source 0\nsource 2"),
            "transferred full-line selections grow with translated text independently of source");
    server.delta(1, QStringLiteral("middle translated block"));
    for (int line = 0; line < 3; ++line) {
        server.finish(line);
    }
    waitUntil([&] { return !session.streaming; }, "selected original-image translation finishes");

    const auto freshPresentation = [&] {
        auto presentation = std::make_shared<ScreenshotOcrPresentation>();
        presentation->selection = session.displayed->selection;
        presentation->lines = session.displayed->lines;
        presentation->prepareForRendering();
        return presentation;
    };
    auto canonicalSource = freshPresentation();
    canonicalSource->lines[0].sourceLineQuads = {canonicalSource->lines[0].quad};
    canonicalSource->copyCommittedSelectionFrom(*session.displayed);
    window.setOcrPresentation(canonicalSource);
    auto closedReplacement = std::make_shared<ScreenshotOcrPresentation>();
    closedReplacement->selection = canonicalSource->selection;
    closedReplacement->lines = canonicalSource->lines;
    for (auto& line : closedReplacement->lines) {
        line.quad.push_back(line.quad.constFirst());
        for (auto& sourceQuad : line.sourceLineQuads) {
            sourceQuad.push_back(sourceQuad.constFirst());
        }
    }
    window.setOcrPresentation(closedReplacement);
    require(closedReplacement->selectedText() == session.displayed->selectedText() &&
                closedReplacement->lines[0].quad.size() == 4 &&
                closedReplacement->lines[0].sourceLineQuads[0].size() == 4,
            "fresh closed quads are prepared before compatible refresh selection is compared");
    auto callerSelected = freshPresentation();
    callerSelected->beginTextSelection(ScreenshotOcrTextPosition{1, 0});
    callerSelected->updateTextSelection(
        ScreenshotOcrTextPosition{1, static_cast<int>(callerSelected->lines[1].text.size())});
    callerSelected->finishTextSelection();
    callerSelected->beginLineBoxSelection(QPointF(-1, -1));
    callerSelected->updateLineBoxSelection(QRectF(-1, -1, 152, 47));
    require(callerSelected->lineBoxSelectionActive() && callerSelected->hasTextSelection(),
            "incoming refresh fixture has committed selection and an active box preview");
    window.setOcrPresentation(callerSelected);
    require(callerSelected->selectedText() == QStringLiteral("middle translated block") &&
                !callerSelected->lineBoxSelectionActive() && !window.lineBoxSelectionActive() &&
                QWidget::mouseGrabber() != &window,
            "incoming committed selection takes precedence while its box preview loses ownership");

    callerSelected->beginTextSelection(ScreenshotOcrTextPosition{1, 0});
    callerSelected->updateTextSelection(ScreenshotOcrTextPosition{1, 6});
    auto characterReplacement = freshPresentation();
    window.setOcrPresentation(characterReplacement);
    require(!callerSelected->textSelectionActive() &&
                !characterReplacement->textSelectionActive() &&
                characterReplacement->selectedText() == QStringLiteral("middle"),
            "a compatible replacement commits the outgoing character range without its drag");
    window.setOcrPresentation(callerSelected);
    require(!callerSelected->textSelectionActive() &&
                callerSelected->selectedText() == QStringLiteral("middle"),
            "reinstalling a retired source presentation cannot resume its character gesture");
    auto incomingCharacterSelection = freshPresentation();
    incomingCharacterSelection->beginTextSelection(ScreenshotOcrTextPosition{0, 0});
    incomingCharacterSelection->updateTextSelection(ScreenshotOcrTextPosition{0, 5});
    window.setOcrPresentation(incomingCharacterSelection);
    require(!incomingCharacterSelection->textSelectionActive() &&
                incomingCharacterSelection->selectedText() == QStringLiteral("first") &&
                QWidget::mouseGrabber() != &window,
            "installing an incoming active character selection preserves only its committed range");
    incomingCharacterSelection->beginTextSelection(ScreenshotOcrTextPosition{0, 0});
    incomingCharacterSelection->updateTextSelection(ScreenshotOcrTextPosition{0, 5});
    window.setOcrPresentation(incomingCharacterSelection);
    require(!incomingCharacterSelection->textSelectionActive() &&
                incomingCharacterSelection->selectedText() == QStringLiteral("first"),
            "reinstalling the same model also ends character selection ownership");

    const auto incompatibleReplacement = [&](const auto& change) {
        window.setOcrPresentation(session.displayed);
        auto replacement = freshPresentation();
        change(*replacement);
        replacement->prepareForRendering();
        window.setOcrPresentation(replacement);
        require(!replacement->hasTextSelection(),
                "incompatible OCR replacements do not inherit committed selection");
    };
    incompatibleReplacement([](auto& value) { value.selection.translate(1, 0); });
    incompatibleReplacement([](auto& value) { value.lines[0].text.append(QLatin1Char('!')); });
    incompatibleReplacement([](auto& value) { value.lines[0].quad.translate(1, 0); });
    incompatibleReplacement(
        [](auto& value) { value.lines[0].sourceLineQuads.push_back(value.lines[0].quad); });
    incompatibleReplacement(
        [](auto& value) { value.lines[0].direction = ScreenshotOcrTextDirection::Vertical; });
    incompatibleReplacement([](auto& value) { value.lines[0].paragraph = true; });

    window.setOcrPresentation(session.displayed);
    auto hiddenReplacement = freshPresentation();
    window.setOcrPresentation(hiddenReplacement,
                              ScreenshotOcrTextLayer::RenderingMode::SelectionOnly);
    require(!hiddenReplacement->hasTextSelection(),
            "rendering-mode changes do not inherit visible OCR selection");
    window.setOcrPresentation(session.displayed,
                              ScreenshotOcrTextLayer::RenderingMode::SelectionOnly);
    auto visibleReplacement = freshPresentation();
    window.setOcrPresentation(visibleReplacement);
    require(!visibleReplacement->hasTextSelection(),
            "returning from SelectionOnly does not inherit its selection");
    auto clearedSource = freshPresentation();
    window.setOcrPresentation(clearedSource);
    clearedSource->beginTextSelection(ScreenshotOcrTextPosition{0, 0});
    clearedSource->updateTextSelection(ScreenshotOcrTextPosition{0, 5});
    window.clearOcrPresentation();
    require(!clearedSource->textSelectionActive() &&
                clearedSource->selectedText() == QStringLiteral("first"),
            "explicit clearing retires a retained model's character gesture without erasing range");
    auto clearedReplacement = freshPresentation();
    window.setOcrPresentation(clearedReplacement);
    require(!clearedReplacement->hasTextSelection(),
            "explicit content clearing remains a selection-transfer boundary");
    window.setOcrPresentation(clearedSource);
    require(!clearedSource->textSelectionActive() &&
                clearedSource->selectedText() == QStringLiteral("first"),
            "reinstalling an explicitly cleared model cannot revive its retired character gesture");
}

void fontChangesRefitStreamingAndCompletedTranslations() {
    configureTranslation();
    const QFont original = QApplication::font();
    const auto restore = qScopeGuard([&] { QApplication::setFont(original); });
    auto wide = original;
    wide.setStretch(150);
    auto narrow = original;
    narrow.setStretch(65);
    QApplication::setFont(wide);
    TranslationServer server;
    SnowShotApiClient api(server.url());
    SessionProbe session(&api, 1, QStringLiteral("font-change"), false, nullptr, nullptr, nullptr,
                         {QStringLiteral("WWWWWWWWWWWWWWWWWWWW")});
    session.controller->beginTextTranslation();
    server.waitForStreams(1);
    server.delta(0, QStringLiteral("字"));
    waitUntil([&] { return session.textUpdates == 1; }, "receive the translated prefix");
    const auto frozen = session.controller->recognitionResultsSnapshot().translatedText;
    const auto oldSize = renderedFontSize(session.source->lines.first());
    QApplication::setFont(narrow);
    const auto newSize = renderedFontSize(session.source->lines.first());
    const auto& live = session.displayed->lines.first();
    require(newSize > oldSize * 1.2 && std::abs(renderedFontSize(live) - newSize) < 0.01 &&
                live.translationStreaming() && frozen &&
                frozen->lines.first().fontSizeCapRatio != live.fontSizeCapRatio,
            "a font change must remeasure the live OCR source while preserving a frozen snapshot");
    server.finish(0);
    waitUntil([&] { return !session.streaming; }, "complete the same translation request");
    QApplication::setFont(wide);
    require(std::abs(renderedFontSize(session.displayed->lines.first()) - oldSize) < 0.01 &&
                session.displayed->lines.first().text == QStringLiteral("字") &&
                server.streams.size() == 1,
            "a completed overlay must follow the font without translating its text again");
}

void streamedTranslationsUseAvailableHeight() {
    configureTranslation();
    TranslationServer server;
    SnowShotApiClient api(server.url());
    SessionProbe session(&api, 1);
    session.controller->beginTextTranslation();
    server.waitForStreams(1);
    const QString prefix = QStringLiteral("A longer translation with several words ").repeated(2);
    server.delta(0, prefix);
    waitUntil(
        [&] {
            const auto& line = session.displayed->lines.first();
            return line.translationStreaming() && !line.translationRect.isEmpty();
        },
        "the first translation can borrow space below the source");
    require(session.textUpdates == 1 && session.placementUpdates == 1,
            "a placement refresh is independent of text delivery");
    const auto preview = session.displayed->lines.first();
    auto fixed = preview;
    fixed.translationRect = {};
    require(preview.quad == session.source->lines.first().quad &&
                preview.displayQuad().boundingRect().bottom() > 30 &&
                renderedFontSize(preview) > renderedFontSize(fixed),
            "streaming improves readability without changing the source coordinates");
    const auto space = session.displayed->translationSpace;
    const auto frozen = session.controller->recognitionResultsSnapshot();
    server.delta(0, QStringLiteral("and a final word."));
    server.finish(0);
    waitUntil([&] { return !session.streaming; }, "complete the expanded translation");
    require(frozen.translatedText && !frozen.translatedTextComplete &&
                frozen.translatedText->lines.first().text == prefix &&
                frozen.translatedText->lines.first().translationRect == preview.translationRect &&
                session.displayed->translationSpace == space &&
                session.displayed->lines.first().text ==
                    prefix + QStringLiteral("and a final word.") &&
                session.source->lines.first().translationRect.isEmpty(),
            "stream updates reuse the scan and leave captured partial output unchanged");
}

void streamsIndividualBoxesAndKeepsOriginals() {
    configureTranslation();
    TranslationServer server;
    SnowShotApiClient api(server.url());
    SessionProbe session(&api, 6);
    session.controller->beginTextTranslation();
    require(session.streaming && session.overlayState && !session.controller->editing(),
            "overlay mode should be busy during model discovery without entering the editor");
    server.waitForStreams(6);
    require(server.modelRequests == 1, "resolve translation models once per image run");
    for (int index = 0; index < 6; ++index) {
        require(server.streams[index].text == session.source->lines[index].text,
                "each request must carry exactly its source OCR box");
        require(session.displayed->lines[index].fontSizeCapRatio &&
                    !session.source->lines[index].fontSizeCapRatio,
                "each translated box owns an immutable source font cap");
    }
    const int backgrounds = session.backgrounds;
    server.delta(2, QStringLiteral("third"));
    server.delta(0, QStringLiteral("first"));
    waitUntil([&]() { return session.textUpdates == 2; },
              "display interleaved deltas before completion");
    require(session.displayed->lines[2].text == QStringLiteral("third") &&
                session.displayed->lines[1].text == QStringLiteral("source 1") &&
                session.displayed->lines[5].text == QStringLiteral("source 5"),
            "streaming boxes should retain independent display content");
    require(session.displayed->lines[0].translationStreaming() &&
                session.displayed->lines[2].translationStreaming() &&
                !session.displayed->lines[1].translationStreaming(),
            "only blocks that received a delta use the streaming layout");
    const auto snapshot = session.controller->recognitionResultsSnapshot();
    require(snapshot.text.has_value() &&
                snapshot.text->presentation->lines[2].text == QStringLiteral("source 2"),
            "pin snapshots must retain source OCR independently of displayed translation");
    require(snapshot.translatedText != nullptr && !snapshot.translatedTextComplete &&
                session.controller->cachedCompletedTranslationText().isEmpty() &&
                snapshot.translatedText != session.displayed &&
                snapshot.translatedText->lines[2].text == QStringLiteral("third") &&
                snapshot.translatedText->lines[1].text == QStringLiteral("source 1"),
            "a pin snapshot must freeze partial translation and untouched source boxes");
    for (int index = 0; index < 6; ++index) {
        require(!snapshot.translatedText->lines[index].translationStreaming() &&
                    snapshot.translatedText->lines[index].fontSizeCapRatio ==
                        session.displayed->lines[index].fontSizeCapRatio,
                "partial translation snapshots retain every source font cap");
        require(renderedFontSize(snapshot.translatedText->lines[index]) <=
                    renderedFontSize(session.source->lines[index]) + 0.0001,
                "streamed text and its frozen snapshot cannot exceed the original font size");
    }
    session.displayed->beginTextSelection(ScreenshotOcrTextPosition{0, 1});
    session.displayed->updateTextSelection(ScreenshotOcrTextPosition{0, 4});
    session.displayed->finishTextSelection();
    require(session.controller->recognitionClipboardMimeData()->text() == QStringLiteral("irs"),
            "copy should honor the translated text selection");
    session.displayed->beginLineBoxSelection(QPointF(-1, -1));
    session.displayed->updateLineBoxSelection(QRectF(-1, -1, 152, 22));
    session.displayed->finishLineBoxSelection();
    session.displayed->beginLineBoxSelection(QPointF(-1, 49));
    session.displayed->updateLineBoxSelection(QRectF(-1, 49, 152, 22));
    session.displayed->finishLineBoxSelection();
    require(session.controller->recognitionClipboardMimeData()->text() ==
                QStringLiteral("first\nthird"),
            "box selection copies independent translated blocks in OCR reading order");
    session.displayed->beginLineBoxSelection(QPointF(-1, -1));
    session.displayed->updateLineBoxSelection(QRectF(-1, -1, 152, 72));
    require(session.displayed->lineSelectionPreview(0) ==
                    ScreenshotOcrLineSelectionPreview::Deselect &&
                session.displayed->lineSelectionPreview(1) ==
                    ScreenshotOcrLineSelectionPreview::Select &&
                session.displayed->lineSelectionPreview(2) ==
                    ScreenshotOcrLineSelectionPreview::Deselect,
            "streaming translations expose mixed add/remove previews from the press baseline");
    server.delta(2, QStringLiteral(" box"));
    server.finish(2);
    waitUntil([&] { return session.displayed->lines[2].text == QStringLiteral("third box"); },
              "the streamed delta reaches the selected translated box");
    waitUntil([&] { return !session.displayed->lines[2].translationStreaming(); },
              "a finished block returns to final layout while its neighbor is still streaming");
    require(session.displayed->lines[0].translationStreaming() &&
                snapshot.translatedText->lines[2].text == QStringLiteral("third"),
            "later translation deltas must not modify a previously captured pin snapshot");
    require(session.displayed->selectedText() == QStringLiteral("first\nthird box") &&
                session.displayed->lineSelectionPreview(2) ==
                    ScreenshotOcrLineSelectionPreview::Deselect &&
                session.backgrounds == backgrounds,
            "full-block selections grow with streaming without reversing the preview or filtering");
    const auto selectedSnapshot = session.controller->recognitionResultsSnapshot();
    require(!selectedSnapshot.translatedText->hasTextSelection() &&
                !selectedSnapshot.translatedText->lineBoxSelectionActive() &&
                !session.source->hasTextSelection(),
            "pin snapshots and source OCR exclude live selection and preview state");
    session.displayed->cancelLineBoxSelection();
    session.displayed->beginTextSelection(ScreenshotOcrTextPosition{0, 1});
    session.displayed->updateTextSelection(ScreenshotOcrTextPosition{0, 4});
    session.displayed->finishTextSelection();
    require(session.displayed->selectedText() == QStringLiteral("irs") &&
                session.backgrounds == backgrounds,
            "stream updates should preserve unrelated selection and the OCR background");
    server.finish(0);
    for (const int index : {1, 3, 4, 5}) {
        server.delta(index, QStringLiteral("result %1").arg(index));
        server.finish(index);
    }
    waitUntil([&]() { return !session.streaming; }, "finish all box translations");
    session.displayed->clearTextSelection();
    require(session.controller->recognitionClipboardMimeData()->text() ==
                QStringLiteral("first\nresult 1\nthird box\nresult 3\nresult 4\nresult 5"),
            "whole-image copy should preserve source OCR order");
    require(session.controller->originalText().startsWith(QStringLiteral("source 0")) &&
                session.controller->cachedRecognitionResults().text->presentation ==
                    session.source &&
                session.source->lines[0].text == QStringLiteral("source 0"),
            "original and persisted recognition data must remain untouched");
    session.controller->applyTextFormatting(QStringLiteral("single_line"));
    session.controller->setTextDraft(QStringLiteral("overwrite"));
    require(session.displayed->lines[0].text == QStringLiteral("first"),
            "editor commands must not change overlay translation");
    session.controller->endTextTranslation();
    require(session.displayed == session.source, "leaving translation restores source OCR");
    const auto sourceSnapshot = session.controller->recognitionResultsSnapshot();
    require(sourceSnapshot.text->presentation->lines[0].text == QStringLiteral("source 0") &&
                sourceSnapshot.translatedText->lines[0].text == QStringLiteral("first"),
            "leaving translation must retain separate source and translation snapshots");
    session.controller->beginTextTranslation();
    require(!session.streaming && server.streams.size() == 6, "reuse completed image translation");
    session.controller->endTextTranslation();
    session.controller->beginTextEditing();
    require(session.controller->editing() &&
                session.controller->textDraft().contains(QStringLiteral("source 0")),
            "Edit should open source OCR text");
}

void fourBoxesAndOwnerClosure() {
    configureTranslation();
    TranslationServer server;
    SnowShotApiClient api(server.url());
    SessionProbe session(&api, 4);
    session.controller->beginTextTranslation();
    server.waitForStreams(4);
    for (int index = 3; index >= 0; --index) {
        server.delta(index, QStringLiteral("four %1").arg(index));
        server.finish(index);
    }
    waitUntil([&]() { return !session.streaming; }, "all four boxes should complete");
    require(session.controller->textDraft() == QStringLiteral("four 0\nfour 1\nfour 2\nfour 3"),
            "four concurrent results must preserve OCR order after reverse completion");
    SessionProbe closing(&api, kBuiltInTranslationConcurrency + 2);
    closing.controller->beginTextTranslation();
    const int requests = 4 + kBuiltInTranslationConcurrency;
    server.waitForStreams(requests);
    closing.controller.reset();
    for (int index = 4; index < requests; ++index) {
        waitUntil([&]() { return server.disconnected(index); }, "owner destruction closes streams");
    }
    require(server.streams.size() == requests, "owner destruction must discard queued boxes");
}

void partialFailuresRetryOnlyFailedBoxes() {
    configureTranslation();
    TranslationServer server;
    SnowShotApiClient api(server.url());
    SessionProbe session(&api, 4);
    session.controller->beginTextTranslation();
    server.waitForStreams(4);
    server.delta(0, QStringLiteral("partial"));
    server.fail(0);
    waitUntil([&]() { return server.disconnected(0); },
              "terminal SSE error must close its HTTP reply");
    server.fail(1);
    server.finish(2);
    server.delta(3, QStringLiteral("complete"));
    server.finish(3);
    waitUntil([&]() { return !session.streaming; }, "partial failure run should settle");
    require(session.errors.size() == 1, "partial failure should report exactly one error summary");
    require(session.errors.first().contains(QStringLiteral("test failure")) ||
                session.errors.first().contains(QStringLiteral("The model returned no content")),
            "overlay failure summary includes the underlying reason");
    require(session.displayed->lines[0].text == QStringLiteral("partial") &&
                !session.displayed->lines[0].translationStreaming(),
            "a failed box keeps its partial output in the final layout");
    require(session.displayed->lines[1].text == QStringLiteral("source 1"),
            "failure before a delta should keep the second source box");
    require(session.displayed->lines[2].text == QStringLiteral("source 2"),
            "empty completion should keep the third source box");
    session.controller->endTextTranslation();
    session.controller->beginTextTranslation();
    server.waitForStreams(7);
    require(session.displayed->lines[0].text == QStringLiteral("partial") &&
                session.displayed->lines[3].text == QStringLiteral("complete"),
            "retry should retain previous partial and completed output until new deltas");
    for (int index = 4; index < 7; ++index) {
        require(server.streams[index].text == QStringLiteral("source %1").arg(index - 4),
                "retry only failed boxes using source text");
        server.delta(index, QStringLiteral("retry %1").arg(index - 4));
        server.finish(index);
    }
    waitUntil([&]() { return !session.streaming; }, "retry should settle");
    require(session.displayed->lines[0].text == QStringLiteral("retry 0") &&
                session.errors.size() == 1,
            "retry replaces partial text and does not repeat a resolved failure summary");
}

void rateLimitingStopsQueuedBoxesAndRetryPreservesCompletedResults() {
    configureTranslation();
    TranslationServer server;
    server.holdStreamHeaders = true;
    SnowShotApiClient api(server.url());
    constexpr int boxes = kBuiltInTranslationConcurrency + 4;
    constexpr int accepted = kBuiltInTranslationConcurrency + 1;
    SessionProbe session(&api, boxes);
    session.controller->beginTextTranslation();
    server.waitForStreams(kBuiltInTranslationConcurrency);
    server.delta(0, QStringLiteral("completed before limit"));
    server.finish(0);
    server.waitForStreams(accepted);
    bool rateLimitHandled = false;
    QObject completionObserver;
    for (auto* reply : api.findChildren<QNetworkReply*>()) {
        QObject::connect(reply, &QNetworkReply::finished, &completionObserver, [&, reply] {
            if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 429)
                rateLimitHandled = true;
        });
    }
    server.rateLimit(1);
    waitUntil([&] { return rateLimitHandled; }, "client must observe the rate-limit response");
    for (int index = 2; index < accepted; ++index) {
        server.delta(index, QStringLiteral("in flight %1").arg(index));
        server.finish(index);
    }
    waitUntil([&] { return !session.streaming || server.streams.size() > accepted; },
              "rate-limited batch should stop after its in-flight work finishes");
    require(server.streams.size() == accepted,
            "HTTP 429 must stop dispatch of queued translation boxes");
    require(!session.streaming && session.errors.size() == 1,
            "rate-limited batch should leave busy state and report one failure");
    require(session.displayed->lines[0].text == QStringLiteral("completed before limit") &&
                session.displayed->lines[accepted - 1].text ==
                    QStringLiteral("in flight %1").arg(accepted - 1) &&
                session.displayed->lines[1].text == QStringLiteral("source 1") &&
                session.displayed->lines[boxes - 1].text ==
                    QStringLiteral("source %1").arg(boxes - 1),
            "rate limiting must retain translations and the original text of unsent boxes");
    session.controller->endTextTranslation();
    session.controller->beginTextTranslation();
    QStringList expectedRetry{QStringLiteral("source 1")};
    for (int index = accepted; index < boxes; ++index)
        expectedRetry.append(QStringLiteral("source %1").arg(index));
    expectedRetry.sort();
    const int requests = accepted + static_cast<int>(expectedRetry.size());
    server.waitForStreams(requests);
    QStringList retried;
    for (int index = accepted; index < requests; ++index) {
        retried.append(server.streams[index].text);
        server.delta(index, QStringLiteral("retried %1").arg(server.streams[index].text));
        server.finish(index);
    }
    require(retried == expectedRetry,
            "explicit retry must send only the rejected and previously unsent boxes");
    waitUntil([&] { return !session.streaming; }, "explicit rate-limit retry should finish");
    require(session.errors.size() == 1 &&
                session.displayed->lines[0].text == QStringLiteral("completed before limit") &&
                session.displayed->lines[boxes - 1].text ==
                    QStringLiteral("retried source %1").arg(boxes - 1),
            "successful retry must retain earlier results and clear the failed batch state");
}

void backgroundWorkAndIndependentSessions() {
    configureTranslation();
    TranslationServer server;
    SnowShotApiClient api(server.url());
    SessionProbe first(&api, 3, QStringLiteral("first"));
    SessionProbe second(&api, 3, QStringLiteral("second"));
    first.controller->beginTextTranslation();
    server.waitForStreams(3);
    second.controller->beginTextTranslation();
    server.waitForStreams(6);
    first.controller->endTextTranslation();
    require(first.streaming && first.displayed == first.source && !first.overlayState,
            "returning to OCR must preserve translation busy state and source display");
    first.controller->deactivate();
    require(first.streaming, "another tool must not hide background translation progress");
    const int previousUpdates = first.textUpdates;
    for (int index = 0; index < 6; ++index) {
        server.delta(index, QStringLiteral("translated %1").arg(index));
        server.finish(index);
    }
    waitUntil([&]() { return !second.streaming; }, "independent image queues should finish");
    require(first.textUpdates == previousUpdates && !first.overlayState,
            "background completion must not update the inactive view or toolbar");
    first.controller->activate(ScreenshotRecognitionSessionController::Mode::Text);
    first.controller->beginTextTranslation();
    waitUntil([&]() { return !first.streaming; }, "cached background result should be complete");
    require(first.displayed->lines[0].text == QStringLiteral("translated 0") &&
                server.streams.size() == 6,
            "returning to translation should display cached background results");
}

void backgroundFailuresAreReportedOnReturn() {
    configureTranslation();
    TranslationServer server;
    SnowShotApiClient api(server.url());
    SessionProbe session(&api, 1);
    session.controller->beginTextTranslation();
    server.waitForStreams(1);
    session.controller->endTextTranslation();
    server.fail(0);
    waitUntil([&]() { return !session.streaming; }, "background failure should settle");
    require(session.errors.isEmpty() && session.displayed == session.source,
            "background failure must leave OCR visible without an error popup");
    session.controller->beginTextTranslation();
    server.waitForStreams(2);
    require(session.errors.size() == 1, "returning should summarize the failed background run");
    server.delta(1, QStringLiteral("retried"));
    server.finish(1);
    waitUntil([&]() { return !session.streaming; }, "retry background failure");
    require(session.errors.size() == 1 &&
                session.displayed->lines[0].text == QStringLiteral("retried"),
            "a successful retry must not repeat the previous failure summary");
}

void translationSettingsSwitchKeepsReadableSize() {
    configureTranslation();
    QWidget owner;
    TranslationServer server;
    SnowShotApiClient api(server.url());
    SessionProbe session(&api, 1, QStringLiteral("image"), false, nullptr, &owner);
    session.controller->openTranslationSettings();
    auto* modal = session.controller->findChild<adqt::widgets::AdModal*>(
        QStringLiteral("screenshotTranslationSettingsModal"));
    require(modal != nullptr, "open translation settings for switch sizing");
    auto* toggle = modal->contentWidget()->findChild<adqt::widgets::AdSwitch*>(
        QStringLiteral("screenshotTranslationOriginalImage"));
    require(toggle != nullptr, "find original image translation switch for sizing");
    adqt::widgets::AdSwitch standardSwitch;
    for (const bool checked : {false, true}) {
        toggle->setChecked(checked);
        standardSwitch.setChecked(checked);
        QCoreApplication::processEvents();
        require(toggle->sizeHint() == standardSwitch.sizeHint(),
                "translation switch uses the same default dimensions as the model editor");
        require(toggle->width() >= toggle->sizeHint().width() &&
                    toggle->height() >= toggle->sizeHint().height(),
                "translation settings layout must not shrink the switch below its size hint");
    }
    modal->reject();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

void confirmingTranslationDisplayPreferenceAppliesOnNextActivation() {
    configureTranslation();
    const snow_shot::storage::ScreenshotTranslationSettings settings;
    QWidget owner;
    TranslationServer server;
    SnowShotApiClient api(server.url());
    SessionProbe session(&api, 2, QStringLiteral("image"), false, nullptr, &owner);
    session.controller->beginTextTranslation();
    server.waitForStreams(2);

    const auto changeMode = [&](bool enabled, bool accept) {
        session.controller->openTranslationSettings();
        auto* modal = session.controller->findChild<adqt::widgets::AdModal*>(
            QStringLiteral("screenshotTranslationSettingsModal"));
        require(modal != nullptr, "open translation settings for active translation");
        auto* toggle = modal->contentWidget()->findChild<adqt::widgets::AdSwitch*>(
            QStringLiteral("screenshotTranslationOriginalImage"));
        require(toggle != nullptr, "find original image translation toggle");
        toggle->setChecked(enabled);
        modal->closeRequested(accept ? adqt::widgets::AdModal::CloseReason::OkAction
                                     : adqt::widgets::AdModal::CloseReason::CancelAction);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    };

    changeMode(false, false);
    require(settings.originalImageTranslationEnabled() && session.overlayState &&
                server.streams.size() == 2,
            "Cancel preserves the saved default and the active requests");
    changeMode(false, true);
    require(!settings.originalImageTranslationEnabled() && session.controller->translating() &&
                !session.controller->editing() && session.overlayState && session.streaming &&
                server.streams.size() == 2,
            "changing the default takes effect on the next activation");
    for (int index = 0; index < 2; ++index) {
        server.delta(index, QStringLiteral("translated %1").arg(index));
        server.finish(index);
    }
    waitUntil([&] { return !session.streaming; }, "complete the original translation streams");
    session.controller->endTextTranslation();
    session.controller->beginTextTranslation();
    require(session.controller->translating() && session.controller->editing() &&
                !session.overlayState && server.streams.size() == 2 &&
                session.controller->textDraft() == QStringLiteral("translated 0\ntranslated 1"),
            "the new default opens the cached translation in the editor");
    session.controller->setTextDraft(QStringLiteral("Edited translation"));
    changeMode(true, true);
    require(session.controller->editing() &&
                session.controller->textDraft() == QStringLiteral("Edited translation"),
            "saving the next default preserves the active editor and its draft");
    session.controller->endTextTranslation();
    session.controller->beginTextTranslation();
    require(session.overlayState &&
                session.controller->textDraft() == QStringLiteral("translated 0\ntranslated 1"),
            "the next activation shows the cached blocks");
    session.controller->toggleTextEditing();
    require(session.controller->textDraft() == QStringLiteral("Edited translation") &&
                server.streams.size() == 2,
            "reopening the editor restores the draft without another translation");
}

void translationViewSwitchesKeepTheStreamUntilInvalidation() {
    configureTranslation();
    TranslationServer server;
    SnowShotApiClient api(server.url());
    ScreenshotRecognitionWindow window({});
    SessionProbe session(&api, 4, QStringLiteral("streaming"), false, nullptr, nullptr, &window);
    session.controller->beginTextTranslation();
    server.waitForStreams(4);
    const auto overlay = session.displayed;
    session.controller->toggleTextEditing();
    auto* editor = window.findChild<QTextEdit*>(QStringLiteral("screenshotOcrEditor"));
    require(session.controller->translating() && session.controller->editing() &&
                !session.overlayState && editor != nullptr && editor->isReadOnly(),
            "the editor can open read-only while the overlay is streaming");
    server.delta(0, QStringLiteral("translated first box"));
    waitUntil(
        [&] { return editor->toPlainText().startsWith(QStringLiteral("translated first box")); },
        "the draft receives streamed overlay text");
    session.controller->toggleTextEditing();
    require(session.overlayState && session.displayed == overlay &&
                overlay->lines[0].text == QStringLiteral("translated first box") &&
                session.streaming && server.streams.size() == 4,
            "closing the editor restores the same streaming blocks");
    for (int index = 0; index < 4; ++index)
        require(!server.disconnected(index), "a view switch keeps each active stream");
    session.controller->invalidate();
    for (int index = 0; index < 4; ++index) {
        waitUntil([&]() { return server.disconnected(index); },
                  "target invalidation cancels the shared streams");
    }
    require(server.streams.size() == 4 && !session.controller->hasTarget(),
            "target invalidation never dispatches another translation");
}

void translationDraftRestoresBothLayouts() {
    const snow_shot::storage::ScreenshotTranslationSettings settings;
    for (const bool imageDefault : {false, true}) {
        for (const bool merge : {false, true}) {
            configureTranslation(imageDefault);
            require(settings.setLayoutProcessing(merge ? QStringLiteral("smart_merge")
                                                       : QStringLiteral("original")),
                    "choose the translation layout");
            TranslationServer server;
            SnowShotApiClient api(server.url());
            ScreenshotRecognitionWindow window({});
            SessionProbe session(&api, 3, QStringLiteral("draft"), false, nullptr, nullptr,
                                 &window);
            session.controller->beginTextTranslation();
            require(session.controller->editing() == !imageDefault &&
                        session.overlayState == imageDefault,
                    "the preference selects the initial translation view");
            const int units = merge ? 1 : 3;
            server.waitForStreams(units);
            QStringList translated;
            for (int index = 0; index < units; ++index) {
                translated.append(QStringLiteral("Translated block %1").arg(index));
                server.delta(index, translated.back());
                server.finish(index);
            }
            const QString baseline = translated.join(u'\n');
            waitUntil([&] { return !session.streaming; }, "finish all translation blocks");
            if (!imageDefault) {
                const auto result = session.controller->recognitionResultsSnapshot();
                require(result.translatedText && !result.translatedText->translationSpace,
                        "an editor-only translation does not analyze screenshot pixels");
                session.controller->toggleTextEditing();
                waitUntil([&] { return session.displayed && session.displayed->translationSpace; },
                          "showing the translated image starts placement on demand");
            }
            const auto overlay = session.displayed;
            require(session.overlayState && overlay != session.source &&
                        overlay->lines.size() == units &&
                        overlay->lines.front().smartMergeTranslation == merge,
                    "the translated overlay follows the chosen layout");
            const auto quad = overlay->lines.front().quad;
            session.controller->toggleTextEditing();
            auto* editor = window.findChild<QTextEdit*>(QStringLiteral("screenshotOcrEditor"));
            require(session.controller->editing() && session.controller->translating() &&
                        editor != nullptr && !editor->isReadOnly() &&
                        editor->toPlainText() == baseline,
                    "Edit shows the completed blocks in the plain-text draft");
            const auto draft = QStringLiteral("Edited first line\nEdited second line");
            session.controller->setTextDraft(draft);
            require(session.controller->recognitionClipboardMimeData()->text() == draft,
                    "the editor copies the edited draft");
            session.controller->toggleTextEditing();
            require(session.overlayState && session.displayed == overlay &&
                        overlay->lines.front().quad == quad &&
                        session.controller->recognitionClipboardMimeData()->text() == baseline,
                    "the image restores the same translated text and geometry");
            session.controller->toggleTextEditing();
            require(session.controller->textDraft() == draft, "reopening resumes the draft");
            session.controller->undoTextEdit();
            require(session.controller->textDraft() == baseline, "Undo retains the baseline");
            session.controller->redoTextEdit();
            require(session.controller->textDraft() == draft, "Redo restores the draft");
            session.controller->resetTextEditing();
            require(session.controller->textDraft() == baseline && server.streams.size() == units,
                    "Reset uses the cache and view changes send no additional requests");
        }
    }
}

void quickPrimaryTargetRestartsOriginalBlocks() {
    configureTranslation();
    const snow_shot::storage::ScreenshotTranslationSettings settings;
    auto configuration = settings.configuration();
    configuration.secondaryTargetLanguage = QStringLiteral("ja");
    require(settings.setConfiguration(configuration), "save a secondary target for quick changes");
    TranslationServer server;
    SnowShotApiClient api(server.url());
    SessionProbe session(&api, 2);
    session.controller->beginTextTranslation();
    server.waitForStreams(2);
    server.delta(0, QStringLiteral("old partial"));
    waitUntil([&] { return session.textUpdates == 1; }, "show the old partial result");
    server.delta(1, QStringLiteral("queued stale output"));
    session.controller->applyTextTargetLanguage(QStringLiteral("zh-Hant"));
    server.waitForStreams(4);
    require(settings.configuration().targetLanguage == QStringLiteral("zh-Hant") &&
                settings.configuration().secondaryTargetLanguage == QStringLiteral("ja") &&
                session.primaryTarget == QStringLiteral("zh-Hant") &&
                session.displayed->lines[0].text == QStringLiteral("source 0") &&
                session.displayed->lines[1].text == QStringLiteral("source 1"),
            "quick primary changes preserve secondary and discard old output");
    for (int index = 0; index < 2; ++index) {
        waitUntil([&] { return server.disconnected(index); }, "quick changes cancel stale streams");
        const auto& request = server.streams[index + 2];
        const auto prompt = request.body.value(QStringLiteral("messages"))
                                .toArray()
                                .first()
                                .toObject()
                                .value(QStringLiteral("content"))
                                .toString();
        require(request.text == session.source->lines[index].text &&
                    prompt.contains(QStringLiteral("Target language: zh-Hant")) &&
                    !prompt.contains(QStringLiteral("Secondary target language")),
                "retranslation uses each original block and the latest concrete target");
    }
    session.controller->applyTextTargetLanguage(QStringLiteral("auto"));
    require(settings.configuration().targetLanguage == QStringLiteral("zh-Hant") &&
                session.primaryTarget == QStringLiteral("zh-Hant") && !session.errors.isEmpty() &&
                server.streams.size() == 4,
            "rejected quick-target writes restore the accepted selection without restarting "
            "translation");
}

void quickServiceRestartsOriginalBlocks() {
    configureTranslation();
    const snow_shot::storage::ScreenshotTranslationSettings settings;
    const auto original = settings.configuration();
    TranslationServer server;
    SnowShotApiClient api(server.url());
    SessionProbe session(&api, 2);
    session.controller->beginTextTranslation();
    server.waitForStreams(2);
    require(session.translationService == QStringLiteral("model-a") &&
                std::any_of(session.translationServices.cbegin(),
                            session.translationServices.cend(),
                            [](const auto& model) { return model.id == QStringLiteral("qwen"); }),
            "quick service state publishes the saved service and shared catalog");
    server.delta(0, QStringLiteral("old partial"));
    waitUntil([&] { return session.textUpdates == 1; }, "show a partial result before switching");
    session.controller->applyTextTranslationService(QStringLiteral("qwen"));
    server.waitForStreams(4);
    const auto selected = settings.configuration();
    require(selected.modelId == QStringLiteral("qwen") &&
                session.translationService == QStringLiteral("qwen") &&
                selected.sourceLanguage == original.sourceLanguage &&
                selected.targetLanguage == original.targetLanguage &&
                selected.secondaryTargetLanguage == original.secondaryTargetLanguage &&
                session.displayed->lines[0].text == QStringLiteral("source 0") &&
                session.displayed->lines[1].text == QStringLiteral("source 1"),
            "quick service changes persist only the service and discard old partial output");
    for (int index = 0; index < 2; ++index) {
        waitUntil([&] { return server.disconnected(index); }, "switching cancels the old service");
        const auto& request = server.streams[index + 2];
        require(request.body.value(QStringLiteral("model")) == QStringLiteral("qwen") &&
                    request.text == session.source->lines[index].text,
                "the selected service translates each original block");
    }
    session.controller->applyTextTranslationService(QStringLiteral("qwen"));
    QCoreApplication::processEvents();
    require(server.streams.size() == 4, "reselecting the service does not restart translation");
}

void mixedOriginalBoxesShareOneDetectedTarget() {
    configureTranslation();
    const snow_shot::storage::ScreenshotTranslationSettings settings;
    auto configuration = settings.configuration();
    configuration.sourceLanguage = QStringLiteral("zh-Hans");
    configuration.targetLanguage = QStringLiteral("en");
    configuration.secondaryTargetLanguage = QStringLiteral("ja");
    require(settings.setConfiguration(configuration), "configure original-image target routing");
    const QStringList texts{QStringLiteral("Bonjour"),
                            QStringLiteral("The complete source contains mostly English text, "
                                           "so both original image boxes share one target.")};
    TranslationServer server;
    SnowShotApiClient api(server.url());
    int detectionCalls = 0;
    snow_shot::translation::TranslationService::forClient(
        api, snow_shot::storage::ApplicationStorage::instance().configuration(), QLocale::English,
        [&](const QString& input) {
            ++detectionCalls;
            require(input == texts.join(u'\n'),
                    "original image boxes are detected together using their complete source");
            return std::optional<snow_shot::translation::DetectedTranslationLanguage>{
                {QStringLiteral("eng"), 0.8}};
        });
    SessionProbe session(&api, 2, QStringLiteral("complete-input"), false, nullptr, nullptr,
                         nullptr, texts);
    session.controller->beginTextTranslation();
    server.waitForStreams(2);
    require(detectionCalls == 1, "original image translation detects all boxes in one call");
    QStringList transmittedTexts;
    for (const auto& stream : server.streams) {
        const auto prompt = stream.body.value(QStringLiteral("messages"))
                                .toArray()
                                .first()
                                .toObject()
                                .value(QStringLiteral("content"))
                                .toString();
        require(prompt.contains(QStringLiteral("Source language: zh-Hans\nTarget language: ja\n")),
                "all original boxes use the detected target while retaining the source hint");
        transmittedTexts.append(stream.text);
    }
    transmittedTexts.sort();
    auto originalTexts = texts;
    originalTexts.sort();
    require(transmittedTexts == originalTexts,
            "original-image translation keeps each complete original block intact");
    session.controller->endTextTranslation();
}

void languageChangesRestartAndProviderDestructionCancels() {
    configureTranslation();
    TranslationServer server;
    auto api = std::make_unique<SnowShotApiClient>(server.url());
    SessionProbe session(api.get(), 4);
    session.controller->beginTextTranslation();
    server.waitForStreams(4);
    server.delta(0, QStringLiteral("old"));
    waitUntil([&]() { return session.textUpdates == 1; }, "old run should have partial output");
    require(snow_shot::storage::ScreenshotTranslationSettings().setConfiguration(
                {QStringLiteral("ja"), QStringLiteral("en"), QStringLiteral("qwen"),
                 QStringLiteral("original")}),
            "change translation model and both languages together");
    server.waitForStreams(8);
    require(session.displayed->lines[0].text == QStringLiteral("source 0"),
            "changing languages invalidates old partial output");
    const auto options =
        server.streams[4].body.value(QStringLiteral("translation_options")).toObject();
    require(server.streams[4].body.value(QStringLiteral("model")) == QStringLiteral("qwen") &&
                options.value(QStringLiteral("source_lang")) == QStringLiteral("ja") &&
                options.value(QStringLiteral("target_lang")) == QStringLiteral("en"),
            "a settings batch must restart once using the new model and both languages");
    for (int index = 0; index < 4; ++index) {
        waitUntil([&]() { return server.disconnected(index); },
                  "language change cancels old requests");
    }
    api.reset();
    waitUntil([&]() { return !session.streaming; }, "provider destruction clears busy state");
    require(session.errors.size() == 1 && server.streams.size() == 8,
            "provider loss should report one failure and cancel active work");
}

void emptyFormattedAndPreparationFailures() {
    configureTranslation();
    TranslationServer server;
    SnowShotApiClient api(server.url());
    {
        SessionProbe empty(&api, 0);
        empty.controller->beginTextTranslation();
        require(!empty.streaming && server.modelRequests == 0 && server.streams.isEmpty(),
                "empty OCR must not start model discovery or translation");
    }
    {
        SessionProbe blank(&api, 1);
        blank.source->setLineText(0, QStringLiteral(" \t "));
        blank.controller->beginTextTranslation();
        require(!blank.streaming && server.streams.isEmpty(), "blank boxes should be skipped");
    }
    {
        SessionProbe formatted(&api, 0, QStringLiteral("formatted"), true);
        formatted.controller->beginTextTranslation();
        server.waitForStreams(1);
        require(formatted.controller->editing() &&
                    server.streams[0].text == QStringLiteral("formatted source"),
                "formatted text without OCR boxes should retain the editor workflow");
    }
    {
        SessionProbe missing(nullptr, 1);
        missing.controller->beginTextTranslation();
        require(!missing.streaming && missing.errors.size() == 1,
                "missing API must fail without a stuck loading state");
    }
    {
        SnowShotApiClient invalidApi(QStringLiteral(""));
        SessionProbe unsupported(&invalidApi, 5);
        unsupported.controller->beginTextTranslation();
        require(!unsupported.streaming && unsupported.errors.size() == 1 &&
                    server.streams.size() == 1,
                "request-preparation failures must settle without starting HTTP requests");
    }
    configureTranslation();
    TranslationServer unavailable;
    unavailable.rejectModels = true;
    SnowShotApiClient unavailableApi(unavailable.url());
    SessionProbe failedModels(&unavailableApi, 2);
    failedModels.controller->beginTextTranslation();
    waitUntil([&]() { return !failedModels.streaming; },
              "model discovery failure must clear busy state");
    require(failedModels.errors.size() == 1 && unavailable.streams.isEmpty(),
            "model discovery failure should not launch unit requests");
}

class SnapshotOcr final : public ScreenshotOcrRecognitionPort {
  public:
    RequestToken recognize(ScreenshotOcrRequest, QObject*, Completion) override {
        return 0;
    }
    RequestToken render(ScreenshotOcrRequest request, QObject*, Completion completion) override {
        snapshot = std::move(request.presentation);
        pending = std::move(completion);
        return ++token;
    }
    void cancel(RequestToken) override {}
    bool reprioritize(RequestToken, ScreenshotOcrRequestPriority) override {
        return false;
    }
    std::shared_ptr<ScreenshotOcrPresentation> snapshot;
    Completion pending;
    RequestToken token = 0;
};

void renderSnapshotsAndLateCallbacksStayIsolated() {
    configureTranslation();
    TranslationServer server;
    SnowShotApiClient api(server.url());
    auto ocr = std::make_unique<SnapshotOcr>();
    SessionProbe session(&api, 4, QStringLiteral("snapshot"), false, ocr.get());
    session.controller->beginTextTranslation();
    server.waitForStreams(4);
    const auto snapshot = ocr->snapshot;
    const auto lateRender = ocr->pending;
    require(snapshot != nullptr && snapshot != session.displayed,
            "background render should own an immutable presentation snapshot");
    server.delta(0, QStringLiteral("streamed"));
    waitUntil([&]() { return session.textUpdates == 1; },
              "stream a box while background render waits");
    require(snapshot->lines[0].text == QStringLiteral("source 0"),
            "streaming must not mutate a worker's snapshot");
    ocr.reset();
    waitUntil([&]() { return !session.streaming; }, "OCR provider loss should cancel translation");
    require(!session.displayed->lines[0].translationStreaming(),
            "cancellation retires the preview layout for partial text");
    for (int index = 0; index < 4; ++index) {
        waitUntil([&]() { return server.disconnected(index); }, "OCR provider loss closes streams");
    }
    session.controller->invalidate();
    ScreenshotOcrRecognitionResult obsolete;
    obsolete.presentation = snapshot;
    obsolete.filteredImage = QImage(1, 1, QImage::Format_ARGB32_Premultiplied);
    lateRender(std::move(obsolete));
    require(!session.controller->hasTarget() && server.streams.size() == 4,
            "late render callbacks must not revive an invalidated translation queue");
    TranslationServer held;
    held.holdModels = true;
    SnowShotApiClient heldApi(held.url());
    SessionProbe discovering(&heldApi, 1);
    discovering.controller->beginTextTranslation();
    waitUntil([&]() { return held.modelRequests == 1; }, "begin model discovery");
    discovering.controller->invalidate();
    require(!discovering.streaming && held.streams.isEmpty(),
            "invalidation during model discovery must clear busy state without unit requests");
}

void fragmentedUnicodeStreamsUpdateOnlyCompleteEvents() {
    configureTranslation(true, QStringLiteral("qwen"));
    TranslationServer server;
    SnowShotApiClient api(server.url());
    SessionProbe session(&api, 1);
    session.controller->beginTextTranslation();
    server.waitForStreams(1);
    require(server.streams[0].body.value(QStringLiteral("incremental_output")).toBool() &&
                server.streams[0]
                        .body.value(QStringLiteral("translation_options"))
                        .toObject()
                        .value(QStringLiteral("target_lang"))
                        .toString() == QStringLiteral("zh"),
            "per-box translation must preserve Qwen streaming and language mapping");
    const QString translated = QString::fromUcs4(U"\u4f60\u597d\U0001f642");
    const QByteArray event = TranslationServer::deltaEvent(translated);
    const qsizetype split = event.indexOf(translated.toUtf8()) + 1;
    server.send(0, event.left(split));
    QCoreApplication::processEvents();
    require(session.textUpdates == 0, "an incomplete UTF-8 SSE event must not update the overlay");
    server.send(0, event.mid(split));
    waitUntil([&]() { return session.textUpdates == 1; },
              "fragmented Unicode delta should reach overlay");
    require(session.displayed->lines[0].text == translated && session.streaming,
            "complete Unicode text should display before the done marker");
    server.finish(0);
    waitUntil([&]() { return !session.streaming; }, "single-box translation should finish");
}

void streamingBurstsCoalesceByBoxAndFlushOnCompletion() {
    configureTranslation();
    TranslationServer server;
    SnowShotApiClient api(server.url());
    SessionProbe session(&api, 1);
    session.controller->beginTextTranslation();
    server.waitForStreams(1);

    const QSignalBlocker timerBlocked(translationUpdateTimer(*session.controller));
    const auto token = TranslationServer::deltaEvent(QStringLiteral("x"));
    server.send(0, token.repeated(24));
    waitUntil([&] { return session.controller->textDraft() == QString(24, u'x'); },
              "receive the complete burst before flushing");
    require(session.textUpdates == 0 && session.controller->flushTranslationUpdates() &&
                session.textUpdates == 1 && session.displayed->lines[0].text == QString(24, u'x') &&
                session.displayed->lines[0].translationStreaming(),
            "a burst only refits the affected overlay box once");

    server.send(0, token.repeated(24));
    waitUntil([&] { return session.controller->textDraft() == QString(48, u'x'); },
              "receive the final burst before completing the stream");
    require(session.textUpdates == 1, "the final burst stays queued until completion");
    server.finish(0);
    waitUntil([&] { return !session.streaming; }, "the final burst completes");
    require(session.textUpdates == 2 && !session.displayed->lines[0].translationStreaming() &&
                session.displayed->lines[0].text == QString(48, u'x'),
            "completion publishes the last text and retires the stream in one visual update");
}

void placementPublishesOnlyTheLatestSnapshot() {
    using snow_shot::presentation::TranslationFitter;
    using snow_shot::presentation::TranslationLayoutCoordinator;
    TranslationLayoutCoordinator::Request request;
    request.input.image = QImage(320, 60, QImage::Format_RGB32);
    request.input.image.fill(Qt::white);
    request.input.canvas = request.input.image.rect();
    request.font = QApplication::font();
    request.defaultInk = Qt::black;
    ScreenshotOcrLine line;
    line.quad = {{4, 6}, {64, 6}, {64, 30}, {4, 30}};
    line.fontSizeCapRatio = 0.7;
    line.textState = ScreenshotOcrTextState::Translated;
    line.text = QStringLiteral("OK");
    request.input.lines = {line};

    int publications = 0;
    QVector<QRectF> result;
    auto coordinator = std::make_shared<TranslationLayoutCoordinator>(
        nullptr, [&](auto space, QVector<QRectF> rects) {
            require(QThread::currentThread() == qApp->thread() && space,
                    "placement returns to the GUI thread with a completed analysis");
            ++publications;
            result = std::move(rects);
        });
    // No event loop between submissions. Even an already finished first task is stale.
    coordinator->submit(request);
    request.input.lines.first().text = QStringLiteral("More");
    coordinator->submit(request);
    request.input.lines.first().text = QStringLiteral("Show more information about this setting");
    coordinator->submit(request);
    require(publications == 0, "single-line placement also runs asynchronously");
    const auto space = request.input.resolveSpace({});
    const auto expected =
        TranslationFitter(space).fit(request.input.lines, request.font, request.defaultInk);
    waitUntil([&] { return publications != 0; }, "receive the coalesced placement");
    require(publications == 1 && !expected.value(0).isEmpty() && result == expected,
            "only the latest request can move the live text");

    coordinator->submit(request);
    require(QThreadPool::globalInstance()->waitForDone(5000),
            "finish the worker before retiring the overlay with publication queued");
    coordinator.reset();
    QCoreApplication::processEvents();
    require(publications == 1, "retiring the overlay drops queued publication");
}

void denseTranslationsPublishTheLatestLayout() {
    configureTranslation();
    TranslationServer server;
    SnowShotApiClient api(server.url());
    // Identical source labels are dispatched together. The last row has room below.
    SessionProbe session(&api, 9, QStringLiteral("dense-updates"), false, nullptr, nullptr, nullptr,
                         QStringList(9, QStringLiteral("Label")));
    session.controller->beginTextTranslation();
    server.waitForStreams(1);
    const auto text = QStringLiteral("A long translation across two or more rows");
    server.delta(0, text);
    waitUntil(
        [&] {
            return session.displayed->lines.last().translationStreaming() &&
                   !session.displayed->lines.last().translationRect.isEmpty();
        },
        "a worker publishes the longer label in the available space");
    const auto scan = session.displayed->translationSpace;
    server.delta(0, QStringLiteral(" with more words"));
    server.finish(0);
    waitUntil(
        [&] {
            const auto& line = session.displayed->lines.last();
            return !session.streaming && !line.translationStreaming() &&
                   line.text == text + QStringLiteral(" with more words") &&
                   !line.translationRect.isEmpty();
        },
        "the final batch uses the most recent translation");
    require(session.displayed->translationSpace == scan &&
                session.source->lines.last().text == QStringLiteral("Label"),
            "dense updates keep the same analysis and source");
    session.controller->invalidate();
    require(!session.controller->hasTarget(),
            "cancel outstanding placement on target invalidation");
}

void denseOverlayPreparationUsesTheLatestConfiguration() {
    configureTranslation();
    const snow_shot::storage::ScreenshotTranslationSettings settings;
    TranslationServer server;
    SnowShotApiClient api(server.url());
    ScreenshotRecognitionWindow window({});
    SessionProbe session(&api, 40, QStringLiteral("dense-overlay"), false, nullptr, nullptr,
                         &window);
    require(settings.setLayoutProcessing(QStringLiteral("smart_merge")), "select Smart Merge");
    session.controller->beginTextEditing();
    require(!window.showsOcrLayer() && window.findChild<QTextEdit*>(),
            "the source is open in the OCR text editor");
    session.controller->beginTextTranslation();
    require(session.streaming && session.displayed == session.source && window.showsOcrLayer() &&
                !window.findChild<QTextEdit*>() && server.streams.isEmpty(),
            "dense translation restores the source overlay while the worker prepares its layout");

    require(settings.setLayoutProcessing(QStringLiteral("original")), "replace pending merge");
    server.waitForStreams(kBuiltInTranslationConcurrency);
    require(session.displayed != session.source && session.displayed->lines.size() == 40 &&
                server.streams[0].text == QStringLiteral("source 0"),
            "only the latest layout may publish or send translation requests");
    session.controller->invalidate();
    require(!session.controller->hasTarget(), "invalidation retires the current dense overlay");
}
#if defined(SNOW_SHOT_TEST_PINNED_TRANSLATION)
void pinnedPlacementUpdatesShareOneRevision(ScreenshotPinnedWindow::Config config) {
    auto& themes = adqt::theme::ThemeManager::instance();
    const auto saved = themes.config();
    const auto restore = qScopeGuard([&] { themes.setConfig(saved); });
    themes.setColorScheme(adqt::theme::ThemeScheme::Light);
    auto source = std::make_shared<ScreenshotOcrPresentation>();
    source->selection = config.canvasSourceRect.toRect();
    for (qreal top : {10.0, 130.0}) {
        source->lines.push_back(
            {QStringLiteral("Label"), 0.95, {{5, top}, {65, top}, {65, top + 20}, {5, top + 20}}});
    }
    auto translated = std::make_shared<ScreenshotOcrPresentation>(*source);
    for (auto& line : translated->lines) {
        line.text = QStringLiteral("Show more information about this setting");
        line.textState = ScreenshotOcrTextState::Translated;
    }
    auto& results = config.recognitionResults;
    results.key = QStringLiteral("pin-placement");
    results.text = ScreenshotOcrRecognitionResult{source};
    results.translatedText = translated;
    results.translatedTextComplete = true;
    QPointer<ScreenshotPinnedWindow> pin = new ScreenshotPinnedWindow;
    require(pin->present(config), "present two translated rows on the white pin");
    const auto mapped = [&] {
        auto* content = pin->findChild<ScreenshotRecognitionWindow*>();
        return content ? ScreenshotRecognitionWindowTestAccess::ocrPresentation(*content) : nullptr;
    };
    waitUntil(
        [&] {
            const auto* display = mapped();
            return display && display->lines.size() == 2 &&
                   !display->lines.at(0).translationRect.isEmpty() &&
                   !display->lines.at(1).translationRect.isEmpty();
        },
        "both pinned labels borrow space");
    auto* display = mapped();
    const auto revision = display->selectionRevision();
    themes.setColorScheme(adqt::theme::ThemeScheme::Dark);
    require(display == mapped() && display->selectionRevision() == revision + 1 &&
                display->lines.at(0).translationRect.isEmpty() &&
                display->lines.at(1).translationRect.isEmpty(),
            "one placement update resets both mapped labels in one revision");
    pin->close();
    waitUntil([&] { return !pin; }, "close placement pin");
}
#endif
} // namespace

void runOriginalImageTranslationTests() {
    translationImageCopyHonorsSelectionAndSnapshots();
    copyWhilePlacementIsPending();
    themeChangesRefitFallbackInk();
    imageCopyReusesOnlyTheMatchingBackground(false);
    imageCopyReusesOnlyTheMatchingBackground(true);
    mixedOriginalBoxesShareOneDetectedTarget();
    quickPrimaryTargetRestartsOriginalBlocks();
    quickServiceRestartsOriginalBlocks();
    customModelPageAndScreenshotParity(false);
    customModelPageAndScreenshotParity(true);
    translationSettingsSwitchKeepsReadableSize();
    confirmingTranslationDisplayPreferenceAppliesOnNextActivation();
    smartLayoutStreamsParagraphsAndSwitchesModes();
    smartLayoutTranslatesVerticalColumnsInReadingOrder();
    sourceSelectionSurvivesOriginalImageTranslation();
    fontChangesRefitStreamingAndCompletedTranslations();
    streamedTranslationsUseAvailableHeight();
    streamsIndividualBoxesAndKeepsOriginals();
    fourBoxesAndOwnerClosure();
    partialFailuresRetryOnlyFailedBoxes();
    rateLimitingStopsQueuedBoxesAndRetryPreservesCompletedResults();
    backgroundWorkAndIndependentSessions();
    backgroundFailuresAreReportedOnReturn();
    translationViewSwitchesKeepTheStreamUntilInvalidation();
    translationDraftRestoresBothLayouts();
    languageChangesRestartAndProviderDestructionCancels();
    emptyFormattedAndPreparationFailures();
    renderSnapshotsAndLateCallbacksStayIsolated();
    fragmentedUnicodeStreamsUpdateOnlyCompleteEvents();
    streamingBurstsCoalesceByBoxAndFlushOnCompletion();
    placementPublishesOnlyTheLatestSnapshot();
    denseTranslationsPublishTheLatestLayout();
    denseOverlayPreparationUsesTheLatestConfiguration();
}

#if defined(SNOW_SHOT_TEST_PINNED_TRANSLATION)
void runPinnedOriginalImageTranslationTests() {
    configureTranslation();
    {
        const snow_shot::storage::ScreenshotTranslationSettings settings;
        require(settings.setLayoutProcessing(QStringLiteral("smart_merge")), "enable Smart Merge");
        TranslationServer mergedServer;
        SnowShotApiClient mergedApi(mergedServer.url());
        SessionProbe mergedSeed(&mergedApi, 3);
        mergedSeed.controller->beginTextTranslation();
        mergedServer.waitForStreams(1);
        mergedServer.delta(
            0, QStringLiteral("translated paragraph across multiple lines ").repeated(3).trimmed());
        mergedServer.finish(0);
        waitUntil(
            [&]() {
                return !mergedSeed.streaming && mergedSeed.displayed &&
                       mergedSeed.displayed->translationSpace && mergedSeed.placementUpdates > 0;
            },
            "finish merged translation and placement for pinning");
        const auto results = mergedSeed.controller->recognitionResultsSnapshot();
        mergedSeed.controller.reset();
        require(results.translatedText != nullptr && results.translatedText->lines.size() == 1,
                "pin fixture must merge three OCR lines into one translated paragraph");
        const auto& expected = results.translatedText->lines.front();
        ScreenshotPinnedWindow::Config mergedConfig;
        mergedConfig.canvasSourceRect = mergedSeed.source->selection;
        mergedConfig.screen = QGuiApplication::primaryScreen();
        require(mergedConfig.screen != nullptr, "merged pin requires a test screen");
        mergedConfig.nativeGeometry =
            QRect(ScreenshotGeometryMapper::physicalRectForScreen(*mergedConfig.screen).topLeft() +
                      QPoint(40, 40),
                  mergedSeed.source->selection.size());
        QImage image(mergedSeed.source->selection.size(), QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::white);
        mergedConfig.imageSource =
            ScreenshotImageSource::fromImage(image, mergedConfig.canvasSourceRect);
        mergedConfig.automaticTextRecognition = false;
        mergedConfig.recognitionVisible = true;
        mergedConfig.translationVisible = true;
        pinnedPlacementUpdatesShareOneRevision(mergedConfig);
        mergedConfig.recognitionResults = results;
        // Captured translations must survive even if the global layout setting has changed.
        configureTranslation(false);
        for (const bool restore : {false, true}) {
            mergedConfig.restorePersistentState = restore;
            if (restore) {
                mergedConfig.persistedImageTransform = QTransform().rotate(90);
                mergedConfig.persistedQuarterTurns = 1;
                mergedConfig.nativeGeometry.setSize(image.size().transposed());
            }
            auto* window = new ScreenshotPinnedWindow;
            QPointer<ScreenshotPinnedWindow> guard(window);
            require(window->present(mergedConfig), "present merged translation pin");
            auto* session = window->findChild<ScreenshotRecognitionSessionController*>();
            require(session != nullptr, "merged pin owns a recognition session");
            waitUntil(
                [&]() {
                    const auto overlay = session->recognitionResultsSnapshot().translatedText;
                    return session->hasTextResult() && overlay && overlay->translationSpace;
                },
                "load merged pin OCR and reconstruct placement from the original image");
            require(session->originalImageTranslationActive(),
                    "pinning and restoring must preserve the merged translation overlay");
            const auto snapshot = session->recognitionResultsSnapshot();
            require(snapshot.translatedText != nullptr &&
                        snapshot.translatedText->lines.size() == 1 &&
                        snapshot.text->presentation->lines.size() == 3,
                    "merged pins preserve separate source lines and translated paragraphs");
            const auto& actual = snapshot.translatedText->lines.front();
            require(actual.text == expected.text && actual.quad == expected.quad &&
                        actual.paragraph == expected.paragraph &&
                        actual.sourceLineQuads == expected.sourceLineQuads &&
                        actual.sourceLineIndices == expected.sourceLineIndices &&
                        actual.direction == expected.direction,
                    "pin persistence must retain paragraph geometry and rendering metadata");
            require(actual.smartMergeTranslation && expected.smartMergeTranslation &&
                        actual.sourceTextMetrics == expected.sourceTextMetrics &&
                        actual.fontSizeCapRatio == expected.fontSizeCapRatio &&
                        !actual.translationRect.isEmpty() &&
                        actual.translationRect == expected.translationRect &&
                        std::abs(renderedFontSize(actual) - renderedFontSize(expected)) < 0.0001,
                    "pin restoration reconstructs the source metrics and Smart Merge fit");
            auto preparation = captureScreenshotPinnedRenderPreparation(window);
            preparation.exportOptions.ignoreOpacity = true;
            preparation.exportOptions.ignoreScale = true;
            const auto stored = snow_shot::presentation::readScreenshotPinnedImageSnapshot(
                window->persistenceSnapshot(), preparation);
            const auto live = renderPinSnapshot(window->splittingSnapshot(), *window);
            require(live.size() == (restore ? image.size().transposed() : image.size()) &&
                        renderPinSnapshot(stored, *window) == live,
                    "a saved translation reconstructs the same expanded text as a live pin");
            auto* content = window->findChild<ScreenshotRecognitionWindow*>();
            require(content != nullptr, "the merged pin must have a visible recognition view");
            {
                const auto savedFont = QApplication::font();
                const auto resetFont = qScopeGuard([&] { QApplication::setFont(savedFont); });
                QFont changed = savedFont;
                changed.setStretch(savedFont.stretch() == 150 ? 80 : 150);
                QApplication::setFont(changed);
                const auto displayed =
                    content->imageSnapshot(image, mergedConfig.canvasSourceRect, {}, {});
                require(displayed && displayed->lines.size() == 1 &&
                            displayed->lines.first().sourceTextMetrics &&
                            displayed->lines.first().sourceTextMetrics->measuredFont ==
                                QApplication::font() &&
                            displayed->lines.first().text == expected.text,
                        "the mapped pin display and export must use the current font metrics");
            }
            auto* layer =
                content == nullptr
                    ? nullptr
                    : content->findChild<QGraphicsView*>(QStringLiteral("snowShotOcrTextLayer"));
            // Clipboard handoff is asynchronous and the OS clipboard is a
            // shared resource, so the copied text needs a bounded settle
            // before the visibility and copy assertions can be judged.
            bool copied = false;
            if (layer != nullptr && layer->isVisible() && ocrGlyphItems(layer).size() == 1) {
                for (int attempt = 0; attempt < 40 && !copied; ++attempt) {
                    if (content->copyVisibleContentToClipboard() &&
                        QApplication::clipboard()->text() == expected.text) {
                        copied = true;
                        break;
                    }
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                    QThread::msleep(50);
                }
            }
            require(copied, "merged pinned paragraphs must remain visible and copyable");
            const auto record = window->persistenceSnapshot();
            require(record.textType == snow_shot::storage::PinnedTextType::TranslationResults,
                    "initial and restored screenshot translations select translation results");
            mergedConfig.recognitionResults = {};
            mergedConfig.persistedRecognitionResults = record.recognitionResults;
            mergedConfig.persistedTextType = record.textType;
            mergedConfig.persistedRecognitionVisible = record.recognitionVisible;
            mergedConfig.persistedTranslationVisible = record.translationVisible;
            require(mergedServer.streams.size() == 1, "pinning must not retranslate merged text");
            window->close();
            waitUntil([&]() { return guard.isNull(); }, "close merged translation pin");
        }
    }
    configureTranslation();
    TranslationServer server;
    SnowShotApiClient api(server.url());
    SessionProbe seed(&api, 2);
    seed.source->lines[1].direction = ScreenshotOcrTextDirection::Vertical;
    QScreen* screen = QGuiApplication::primaryScreen();
    require(screen != nullptr, "pinned translation requires a test screen");
    ScreenshotPinnedWindow::Config config;
    config.canvasSourceRect = seed.source->selection;
    config.nativeGeometry =
        QRect(ScreenshotGeometryMapper::physicalRectForScreen(*screen).topLeft() + QPoint(40, 40),
              seed.source->selection.size());
    QImage background(seed.source->selection.size(), QImage::Format_ARGB32_Premultiplied);
    background.fill(QColor(40, 80, 120));
    config.imageSource = ScreenshotImageSource::fromImage(background, config.canvasSourceRect);
    config.screen = screen;
    config.automaticTextRecognition = false;
    config.tableRecognition = &api;
    config.recognitionResults = seed.controller->cachedRecognitionResults();
    auto* pinned = new ScreenshotPinnedWindow;
    QPointer<ScreenshotPinnedWindow> guarded(pinned);
    require(pinned->present(config), "present pinned translation fixture");
    auto* controller = pinned->findChild<ScreenshotRecognitionSessionController*>();
    require(controller != nullptr, "pinned window should own its recognition controller");
    waitUntil([&]() { return controller->hasTextResult(); }, "seed pinned OCR results");
    controller->activate(ScreenshotRecognitionSessionController::Mode::Text);
    controller->beginTextTranslation();
    server.waitForStreams(2);
    auto* content = pinned->findChild<ScreenshotRecognitionWindow*>();
    auto* layer = content == nullptr
                      ? nullptr
                      : content->findChild<QGraphicsView*>(QStringLiteral("snowShotOcrTextLayer"));
    require(layer != nullptr && layer->isVisible() && ocrGlyphItems(layer).size() == 2,
            "pinned translation should display both OCR boxes in the embedded text layer");
    const auto items = ocrGlyphItems(layer);
    const auto* firstGlyphItem =
        *std::min_element(items.cbegin(), items.cend(), [](const auto* left, const auto* right) {
            return left->sceneBoundingRect().top() < right->sceneBoundingRect().top();
        });
    server.delta(0, QStringLiteral("t"));
    const QRectF initial = firstGlyphItem->sceneBoundingRect();
    waitUntil(
        [&] {
            return controller->textDraft().startsWith(QStringLiteral("t\n")) &&
                   firstGlyphItem->sceneBoundingRect() != initial;
        },
        "pinned translation displays the first letter");
    const QRectF firstLetter = firstGlyphItem->sceneBoundingRect();
    server.delta(0, QStringLiteral("ranslated"));
    waitUntil(
        [&] {
            return controller->textDraft().startsWith(QStringLiteral("translated")) &&
                   firstGlyphItem->sceneBoundingRect().right() > firstLetter.right();
        },
        "pinned translation should display the streamed word");
    const QRectF word = firstGlyphItem->sceneBoundingRect();
    require(std::abs(word.left() - firstLetter.left()) < 0.5 && word.right() > firstLetter.right(),
            "the pinned preview grows rightward from the first letter");
    require(ocrGlyphItems(layer) == items && controller->recognitionClipboardMimeData()->text() ==
                                                 QStringLiteral("translated\nsource 1"),
            "pinned overlay must update existing text items and copy translated display text");
    {
        const snow_shot::storage::ScreenshotTranslationSettings settings;
        const auto restore = qScopeGuard(
            [&] { static_cast<void>(settings.setCopyTranslationResultsAsImage(false)); });
        require(settings.setCopyTranslationResultsAsImage(true),
                "enable pinned translation image copy");
        require(translation_tests::prepareClipboardImage(*controller).size() == background.size(),
                "pinned translation copies its full rendered image at source resolution");
        QApplication::clipboard()->setText(QStringLiteral("Before pinned image copy"));
        require(content->copyVisibleContentToClipboard(), "start embedded pinned image copy");
        waitUntil([] { return QApplication::clipboard()->mimeData()->hasImage(); },
                  "embedded pinned copy uses the shared translation policy");
    }
    const auto partialRecord = pinned->persistenceSnapshot();
    const auto partialResults = controller->recognitionResultsSnapshot();
    QByteArray legacyPayload;
    {
        QDataStream stream(&legacyPayload, QIODevice::WriteOnly);
        const auto& source = *partialResults.text->presentation;
        stream << partialResults.key << quint8(1) << quint8(0) << quint8(0)
               << partialResults.text->error << source.selection << qint64(source.lines.size());
        for (const auto& line : source.lines) {
            stream << line.text << line.confidence << line.quad
                   << quint8(line.direction == ScreenshotOcrTextDirection::Vertical ? 1 : 0);
        }
        // Version 4 only recorded completion for the whole overlay.
        for (const bool complete : {false, true}) {
            QByteArray payload = legacyPayload;
            QDataStream extension(&payload, QIODevice::Append);
            const auto& overlay = *partialResults.translatedText;
            extension << quint32(0x53535452) << quint8(4) << complete << overlay.selection
                      << qint64(overlay.lines.size());
            for (const auto& line : overlay.lines) {
                extension << line.text << line.confidence << line.quad
                          << quint8(line.direction == ScreenshotOcrTextDirection::Vertical)
                          << line.paragraph << line.sourceLineQuads << line.sourceLineIndices;
            }
            const auto decoded = ScreenshotPinnedWindow::decodeRecognitionSnapshot(payload);
            require(decoded.translatedText &&
                        decoded.translatedText->lines.size() == overlay.lines.size() &&
                        decoded.translatedText->lines.first().text == overlay.lines.first().text &&
                        decoded.translatedText->lines.last().hasTranslationOutput() == complete,
                    "only complete legacy overlays guarantee output on every line");
        }
        stream << quint32(0x53535452) << quint8(1)
               << QStringList{QStringLiteral("translated"), QStringLiteral("source 1")};
    }
    require(partialRecord.recognitionVisible && partialRecord.translationVisible &&
                !partialRecord.recognitionResults.isEmpty(),
            "a translating pin must persist the visible partial overlay");
    auto* canvas = pinned->findChild<SnowCanvasWidget*>();
    require(canvas != nullptr, "find pinned canvas for wheel zoom");
    const QSize beforeZoom = pinned->currentNativeGeometry().size();
    const QPoint zoomPosition = canvas->rect().center();
    QWheelEvent zoom(QPointF(zoomPosition), QPointF(canvas->mapToGlobal(zoomPosition)), QPoint(),
                     QPoint(0, 120), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QCoreApplication::sendEvent(canvas, &zoom);
    waitUntil([&]() { return pinned->currentNativeGeometry().size() != beforeZoom; },
              "pinned translation should remain zoomable during streaming");
    QContextMenuEvent rotationMenuEvent(QContextMenuEvent::Keyboard, QPoint(8, 8),
                                        pinned->mapToGlobal(QPoint(8, 8)));
    QCoreApplication::sendEvent(pinned, &rotationMenuEvent);
    auto* rotationMenu = pinned->findChild<adqt::widgets::AdContextMenu*>(
        QStringLiteral("screenshotPinnedContextMenu"));
    auto* processAction =
        pinned->findChild<QAction*>(QStringLiteral("screenshotPinnedProcessImageMenu"));
    require(rotationMenu != nullptr && processAction != nullptr && processAction->menu() != nullptr,
            "open the pinned image-processing menu");
    require(QMetaObject::invokeMethod(processAction->menu(), "aboutToShow", Qt::DirectConnection),
            "populate the lazy pinned image-processing menu");
    auto* rotate =
        pinned->findChild<QAction*>(QStringLiteral("screenshotPinnedRotateClockwiseAction"));
    require(rotate != nullptr, "find pinned rotation action");
    rotate->trigger();
    rotationMenu->dismissPopup();
    QCoreApplication::processEvents();
    pinned->resize(pinned->width() + 20, pinned->height() + 10);
    QCoreApplication::processEvents();
    const auto rotatedItems = ocrGlyphItems(layer);
    server.delta(0, QStringLiteral(" after rotation"));
    server.delta(1, QStringLiteral("vertical result"));
    waitUntil([&]() { return controller->textDraft().contains(QStringLiteral("vertical result")); },
              "streaming should continue through pinned rotation and resize");
    require(ocrGlyphItems(layer) == rotatedItems &&
                controller->recognitionClipboardMimeData()->text() ==
                    QStringLiteral("translated after rotation\nvertical result") &&
                seed.source->lines[0].text == QStringLiteral("source 0"),
            "zoomed, rotated and resized pins must retain text mapping and immutable source OCR");
    {
        const QSignalBlocker timerBlocked(translationUpdateTimer(*controller));
        server.delta(1, QStringLiteral(" queued for save"));
        waitUntil(
            [&] { return controller->textDraft().endsWith(QStringLiteral("queued for save")); },
            "receive a translation delta while the display is still queued");
        const auto displayed = [&] {
            return content->imageSnapshot(background, config.canvasSourceRect, {}, {}, true);
        };
        const auto before = displayed();
        require(before && before->lines[1].text == QStringLiteral("vertical result"),
                "the displayed pin still contains the previous text");
        const auto output =
            controller->imageExportSnapshot(background, config.canvasSourceRect, {}, {});
        require(output && output->lines[1].text == QStringLiteral("vertical result") &&
                    displayed()->lines[1].text == QStringLiteral("vertical result"),
                "image output freezes the visible translation while a later delta is queued");
        const auto artifact = pinned->fileSaveArtifact();
        const auto after = displayed();
        require(artifact && after &&
                    after->lines[1].text == QStringLiteral("vertical result queued for save"),
                "the legacy viewport source publishes the queued translation");
    }
    server.finish(0);
    server.finish(1);
    waitUntil([&]() { return server.disconnected(0) && server.disconnected(1); },
              "finish pinned streams");
    pinned->close();
    waitUntil([&]() { return guarded.isNull(); },
              "closing the pin should release its translation owner");
    config.tableRecognition = nullptr;
    configureTranslation(false);
    auto sourceViewRecord = partialRecord;
    for (const int scenario : {0, 1, 2, 3, 4}) {
        const bool visible = scenario != 2;
        const bool translated = scenario != 3;
        config.restorePersistentState = scenario != 0;
        config.recognitionResults = scenario == 0 ? partialResults : ScreenshotRecognitionResults{};
        config.recognitionVisible = visible;
        config.translationVisible = translated;
        config.persistedRecognitionResults =
            scenario == 3 ? sourceViewRecord.recognitionResults : partialRecord.recognitionResults;
        if (scenario == 4) {
            config.persistedRecognitionResults = legacyPayload;
        }
        config.persistedRecognitionVisible =
            scenario == 3 ? sourceViewRecord.recognitionVisible : visible;
        config.persistedTranslationVisible =
            scenario == 3 ? sourceViewRecord.translationVisible : visible && translated;
        config.persistedTextType =
            scenario == 3 ? sourceViewRecord.textType : partialRecord.textType;
        auto* restored = new ScreenshotPinnedWindow;
        QPointer<ScreenshotPinnedWindow> restoredGuard(restored);
        require(restored->present(config), "recreate a saved translation pin");
        auto* session = restored->findChild<ScreenshotRecognitionSessionController*>();
        waitUntil([&]() { return session->hasTextResult(); }, "restore cached translated text");
        require(session->active() == visible &&
                    restored->persistenceSnapshot().recognitionVisible == visible &&
                    session->originalImageTranslationActive() == (visible && translated) &&
                    restored->persistenceSnapshot().translationVisible == (visible && translated),
                "saved overlay visibility must survive recreation");
        require(session->cachedRecognitionResults().text->presentation->lines[0].text ==
                        QStringLiteral("source 0") &&
                    session->recognitionResultsSnapshot().translatedText->lines[0].text ==
                        QStringLiteral("translated"),
                "restoration must retain separate original OCR and frozen partial translation");
        const auto restoredResults = session->recognitionResultsSnapshot();
        require(!restoredResults.translatedTextComplete &&
                    session->cachedCompletedTranslationText().isEmpty(),
                "restored partial and legacy overlays are available for display only");
        for (int index = 0; index < restoredResults.translatedText->lines.size(); ++index) {
            const auto& line = restoredResults.translatedText->lines[index];
            require(line.fontSizeCapRatio &&
                        renderedFontSize(line) <=
                            renderedFontSize(restoredResults.text->presentation->lines[index]) +
                                0.0001,
                    "current and legacy pin payloads reconstruct bounded original font sizes");
        }
        require(restored->findChild<ScreenshotPinnedEditController*>() == nullptr,
                "initial and restored translations must keep the toolbar hidden");
        if (visible) {
            auto* restoredContent = restored->findChild<ScreenshotRecognitionWindow*>();
            // The OS clipboard handoff is asynchronous; bound the settle
            // before judging the copied payload.
            bool restoredCopied = false;
            const QString restoredExpected = translated ? QStringLiteral("translated\nsource 1")
                                                        : QStringLiteral("source 0\nsource 1");
            if (restoredContent != nullptr && restoredContent->isVisible()) {
                for (int attempt = 0; attempt < 40 && !restoredCopied; ++attempt) {
                    if (restoredContent->copyVisibleContentToClipboard() &&
                        QApplication::clipboard()->text() == restoredExpected) {
                        restoredCopied = true;
                        break;
                    }
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                    QThread::msleep(50);
                }
            }
            require(
                restoredCopied,
                "a restored translated overlay must be visible and copyable without new requests");
            if (scenario == 1) {
                QContextMenuEvent drawingMenuEvent(QContextMenuEvent::Keyboard, QPoint(8, 8),
                                                   restored->mapToGlobal(QPoint(8, 8)));
                QCoreApplication::sendEvent(restored, &drawingMenuEvent);
                auto* drawingMenu = restored->findChild<adqt::widgets::AdContextMenu*>(
                    QStringLiteral("screenshotPinnedContextMenu"));
                auto* drawingAction =
                    restored->findChild<QAction*>(QStringLiteral("screenshotPinnedDrawingAction"));
                require(drawingMenu != nullptr && drawingAction != nullptr,
                        "find the toolbar menu action");
                drawingAction->trigger();
                require(drawingAction->isChecked(),
                        "the toolbar menu action must reflect the open toolbar");
                drawingMenu->dismissPopup();
            } else {
                auto* editButton = restored->findChild<adqt::widgets::AdButton*>(
                    QStringLiteral("screenshotPinnedEditButton"));
                require(editButton != nullptr, "find the toolbar activation control");
                editButton->click();
            }
            auto* editor = restored->findChild<ScreenshotPinnedEditController*>();
            require(editor != nullptr && editor->toolbarWindow() != nullptr &&
                        editor->toolbarWindow()->isVisible() && session->active() &&
                        session->translating() == translated,
                    "opening the toolbar must preserve the active recognition presentation");
            auto* toggle = editor->toolbarWindow()->findChild<adqt::widgets::AdButton*>(
                QStringLiteral("screenshotOcrTextTranslateButton"));
            auto* editResult = editor->toolbarWindow()->findChild<adqt::widgets::AdButton*>(
                QStringLiteral("screenshotOcrTextEditButton"));
            require(toggle != nullptr && toggle->isVisible() && toggle->isEnabled() &&
                        editResult != nullptr && editResult->isVisible() && editResult->isEnabled(),
                    "the toolbar exposes Edit and Text translation immediately");
            const auto baseline = QStringLiteral("translated\nsource 1");
            const auto draft = QStringLiteral("Edited translation\nDraft second line");
            if (translated) {
                editResult->click();
                using ButtonStyle = adqt::widgets::AdButton::ButtonStyle;
                require(session->translating() && session->editing() &&
                            editResult->buttonStyle() == ButtonStyle::Solid &&
                            toggle->buttonStyle() == ButtonStyle::Solid &&
                            session->textDraft() == baseline,
                        "both toolbar controls stay active while editing the captured translation");
                session->setTextDraft(draft);
                editResult->click();
                require(session->originalImageTranslationActive() &&
                            session->recognitionClipboardMimeData()->text() == baseline,
                        "Edit restores the captured overlay and its original text");
                toggle->click();
                require(!session->translating() && session->active() &&
                            session->recognitionClipboardMimeData()->text() ==
                                QStringLiteral("source 0\nsource 1") &&
                            !restored->persistenceSnapshot().translationVisible,
                        "canceling translation must display and persist the original OCR view");
                sourceViewRecord = restored->persistenceSnapshot();
            }
            toggle->click();
            require(session->translating() && session->editing() &&
                        session->recognitionClipboardMimeData()->text() ==
                            (translated ? draft : baseline),
                    "explicit activation uses the editor default and retains the cached draft");
            editResult->click();
            require(session->originalImageTranslationActive() &&
                        session->recognitionClipboardMimeData()->text() == baseline,
                    "closing the default editor shows the cached translation on the image");
        }
        require(server.streams.size() == 2, "restoration must not restart translation");
        restored->close();
        waitUntil([&]() { return restoredGuard.isNull(); }, "close restored translation pin");
    }
    for (const bool overlay : {false, true}) {
        configureTranslation(overlay);
        for (const int invalidTranslation : {0, 1, 2}) {
            config.recognitionResults = partialResults;
            config.recognitionResults.translatedText.reset();
            if (invalidTranslation == 1) {
                config.recognitionResults.translatedText =
                    std::make_shared<ScreenshotOcrPresentation>();
            } else if (invalidTranslation == 2) {
                config.recognitionResults.translatedText =
                    std::make_shared<ScreenshotOcrPresentation>();
                config.recognitionResults.translatedText->selection =
                    partialResults.translatedText->selection;
                config.recognitionResults.translatedText->lines =
                    partialResults.translatedText->lines;
                config.recognitionResults.translatedText->lines[0].quad.translate(10, 10);
            }
            config.restorePersistentState = false;
            config.persistedRecognitionResults.clear();
            config.recognitionVisible = true;
            config.translationVisible = true;
            auto* fallback = new ScreenshotPinnedWindow;
            QPointer<ScreenshotPinnedWindow> fallbackGuard(fallback);
            require(fallback->present(config), "present a pin without valid translation data");
            auto* session = fallback->findChild<ScreenshotRecognitionSessionController*>();
            waitUntil([&]() { return session->active(); }, "display the valid source OCR fallback");
            require(session->translating() &&
                        session->originalImageTranslationActive() == overlay &&
                        session->cachedRecognitionResults().text->presentation->lines[0].text ==
                            QStringLiteral("source 0") &&
                        session->cachedRecognitionResults().text->presentation->lines[1].text ==
                            QStringLiteral("source 1") &&
                        fallback->persistenceSnapshot().recognitionVisible == overlay &&
                        fallback->persistenceSnapshot().textType ==
                            snow_shot::storage::PinnedTextType::TranslationResults,
                    "missing or invalid cached translation starts translation while retaining "
                    "source OCR");
            fallback->close();
            waitUntil([&]() { return fallbackGuard.isNull(); },
                      "close the translation fallback pin");
        }
    }
}
#endif
