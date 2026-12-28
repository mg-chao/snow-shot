#include "snow_shot/presentation/screenshotimageconversioncontroller.h"
#include "snow_shot/presentation/languagemanager.h"
#include "snow_shot/presentation/canvasstatusreadout.h"
#include "snow_shot/presentation/screenshotimageconversionpersistence.h"
#include "snow_shot/presentation/screenshotimageconversionview.h"
#include "snow_shot/presentation/screenshottoolbarlayoutmodel.h"
#include "snow_shot/presentation/screenshotrecognitionsessioncontroller.h"
#include "snow_shot/presentation/screenshotrecognitionwindow.h"
#include "snow_shot/presentation/screenshotocrtexteditingsession.h"
#include "snow_shot/presentation/screenshotocrpresentation.h"
#include "snow_shot/storage/settingsadapters.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/translation/translationservice.h"
#include "theme/theme_manager.h"
#include "widgets/modal.h"
#include "widgets/select.h"
#include "widgets/button.h"
#include "widgets/context_menu.h"
#include "widgets/input_text_edit.h"
#include "physical_key_test_support.h"
#include "translation_test_support.h"
#include "widgets/spin.h"

#include <QApplication>
#include <QAction>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QEventLoop>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTextBrowser>
#include <QTextEdit>
#include <QTextCursor>
#include <QTimer>
#include <QScopeGuard>
#include <QDir>
#include <QFontDatabase>
#include <QMimeData>
#include <QScrollBar>
#include <QScreen>
#include <QKeyEvent>
#include <QKeySequence>
#include <QMouseEvent>
#include <QLabel>
#include <QTextDocument>
#include <QTemporaryDir>

#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <utility>

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

void until(const std::function<bool()>& predicate,
           const char* timeoutMessage = "asynchronous conversion test timed out") {
    if (predicate()) {
        return;
    }
    QEventLoop loop;
    QTimer poll;
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&poll, &QTimer::timeout, &loop, [&]() {
        if (predicate()) {
            loop.quit();
        }
    });
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    poll.start(5);
    timeout.start(5000);
    loop.exec();
    require(predicate(), timeoutMessage);
}

class ConversionServer final : public QTcpServer {
  public:
    ConversionServer() {
        require(listen(QHostAddress::LocalHost), "vision fixture listens");
        connect(this, &QTcpServer::newConnection, this, [this]() {
            auto* socket = nextPendingConnection();
            auto buffer = std::make_shared<QByteArray>();
            connect(socket, &QTcpSocket::readyRead, this, [this, socket, buffer]() {
                *buffer += socket->readAll();
                const auto end = buffer->indexOf("\r\n\r\n");
                if (end < 0 || socket->property("answered").toBool()) {
                    return;
                }
                qsizetype size = 0;
                for (const auto& line : buffer->left(end).split('\n')) {
                    if (line.toLower().startsWith("content-length:")) {
                        size = line.mid(line.indexOf(':') + 1).trimmed().toLongLong();
                    }
                }
                if (buffer->size() < end + 4 + size) {
                    return;
                }
                socket->setProperty("answered", true);
                if (buffer->startsWith("GET ")) {
                    ++modelRequests;
                    if (holdModels) {
                        heldModels = socket;
                        return;
                    }
                    respondWithModels(socket);
                } else {
                    requests.push_back(QJsonDocument::fromJson(buffer->mid(end + 4)).object());
                    if (hold) {
                        held = socket;
                        socket->write("HTTP/1.1 200 OK\r\nContent-Type: "
                                      "text/event-stream\r\nConnection: close\r\n\r\n");
                        socket->write(frame(QStringLiteral("# Partial")));
                        socket->flush();
                    } else {
                        respond(socket, frame(source) + "data: [DONE]\n\n", "text/event-stream");
                    }
                }
            });
        });
        for (const QString& id :
             {QStringLiteral("text"), QStringLiteral("vision-a"), QStringLiteral("vision-b")}) {
            models.push_back(
                QJsonObject{{QStringLiteral("model"), id},
                            {QStringLiteral("name"), id},
                            {QStringLiteral("supports_vision"), id != QStringLiteral("text")}});
        }
    }
    QString url() const {
        return QStringLiteral("http://127.0.0.1:%1").arg(serverPort());
    }
    void respondWithModels(QTcpSocket* socket) const {
        respond(socket,
                QJsonDocument(
                    QJsonObject{{QStringLiteral("code"), 0}, {QStringLiteral("data"), models}})
                    .toJson(QJsonDocument::Compact),
                "application/json");
    }
    static QByteArray frame(const QString& source) {
        const QJsonObject delta{{QStringLiteral("content"), source}};
        const QJsonArray choices{QJsonObject{{QStringLiteral("delta"), delta}}};
        return "data: " +
               QJsonDocument(QJsonObject{{QStringLiteral("choices"), choices}})
                   .toJson(QJsonDocument::Compact) +
               "\n\n";
    }
    static void respond(QTcpSocket* socket, const QByteArray& body, const QByteArray& type) {
        socket->write("HTTP/1.1 200 OK\r\nContent-Type: " + type + "\r\nContent-Length: " +
                      QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
        socket->disconnectFromHost();
    }
    int modelRequests = 0;
    QVector<QJsonObject> requests;
    QJsonArray models;
    QString source = QStringLiteral("# Hello\n\n| Name | Value |\n| --- | --- |\n| Item | 42 |\n");
    bool hold = false;
    bool holdModels = false;
    QPointer<QTcpSocket> held;
    QPointer<QTcpSocket> heldModels;
};

QImage sampleImage() {
    QImage image(240, 120, QImage::Format_RGBA8888);
    image.fill(Qt::white);
    return image;
}

void conversionAiModelMigrationPreservesHistoricalOutput(const QString& legacy) {
    using Controller = ScreenshotImageConversionController;
    using Format = SnowShotImageConversionFormat;
    const snow_shot::storage::ScreenshotImageConversionSettings settings;
    const QString previous = settings.visionModel();
    const auto restore = qScopeGuard([&] { settings.setVisionModel(previous); });
    require(settings.setVisionModel(legacy), "save legacy conversion selection");
    ConversionServer server;
    server.models = QJsonArray{QJsonObject{{QStringLiteral("model"), legacy},
                                           {QStringLiteral("name"), QStringLiteral("Legacy")},
                                           {QStringLiteral("supports_vision"), true}}};
    SnowShotApiClient api(server.url());
    Controller controller;
    controller.setProvider(&api);
    controller.activate(QStringLiteral("historical-ai"), sampleImage(), Format::Markdown);
    until([&] { return controller.state() == Controller::State::Completed; });
    require(settings.visionModel() == legacy, "older catalog preserves conversion preference");
    const QString original = controller.source();
    const auto expert = QStringLiteral("expert-model");
    server.models = QJsonArray{QJsonObject{{QStringLiteral("model"), QStringLiteral("ai-model")},
                                           {QStringLiteral("name"), QStringLiteral("Fast Model")},
                                           {QStringLiteral("supports_vision"), true}},
                               QJsonObject{{QStringLiteral("model"), expert},
                                           {QStringLiteral("name"), QStringLiteral("Expert Model")},
                                           {QStringLiteral("supports_vision"), true}}};
    bool completed = false;
    const auto catalogToken = api.fetchChatModels(QLocale().name(), &controller, [&](auto result) {
        require(result.succeeded(), "load the Fast and Expert conversion catalog");
        completed = true;
    });
    require(catalogToken != 0, "conversion catalog refresh starts");
    until([&] { return completed; });
    require(settings.visionModel() == QStringLiteral("ai-model") &&
                controller.source() == original &&
                controller.entries(QStringLiteral("historical-ai")).first().model == legacy &&
                server.requests.size() == 1,
            "catalog migration preserves historical output and its model identity");
    controller.deactivate();
    controller.activate(QStringLiteral("historical-ai"), sampleImage(), Format::Markdown);
    require(controller.state() == Controller::State::Completed && controller.source() == original &&
                controller.activeModel() == legacy && server.requests.size() == 1,
            "reopening a migrated conversion restores its historical identity without uploading");
    Controller restored;
    restored.seed(QStringLiteral("historical-ai"),
                  controller.entries(QStringLiteral("historical-ai")));
    restored.activate(QStringLiteral("historical-ai"), sampleImage(), Format::Markdown);
    require(restored.state() == Controller::State::Completed && restored.source() == original &&
                restored.activeModel() == legacy,
            "migrated conversions restore historical output offline without a catalog");
    controller.activate(QStringLiteral("future-ai"), sampleImage(), Format::Html);
    until([&] { return controller.state() == Controller::State::Completed; });
    require(server.requests.last().value(QStringLiteral("model")) == QStringLiteral("ai-model"),
            "future conversion uses Fast Model");
    controller.activate(QStringLiteral("historical-ai"), sampleImage(), Format::Markdown);
    server.source = QStringLiteral("# Refreshed");
    controller.retry();
    until([&] { return controller.state() == Controller::State::Completed; });
    require(controller.activeModel() == QStringLiteral("ai-model") &&
                controller.source() == server.source && server.requests.size() == 3 &&
                server.requests.last().value(QStringLiteral("model")) == QStringLiteral("ai-model"),
            "explicit retry refreshes a historical result using the migrated model");
    controller.deactivate();
    const auto historical = controller.entries(QStringLiteral("historical-ai"));
    controller.seed(QStringLiteral("historical-ai"), {historical.last(), historical.first()});
    controller.activate(QStringLiteral("historical-ai"), sampleImage(), Format::Markdown);
    require(controller.activeModel() == QStringLiteral("ai-model") &&
                controller.source() == server.source && server.requests.size() == 3,
            "an exact canonical cache entry takes precedence over a more recent legacy result");
    require(settings.setVisionModel(expert), "explicitly select Expert for conversion");
    controller.activate(QStringLiteral("expert-image"), sampleImage(), Format::Markdown);
    until([&] { return controller.state() == Controller::State::Completed; });
    require(controller.activeModel() == expert && settings.visionModel() == expert &&
                server.requests.size() == 4 &&
                server.requests.last().value(QStringLiteral("model")) == expert,
            "image conversion sends and retains the explicitly selected Expert Model");
}

void expertConversionRequiresAnExplicitSelection() {
    using Controller = ScreenshotImageConversionController;
    using Format = SnowShotImageConversionFormat;
    const snow_shot::storage::ScreenshotImageConversionSettings settings;
    const QString previousModel = settings.visionModel();
    const auto restore = qScopeGuard([&] { settings.setVisionModel(previousModel); });
    require(settings.setVisionModel({}), "clear the saved model");

    ConversionServer server;
    const auto expert = QStringLiteral("expert-model");
    const auto fast = QStringLiteral("ai-model");
    const QJsonObject expertEntry{{QStringLiteral("model"), expert},
                                  {QStringLiteral("name"), QStringLiteral("Expert Model")},
                                  {QStringLiteral("supports_vision"), true}};
    server.models =
        QJsonArray{expertEntry, QJsonObject{{QStringLiteral("model"), fast},
                                            {QStringLiteral("name"), QStringLiteral("Fast Model")},
                                            {QStringLiteral("supports_vision"), true}}};
    SnowShotApiClient api(server.url());
    Controller controller;
    controller.setProvider(&api);
    controller.activate(QStringLiteral("first-conversion"), sampleImage(), Format::Markdown);
    until([&] { return controller.state() == Controller::State::Completed; });
    require(settings.visionModel() == fast && server.requests.size() == 1 &&
                server.requests.last().value(QStringLiteral("model")) == fast,
            "the first conversion picks Fast even when Expert leads the catalog");

    server.models = QJsonArray{expertEntry};
    require(settings.setVisionModel({}), "clear the automatically chosen Fast model");
    controller.retry();
    until([&] { return controller.state() == Controller::State::Failed; });
    require(settings.visionModel().isEmpty() && server.requests.size() == 1 &&
                api.fallbackModel(true).isEmpty() && api.builtInVisionModel().isEmpty(),
            "an Expert-only catalog does not submit a conversion or resolve an implicit default");

    controller.selectVisionModel(expert);
    until([&] { return controller.state() == Controller::State::Completed; });
    require(settings.visionModel() == expert && server.requests.size() == 2 &&
                server.requests.last().value(QStringLiteral("model")) == expert,
            "the explicit Expert choice is saved and sent");
}

void conversionNotificationsAllowOwnerDeletion() {
    using Controller = ScreenshotImageConversionController;
    using State = Controller::State;
    using Format = SnowShotImageConversionFormat;
    for (int scenario = 0; scenario < 6; ++scenario) {
        ConversionServer server;
        SnowShotApiClient api(server.url());
        auto* controller = new Controller;
        QPointer<Controller> lifetime(controller);
        if (scenario >= 3)
            controller->setProvider(&api);
        int changes = 0;
        int results = 0;
        QObject::connect(controller, &Controller::resultsChanged, QCoreApplication::instance(),
                         [&] {
                             ++results;
                             if (scenario == 1)
                                 delete controller;
                         });
        QObject::connect(controller, &Controller::changed, QCoreApplication::instance(), [&] {
            ++changes;
            const State state = controller->state();
            if (scenario <= 2 || (scenario == 3 && state == State::LoadingModels) ||
                (scenario == 4 && state == State::Converting) ||
                (scenario == 5 && state == State::Completed)) {
                if (scenario == 0)
                    require(controller->entries(QStringLiteral("retired")).isEmpty(),
                            "invalidation commits cache retirement before publishing");
                delete controller;
            }
        });
        if (scenario == 0) {
            controller->seed(
                QStringLiteral("retired"),
                {{Format::Markdown, QStringLiteral("vision-a"), QStringLiteral("old")}});
            controller->invalidate();
        } else if (scenario == 1) {
            controller->setProvider(&api);
        } else {
            controller->activate(QStringLiteral("delete-conversion"), sampleImage(),
                                 Format::Markdown);
        }
        until([&] { return lifetime.isNull(); });
        require(scenario == 1 ? results == 1 : results == 0,
                "deleted conversion stops remaining result publications");
        if (scenario <= 3)
            require(server.modelRequests == 0 && server.requests.isEmpty(),
                    "deleted conversion starts no additional request");
        if (scenario == 4)
            require(server.requests.isEmpty(),
                    "converting observer cancels before image streaming");
        if (scenario == 0 || scenario == 2)
            require(changes == 1, "conversion teardown publishes no new state");
    }
}

void conversionProviderBindingsSurviveNotificationReentry() {
    using Controller = ScreenshotImageConversionController;
    using Format = SnowShotImageConversionFormat;
    const snow_shot::storage::ScreenshotImageConversionSettings settings;
    const QString previousModel = settings.visionModel();
    const auto restoreModel = qScopeGuard([&] { settings.setVisionModel(previousModel); });
    for (int scenario = 0; scenario < 3; ++scenario) {
        ConversionServer server;
        auto api = std::make_unique<SnowShotApiClient>(server.url());
        Controller controller;
        require(settings.setVisionModel(QStringLiteral("vision-a")),
                "select the test vision model");
        bool reentered = false;
        QObject::connect(&controller, &Controller::resultsChanged, &controller, [&] {
            if (std::exchange(reentered, true))
                return;
            if (scenario == 0)
                controller.deactivate();
            else if (scenario == 1)
                controller.invalidate();
            else
                controller.activate(QStringLiteral("nested"), sampleImage(), Format::Markdown);
            controller.setProvider(api.get());
        });
        controller.setProvider(api.get());
        require(reentered, "provider publication permits a nested conversion reset or start");
        if (scenario != 2)
            controller.activate(QStringLiteral("after-reset"), sampleImage(), Format::Markdown);
        require(controller.state() == Controller::State::LoadingModels,
                "a bound provider can begin model discovery after reentry");
        api.reset();
        require(!controller.busy() && controller.state() == Controller::State::Failed &&
                    !controller.error().isEmpty(),
                "provider retirement settles conversions even when binding observers reset work");
    }

    for (bool custom : {false, true}) {
        ConversionServer server;
        ConversionServer replacement;
        SnowShotApiClient api(server.url());
        snow_shot::CustomAiModelConfiguration model{
            QStringLiteral("4dcf0d8e-f0d0-4c6e-bc06-7f99547b91c0"),
            QStringLiteral("Test vision"),
            server.url() + QStringLiteral("/v1"),
            {},
            QStringLiteral("local-vision"),
            true};
        if (custom)
            api.setCustomModels({model});
        require(settings.setVisionModel(custom ? model.selectionId() : QStringLiteral("vision-a")),
                "select the provider invalidation fixture");
        Controller controller;
        bool reset = false;
        QObject::connect(&controller, &Controller::resultsChanged, &controller, [&] {
            if (!std::exchange(reset, true))
                controller.deactivate();
        });
        controller.setProvider(&api);
        controller.activate(QStringLiteral("provider-event"), sampleImage(), Format::Markdown);
        require(controller.busy(), "provider invalidation begins with active conversion work");
        if (custom) {
            model.model = QStringLiteral("replacement-model");
            api.setCustomModels({model});
        } else {
            require(api.setBaseUrl(replacement.url()), "change the bound server");
        }
        require(controller.state() == Controller::State::Failed && !controller.busy() &&
                    controller.source().isEmpty(),
                "bound server and custom-model changes invalidate work after a nested reset");
    }
}

void conversionProviderReplacementKeepsOnlyCurrentBindings() {
    using Controller = ScreenshotImageConversionController;
    using Format = SnowShotImageConversionFormat;
    const snow_shot::storage::ScreenshotImageConversionSettings settings;
    const QString previousModel = settings.visionModel();
    const auto restoreModel = qScopeGuard([&] { settings.setVisionModel(previousModel); });
    require(settings.setVisionModel(QStringLiteral("vision-a")),
            "select the provider replacement model");
    {
        ConversionServer server;
        auto original = std::make_unique<SnowShotApiClient>(server.url());
        auto replacement = std::make_unique<SnowShotApiClient>(server.url());
        Controller controller;
        bool replaced = false;
        QObject::connect(&controller, &Controller::resultsChanged, &controller, [&] {
            if (!std::exchange(replaced, true))
                controller.setProvider(replacement.get());
        });
        controller.setProvider(original.get());
        require(replaced, "a nested provider replacement is accepted");
        original.reset();
        controller.activate(QStringLiteral("current-provider"), sampleImage(), Format::Markdown);
        require(controller.state() == Controller::State::LoadingModels,
                "the latest provider remains usable after the retired provider is destroyed");
        replacement.reset();
        require(controller.state() == Controller::State::Failed && !controller.busy(),
                "only the latest binding supplies provider retirement notifications");
    }

    ConversionServer server;
    auto api = std::make_unique<SnowShotApiClient>(server.url());
    Controller controller;
    ScreenshotImageConversionEntry entry{Format::Markdown, QStringLiteral("vision-a"),
                                         QStringLiteral("# Cached")};
    entry.modelFingerprint = api->modelFingerprint(entry.model);
    controller.seed(QStringLiteral("restored"), {entry});
    controller.activate(QStringLiteral("restored"), sampleImage(), Format::Markdown);
    QObject::connect(&controller, &Controller::changed, &controller, [&] { api.reset(); });
    controller.setProvider(api.get());
    require(!api && controller.state() == Controller::State::Completed && !controller.busy(),
            "cached-result publication safely permits bound-provider destruction");
}

void sourceCopyCancelsConversion() {
    using Session = ScreenshotRecognitionSessionController;
    const snow_shot::storage::ScreenshotImageConversionSettings settings;
    const auto previous = settings.visionModel();
    const auto restore = qScopeGuard([&] { settings.setVisionModel(previous); });
    require(settings.setVisionModel(QStringLiteral("vision-a")), "choose the fixture model");
    for (const bool streaming : {false, true}) {
        ConversionServer server;
        server.hold = streaming;
        server.holdModels = !streaming;
        SnowShotApiClient api(server.url());
        Session session(nullptr, nullptr, &api, {});
        session.setTarget({QStringLiteral("switch-to-ocr"), sampleImage(), QRectF(0, 0, 240, 120)});
        const auto mode = streaming ? Session::Mode::Markdown : Session::Mode::Html;
        session.activate(mode);
        until([&] { return streaming ? !server.held.isNull() : !server.heldModels.isNull(); });
        require(session.busy(mode), "conversion is waiting for models or streaming content");
        session.detachForCopy(
            ScreenshotRecognitionCopy::SourceText, false,
            ScreenshotClipboardService::reservePublication(QApplication::clipboard()));
        require(!session.busy(), "switching to OCR retires the outgoing conversion");
    }
}

void detachedConversionKeepsRequestedModel() {
    using Session = ScreenshotRecognitionSessionController;
    const snow_shot::storage::ScreenshotImageConversionSettings settings;
    const snow_shot::storage::ApiConfigurationSettings apiSettings;
    const auto previous = settings.visionModel();
    const auto previousModels = apiSettings.customModels();
    const auto restore = qScopeGuard([&] {
        apiSettings.setCustomModels(previousModels);
        settings.setVisionModel(previous);
    });
    ConversionServer other;
    const snow_shot::CustomAiModelConfiguration custom{
        QUuid::createUuid().toString(QUuid::WithoutBraces),
        QStringLiteral("Other provider"),
        other.url() + QStringLiteral("/v1"),
        {},
        QStringLiteral("other-vision"),
        true};
    require(apiSettings.setCustomModels({custom}), "configure a second vision provider");

    enum class Scenario { Explicit, Default, Removed, OtherProviderEdited };
    for (const auto scenario : {Scenario::Explicit, Scenario::Default, Scenario::Removed,
                                Scenario::OtherProviderEdited}) {
        const bool useDefault = scenario == Scenario::Default;
        const QString requested = useDefault ? QString{} : QStringLiteral("vision-b");
        require(settings.setVisionModel(requested), "choose the original conversion model");
        ConversionServer server;
        if (useDefault)
            server.source = QStringLiteral("<p>Original image</p>");
        server.holdModels = true;
        SnowShotApiClient api(server.url());
        Session session(nullptr, nullptr, &api, {});
        session.setTarget({QStringLiteral("pending-copy"), sampleImage(), QRectF(0, 0, 240, 120)});
        session.activate(useDefault ? Session::Mode::Html : Session::Mode::Markdown);
        until([&] { return !server.heldModels.isNull(); });
        session.detachForCopy(
            ScreenshotRecognitionCopy::Result, false,
            ScreenshotClipboardService::reservePublication(QApplication::clipboard()));
        bool finished = false;
        session.prepareBackgroundCopy([&](auto mime, const QString& error) {
            require(!finished, "complete the detached conversion once");
            if (scenario == Scenario::Removed)
                require(!mime && !error.isEmpty(), "report an unavailable provider");
            else
                require(mime && error.isEmpty(), "deliver the original conversion");
            finished = true;
        });
        require(settings.setVisionModel(custom.selectionId()) &&
                    api.isCustomModel(custom.selectionId()),
                "a later capture selects the other provider");
        if (scenario == Scenario::Removed) {
            // The returned catalog will also include the configured custom model.
            server.models = QJsonArray{server.models.first()};
        } else if (scenario == Scenario::OtherProviderEdited) {
            auto updated = custom;
            updated.model = QStringLiteral("updated-vision");
            api.setCustomModels({updated});
        }
        server.respondWithModels(server.heldModels);
        until([&] { return finished; });
        require(
            other.requests.isEmpty() && settings.visionModel() == custom.selectionId(),
            "the old image stays with its provider and the newer preference survives discovery");
        if (scenario == Scenario::Removed) {
            require(server.requests.isEmpty(), "a removed vision provider receives no upload");
        } else {
            const QString expected = useDefault ? QStringLiteral("vision-a") : requested;
            require(server.requests.size() == 1 &&
                        server.requests.first().value(QStringLiteral("model")) == expected,
                    "the detached conversion resolves its original model");
        }
    }
}

void sessionNotificationsAllowOwnerDeletion() {
    using Session = ScreenshotRecognitionSessionController;
    for (int scenario = 0; scenario < 9; ++scenario) {
        ConversionServer server;
        SnowShotApiClient api(server.url());
        ScreenshotRecognitionSessionActions actions;
        actions.ensureContent = []() -> ScreenshotRecognitionWindow* { return nullptr; };
        auto* session = new Session(nullptr, nullptr, &api, actions);
        QPointer<Session> lifetime(session);
        session->setTarget(
            {QStringLiteral("session-delete"), sampleImage(), QRectF(0, 0, 240, 120)});
        if (scenario != 0 && scenario != 7)
            session->activate(Session::Mode::Markdown);
        int notifications = 0;
        QObject::connect(session, &Session::workflowStateChanged, QCoreApplication::instance(),
                         [&] {
                             if (scenario == 7 && !session->busy(Session::Mode::Markdown))
                                 return;
                             ++notifications;
                             delete session;
                         });
        if (scenario == 0 || scenario == 7)
            session->activate(Session::Mode::Markdown);
        else if (scenario == 1)
            session->deactivate();
        else if (scenario == 2)
            session->invalidate();
        else if (scenario == 3)
            session->setTarget(
                {QStringLiteral("replacement"), sampleImage(), QRectF(0, 0, 240, 120)});
        else if (scenario == 4)
            session->cancelWorkflow();
        else if (scenario == 5)
            session->synchronizeUiState();
        else if (scenario == 6) {
            ScreenshotRecognitionResults results;
            results.key = QStringLiteral("session-delete");
            session->seedRecognitionResults(results);
        } else
            session->activate(Session::Mode::Text);
        require(lifetime.isNull() && notifications == 1,
                "session observer deletion stops both inner and outer publishing frames");
    }

    auto document = std::make_shared<QTextDocument>();
    document->setPlainText(QStringLiteral("original"));
    ScreenshotRecognitionSessionActions actions;
    actions.ensureContent = []() -> ScreenshotRecognitionWindow* { return nullptr; };
    auto* session = new Session(nullptr, nullptr, nullptr, actions);
    QPointer<Session> lifetime(session);
    session->setTarget({QStringLiteral("editing-delete"), sampleImage(), QRectF(0, 0, 240, 120),
                        document, QStringLiteral("original")});
    session->activate(Session::Mode::Text);
    session->beginTextEditing();
    QObject::connect(session, &Session::textDraftChanged, QCoreApplication::instance(),
                     [&] { delete session; });
    session->setTextDraft(QStringLiteral("edited"));
    require(lifetime.isNull(), "document edit retains its editing owner while session retires");
}

void recognitionCallbacksRetainOwnedStateDuringRetirement() {
    using Session = ScreenshotRecognitionSessionController;
    for (bool deleteFromFactory : {false, true}) {
        Session* session = nullptr;
        bool armed = false;
        bool resumed = false;
        ScreenshotRecognitionSessionActions actions;
        auto capture = std::make_shared<int>(42);
        if (deleteFromFactory) {
            actions.ensureContent = [&, capture]() -> ScreenshotRecognitionWindow* {
                if (armed) {
                    delete session;
                    resumed = *capture == 42;
                }
                return nullptr;
            };
        } else {
            actions.setRecognitionProgress = [&, capture](const auto&) {
                if (armed) {
                    delete session;
                    resumed = *capture == 42;
                }
            };
        }
        capture.reset();
        session = new Session(nullptr, nullptr, nullptr, std::move(actions));
        QPointer<Session> lifetime(session);
        session->setTarget(
            {QStringLiteral("callback-delete"), sampleImage(), QRectF(0, 0, 240, 120)});
        armed = true;
        session->activate(Session::Mode::Text);
        require(lifetime.isNull() && resumed,
                "UI callback retains its captures until the retiring owner's callback returns");
    }

    for (bool conversion : {false, true}) {
        QObject* owner = conversion
                             ? static_cast<QObject*>(new ScreenshotImageConversionController)
                             : static_cast<QObject*>(new Session(nullptr, nullptr, nullptr, {}));
        auto* first = new QObject(owner);
        QPointer<QObject> second = new QObject(owner);
        QObject::connect(first, &QObject::destroyed, QCoreApplication::instance(),
                         [&] { delete second.data(); });
        delete owner;
        require(second.isNull(), "child retirement tolerates observers retiring later siblings");
    }
}

void recognitionPublicationCallbacksAllowRetirement() {
    using Session = ScreenshotRecognitionSessionController;
    for (const bool publishModels : {false, true}) {
        Session* session = nullptr;
        bool armed = false;
        bool resumed = false;
        int notifications = 0;
        ScreenshotRecognitionSessionActions actions;
        auto capture = std::make_shared<int>(42);
        const std::weak_ptr<int> weakCapture = capture;
        std::function<void()> retire = [&, capture] {
            if (!armed)
                return;
            ++notifications;
            delete session;
            require(!weakCapture.expired(), "the active publication must retain its callback");
            resumed = *capture == 42;
        };
        if (publishModels) {
            actions.setRecognitionModelState = [retire](int, const auto&) { retire(); };
        } else {
            actions.showStatus = [retire](const QString& message, bool error) {
                const QString expected = message;
                retire();
                require(error && !message.isEmpty() && message == expected,
                        "status text must remain valid after its controller retires");
            };
        }
        retire = {};
        capture.reset();
        ConversionServer server;
        SnowShotApiClient api(server.url());
        session = new Session(nullptr, nullptr, &api, std::move(actions));
        QPointer<Session> lifetime(session);
        armed = true;
        if (publishModels)
            api.chatModelsChanged();
        else
            session->activate(Session::Mode::Text);
        require(!lifetime && notifications == 1 && resumed && weakCapture.expired(),
                "publication callbacks retain their payload and stop after owner retirement");
    }
}

void recognitionEditorsRetainDisplayedDocumentOwners() {
    using Editing = ScreenshotOcrTextEditingSession;
    for (bool latex : {false, true}) {
        auto window =
            std::make_unique<ScreenshotRecognitionWindow>(ScreenshotRecognitionWindowActions{});
        auto owner = std::make_shared<Editing>(QStringLiteral("retained source"), latex);
        std::weak_ptr<Editing> weakOwner = owner;
        QPointer<QTextDocument> document(owner->document());
        auto binding = std::shared_ptr<QTextDocument>(owner, owner->document());
        if (latex) {
            window->showLatexEditor(std::move(binding), [weakOwner] {
                const auto current = weakOwner.lock();
                return current ? current->text() : QString();
            });
        } else {
            window->showTextEditor(std::move(binding));
        }
        owner.reset();
        auto* editor = window->findChild<QTextEdit*>(QStringLiteral("screenshotOcrEditor"));
        require(editor && !weakOwner.expired() && editor->document() == document &&
                    editor->toPlainText() == QStringLiteral("retained source"),
                "recognition editor keeps its document owner while displaying borrowed content");
        if (latex) {
            window->showLatexEditor(nullptr);
            window->showLatexEditor(document.data());
            window->clearLatexPreview();
        } else {
            window->showTextEditor(nullptr);
            window->showTextEditor(document.data());
        }
        require(!weakOwner.expired() && editor->document() == document,
                "null and same-document bindings preserve the displayed owner lease");

        bool oldDocumentDetached = false;
        auto* borrowed = document.data();
        QObject::connect(document, &QObject::destroyed, QCoreApplication::instance(),
                         [&] { oldDocumentDetached = editor->document() != borrowed; });
        auto replacement = std::make_shared<Editing>(QStringLiteral("replacement"));
        std::weak_ptr<Editing> weakReplacement = replacement;
        window->showTextEditor(std::shared_ptr<QTextDocument>(replacement, replacement->document()),
                               true, false);
        replacement.reset();
        require(weakOwner.expired() && document.isNull() && oldDocumentDetached &&
                    !weakReplacement.expired() &&
                    editor->toPlainText() == QStringLiteral("replacement"),
                "document swaps detach the old document before releasing its owner");
        window->hideTextEditor();
        require(weakReplacement.expired(), "clearing the editor releases its displayed owner");

        auto finalOwner = std::make_shared<Editing>(QStringLiteral("final"));
        std::weak_ptr<Editing> weakFinalOwner = finalOwner;
        QPointer<QTextDocument> finalDocument(finalOwner->document());
        window->showTextEditor(std::shared_ptr<QTextDocument>(finalOwner, finalOwner->document()));
        finalOwner.reset();
        QPointer<QTextEdit> finalEditor =
            window->findChild<QTextEdit*>(QStringLiteral("screenshotOcrEditor"));
        auto* finalBorrowed = finalDocument.data();
        bool detachedDuringDestruction = false;
        QObject::connect(finalDocument, &QObject::destroyed, QCoreApplication::instance(), [&] {
            detachedDuringDestruction = finalEditor && finalEditor->document() != finalBorrowed;
        });
        window.reset();
        require(weakFinalOwner.expired() && detachedDuringDestruction,
                "window destruction detaches the document before retiring its owner");
    }

    using Session = ScreenshotRecognitionSessionController;
    const snow_shot::storage::ScreenshotTranslationSettings settings;
    const bool priorOverlay = settings.originalImageTranslationEnabled();
    require(settings.setOriginalImageTranslationEnabled(false),
            "use an editable translation for owner-retention coverage");
    const auto restoreOverlay = qScopeGuard([&] {
        require(settings.setOriginalImageTranslationEnabled(priorOverlay),
                "restore translation display settings");
    });
    for (int mode = 0; mode < 3; ++mode) {
        ScreenshotRecognitionWindow window({});
        ScreenshotRecognitionSessionActions actions;
        actions.ensureContent = [&] { return &window; };
        auto session = std::make_unique<Session>(nullptr, nullptr, nullptr, std::move(actions));
        session->setTarget(
            {QStringLiteral("displayed-owner"), sampleImage(), QRectF(0, 0, 240, 120)});
        auto presentation = std::make_shared<ScreenshotOcrPresentation>();
        presentation->lines = {{QStringLiteral("original"), 1.0, QPolygonF(QRectF(0, 0, 100, 20))}};
        presentation->prepareForRendering();
        ScreenshotRecognitionResults results;
        results.key = QStringLiteral("displayed-owner");
        results.text = ScreenshotOcrRecognitionResult{presentation};
        if (mode == 2)
            results.latex = SnowShotLatexResult{QStringLiteral("x^2"), {}, {}};
        session->seedRecognitionResults(results);
        session->activate(mode == 2 ? Session::Mode::Latex : Session::Mode::Text);
        if (mode == 0)
            session->beginTextEditing();
        else if (mode == 1)
            session->beginTextTranslation();
        auto* editor = window.findChild<QTextEdit*>(QStringLiteral("screenshotOcrEditor"));
        require(editor, "each recognition mode binds an editor document");
        QPointer<QTextDocument> document(editor->document());
        int notifications = 0;
        QObject::connect(session.get(), &Session::workflowStateChanged,
                         QCoreApplication::instance(), [&] { ++notifications; });
        session.reset();
        require(document && editor->document() == document && notifications == 0,
                "text, translation and LaTeX documents outlive silent controller retirement");
        window.hideTextEditor();
        require(document.isNull(), "retired controller documents release after editor detach");
    }

    auto borrowedDocument = std::make_shared<QTextDocument>();
    {
        ScreenshotRecognitionWindow window({});
        window.showTextEditor(borrowedDocument.get(), true);
        require(borrowedDocument.use_count() == 1,
                "borrowed document bindings do not silently acquire ownership");
        window.hideTextEditor();
    }
}

void recognitionWindowActionsRetainCapturesDuringRetirement() {
    for (bool copy : {false, true}) {
        ScreenshotRecognitionWindow* window = nullptr;
        bool resumed = false;
        auto capture = std::make_shared<int>(42);
        std::weak_ptr<int> weakCapture = capture;
        ScreenshotRecognitionWindowActions actions;
        auto retire = [&, capture] {
            // Snapshot the test's references before deleting the callback's own storage.
            auto* result = &resumed;
            auto* weak = &weakCapture;
            const auto* value = capture.get();
            delete window;
            *result = !weak->expired() && *value == 42;
        };
        if (copy)
            actions.resultCopied = std::move(retire);
        else
            actions.handleCancel = std::move(retire);
        capture.reset();
        window = new ScreenshotRecognitionWindow(std::move(actions));
        QPointer<ScreenshotRecognitionWindow> lifetime(window);
        auto presentation = std::make_shared<ScreenshotOcrPresentation>();
        presentation->lines = {
            {QStringLiteral("action copy"), 1.0, QPolygonF(QRectF(0, 0, 100, 20))}};
        presentation->prepareForRendering();
        window->setOcrPresentation(std::move(presentation));
        window->show();
        window->activateWindow();
        window->setFocus();
        QCoreApplication::processEvents();
        if (copy) {
            PhysicalKeyEvent press(QEvent::KeyPress, Qt::Key_C, Qt::ControlModifier);
            QApplication::sendEvent(window, &press);
            require(press.isAccepted() &&
                        QApplication::clipboard()->text() == QStringLiteral("action copy"),
                    "recognition Copy consumes input and publishes content before retirement");
        } else {
            PhysicalKeyEvent press(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
            QApplication::sendEvent(window, &press);
            require(press.isAccepted() && lifetime && !resumed,
                    "recognition Escape waits for the real release before cancellation");
            PhysicalKeyEvent release(QEvent::KeyRelease, Qt::Key_Escape, Qt::NoModifier);
            QApplication::sendEvent(window, &release);
            require(release.isAccepted(), "recognition Escape release consumes cancellation");
        }
        require(lifetime.isNull() && resumed && weakCapture.expired(),
                "window action captures survive synchronous retirement until handler return");
    }

    ScreenshotRecognitionWindow* window = nullptr;
    auto source = std::make_unique<QString>(QStringLiteral("copied edit payload"));
    bool payloadSurvived = false;
    ScreenshotRecognitionWindowActions editActions;
    editActions.handleTextEdited = [&](const QString& text) {
        auto* result = &payloadSurvived;
        auto* sourceOwner = &source;
        delete window;
        sourceOwner->reset();
        *result = text == QStringLiteral("copied edit payload");
    };
    window = new ScreenshotRecognitionWindow(std::move(editActions));
    QPointer<ScreenshotRecognitionWindow> editLifetime(window);
    auto document = std::make_shared<QTextDocument>();
    window->showTextEditor(document.get(), true);
    auto* editor =
        window->findChild<adqt::widgets::AdTextEdit*>(QStringLiteral("screenshotOcrEditor"));
    require(editor, "recognition text action has an editor signal source");
    editor->textEdited(*source);
    require(editLifetime.isNull() && payloadSurvived,
            "text action receives a copied payload through sender and source retirement");
}

void recognitionCopyStopsAfterClipboardRetirement() {
    int completionCalls = 0;
    ScreenshotRecognitionWindowActions actions;
    actions.resultCopied = [&] { ++completionCalls; };
    auto* window = new ScreenshotRecognitionWindow(std::move(actions));
    QPointer<ScreenshotRecognitionWindow> lifetime(window);
    auto presentation = std::make_shared<ScreenshotOcrPresentation>();
    presentation->lines = {
        {QStringLiteral("clipboard retirement"), 1.0, QPolygonF(QRectF(0, 0, 100, 20))}};
    presentation->prepareForRendering();
    window->setOcrPresentation(std::move(presentation));
    window->show();
    window->activateWindow();
    window->setFocus();
    QCoreApplication::processEvents();
    const auto connection = QObject::connect(QApplication::clipboard(), &QClipboard::dataChanged,
                                             qApp, [&] { delete lifetime.data(); });
    const auto disconnect = qScopeGuard([&] { QObject::disconnect(connection); });
    PhysicalKeyEvent press(QEvent::KeyPress, Qt::Key_C, Qt::ControlModifier);
    QApplication::sendEvent(window, &press);
    require(lifetime.isNull() && press.isAccepted() && completionCalls == 0,
            "clipboard retirement stops Copy before invoking a stale completion action");
}

void recognitionResizeConsumesRetiredEditorInput() {
    ScreenshotRecognitionWindow* window = nullptr;
    QMouseEvent* activePress = nullptr;
    ScreenshotRecognitionWindowActions actions;
    actions.selectionResizeDragModeAtGlobalPosition = [](const QPointF&) {
        return ScreenshotSelectionDragMode::All;
    };
    actions.beginSelectionResizeAtGlobalPosition = [&](const QPointF&) {
        require(activePress && activePress->isAccepted(),
                "selection resize accepts input before entering the retirement callback");
        window->hideTextEditor();
        return true;
    };
    window = new ScreenshotRecognitionWindow(std::move(actions));
    auto document = std::make_shared<QTextDocument>();
    window->showTextEditor(document.get(), true);
    window->show();
    QCoreApplication::processEvents();
    auto* editor = window->findChild<QTextEdit*>(QStringLiteral("screenshotOcrEditor"));
    require(editor, "recognition resize begins from an existing editor");
    QPointer<QWidget> viewport(editor->viewport());
    const QPointF position(5, 5);
    QMouseEvent press(QEvent::MouseButtonPress, position, position, Qt::LeftButton, Qt::LeftButton,
                      Qt::NoModifier);
    activePress = &press;
    press.ignore();
    QApplication::sendEvent(viewport.data(), &press);
    require(viewport.isNull() && press.isAccepted(),
            "selection resize consumes input before retiring the pressed editor viewport");
    QMouseEvent release(QEvent::MouseButtonRelease, position, position, Qt::LeftButton,
                        Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(window, &release);
    delete window;
}

void synchronousRecognitionCompletionAllowsOwnerDeletion() {
    using Session = ScreenshotRecognitionSessionController;
    class OcrPort final : public ScreenshotOcrRecognitionPort {
      public:
        bool returnPresentation = false;
        int recognitions = 0;
        int renders = 0;
        RequestToken recognize(ScreenshotOcrRequest request, QObject*,
                               Completion completion) override {
            ++recognitions;
            ScreenshotOcrRecognitionResult result;
            if (returnPresentation) {
                result.presentation = std::make_shared<ScreenshotOcrPresentation>();
                result.presentation->selection = request.canvasRect.toRect();
                ScreenshotOcrLine line;
                line.text = QStringLiteral("recognized");
                line.quad =
                    QPolygonF{QPointF(0, 0), QPointF(100, 0), QPointF(100, 20), QPointF(0, 20)};
                result.presentation->lines.append(line);
                result.presentation->prepareForRendering();
            } else {
                result.error = QStringLiteral("recognition failure");
            }
            completion(std::move(result));
            return 1;
        }
        RequestToken render(ScreenshotOcrRequest, QObject*, Completion completion) override {
            ++renders;
            ScreenshotOcrRecognitionResult result;
            result.error = QStringLiteral("render failure");
            completion(std::move(result));
            return 2;
        }
        void cancel(RequestToken) override {}
        bool reprioritize(RequestToken, ScreenshotOcrRequestPriority) override {
            return false;
        }
    };
    class QrPort final : public ScreenshotQrRecognitionPort {
      public:
        int recognitions = 0;
        RequestToken recognize(QImage, QObject*, Completion completion,
                               ScreenshotQrRecognitionMode) override {
            ++recognitions;
            completion({{}, QStringLiteral("QR failure"), {}});
            return 3;
        }
        void cancel(RequestToken) override {}
    };
    for (int scenario = 0; scenario < 3; ++scenario) {
        OcrPort ocr;
        ocr.returnPresentation = scenario == 1;
        QrPort qr;
        ScreenshotRecognitionSessionActions actions;
        actions.applyOcrBackgroundImage = [](std::shared_ptr<ScreenshotOcrPresentation>, QImage,
                                             QRectF) {};
        auto* session = new Session(&ocr, &qr, nullptr, std::move(actions));
        QPointer<Session> lifetime(session);
        session->setTarget({QStringLiteral("sync-delete"), sampleImage(), QRectF(0, 0, 240, 120)});
        QObject::connect(session, &Session::workflowStateChanged, QCoreApplication::instance(),
                         [&] {
                             if (scenario == 0   ? ocr.recognitions > 0
                                 : scenario == 1 ? ocr.renders > 0
                                                 : qr.recognitions > 0)
                                 delete session;
                         });
        session->activate(scenario == 2 ? Session::Mode::Qr : Session::Mode::Text);
        require(lifetime.isNull(), "synchronous recognition completion retires every caller frame");
    }
}

void conversionCacheUsesRecognitionKeys() {
    using Controller = ScreenshotImageConversionController;
    using Format = SnowShotImageConversionFormat;
    snow_shot::storage::ScreenshotImageConversionSettings().setVisionModel(
        QStringLiteral("vision-a"));
    ConversionServer server;
    SnowShotApiClient api(server.url());
    Controller controller;
    controller.setProvider(&api);
    const QString originalKey = QStringLiteral("1:0,0,240,120");
    QImage changedImage = sampleImage();
    changedImage.setPixelColor(0, 0, Qt::black);
    for (const Format format : {Format::Markdown, Format::Html}) {
        const auto before = server.requests.size();
        controller.activate(originalKey, sampleImage(), format);
        until([&]() { return controller.state() == Controller::State::Completed; });
        require(server.requests.size() == before + 1, "each format has its own completed result");
        const QString source = controller.source();
        controller.deactivate();
        controller.activate(originalKey, changedImage, format);
        require(controller.state() == Controller::State::Completed &&
                    controller.source() == source && server.requests.size() == before + 1,
                "matching recognition identity reuses output independently of pixels");
        for (const auto& key : {QStringLiteral("1:1,0,240,120"), QStringLiteral("2:0,0,240,120")}) {
            const auto requests = server.requests.size();
            controller.activate(key, sampleImage(), format);
            until([&]() { return controller.state() == Controller::State::Completed; });
            require(server.requests.size() == requests + 1,
                    "selection and capture session changes use separate cache entries");
        }
        const auto requests = server.requests.size();
        controller.activate(originalKey, changedImage, format);
        require(controller.state() == Controller::State::Completed &&
                    server.requests.size() == requests,
                "returning to a cached selection reuses its result");
        Controller restored;
        restored.seed(originalKey, controller.entries(originalKey));
        restored.activate(originalKey, changedImage, format);
        require(restored.state() == Controller::State::Completed && restored.source() == source,
                "both formats restore by recognition key without a provider");
    }
}

void conversionLifecycleAndModelSelection() {
    using Controller = ScreenshotImageConversionController;
    using Format = SnowShotImageConversionFormat;
    const snow_shot::storage::ScreenshotImageConversionSettings settings;
    settings.setVisionModel({});
    ConversionServer server;
    SnowShotApiClient api(server.url());
    Controller controller;
    controller.setProvider(&api);
    controller.activate(QStringLiteral("image-one"), sampleImage(), Format::Markdown);
    until([&]() { return controller.state() == Controller::State::Completed; });
    require(settings.visionModel() == QStringLiteral("vision-a") && server.requests.size() == 1 &&
                controller.source() == server.source,
            "first activation picks the first vision model and streams source without OCR");
    const auto saved = controller.entries(QStringLiteral("image-one"));
    controller.deactivate();
    controller.activate(QStringLiteral("image-one"), sampleImage(), Format::Markdown);
    require(controller.state() == Controller::State::Completed && server.requests.size() == 1,
            "matching completed conversion is reused without a request");
    controller.selectVisionModel(QStringLiteral("vision-b"));
    until([&]() { return controller.state() == Controller::State::Completed; });
    require(settings.visionModel() == QStringLiteral("vision-b") && server.requests.size() == 2 &&
                server.requests.last().value(QStringLiteral("model")) == QStringLiteral("vision-b"),
            "selecting another model persists the preference and reruns the conversion");
    controller.selectVisionModel(QStringLiteral("vision-a"));
    require(controller.state() == Controller::State::Completed && server.requests.size() == 2 &&
                controller.source() == saved.first().source,
            "selecting a completed model restores its result without uploading");
    settings.setVisionModel(QStringLiteral("vision-b"));
    server.source = QStringLiteral("```html\n<h1>Hello</h1>\n```");
    controller.activate(QStringLiteral("image-one"), sampleImage(), Format::Html);
    until([&]() { return controller.state() == Controller::State::Completed; });
    require(controller.source() == QStringLiteral("<h1>Hello</h1>") &&
                controller.entries(QStringLiteral("image-one")).size() == 3,
            "formats and models have independent results and only the outer fence is removed");
    server.hold = true;
    controller.activate(QStringLiteral("image-two"), sampleImage(), Format::Markdown);
    until([&]() { return controller.source() == QStringLiteral("# Partial"); });
    require(controller.entries(QStringLiteral("image-two")).isEmpty(),
            "partial output is not a completed cache entry");
    controller.deactivate();
    require(controller.state() == Controller::State::Idle && !controller.busy(),
            "deactivation cancels unfinished work");
    server.hold = false;
    controller.activate(QStringLiteral("image-three"), sampleImage(), Format::Html);
    until([&]() { return controller.state() == Controller::State::Completed; });
    require(controller.entries(QStringLiteral("image-two")).isEmpty(),
            "cancelled target has no completed cache");
    Controller restored;
    restored.seed(QStringLiteral("image-one"), saved);
    settings.setVisionModel(QStringLiteral("vision-a"));
    restored.activate(QStringLiteral("image-one"), sampleImage(), Format::Markdown);
    require(restored.state() == Controller::State::Completed,
            "persisted result restores without an API provider");
    QImage changedImage = sampleImage();
    changedImage.setPixelColor(0, 0, Qt::black);
    restored.activate(QStringLiteral("image-one"), changedImage, Format::Markdown);
    require(restored.state() == Controller::State::Completed,
            "the same recognition key reuses persisted output even when pixels differ");
    server.models = QJsonArray{server.models.first()};
    controller.retry();
    until([&]() { return controller.state() == Controller::State::Failed; });
    require(controller.error().contains(QStringLiteral("No vision models")),
            "empty vision catalog has a distinct error");
    controller.deactivate();
}

void conversionServerAndProviderIdentity() {
    using Controller = ScreenshotImageConversionController;
    using Format = SnowShotImageConversionFormat;
    const snow_shot::storage::ScreenshotImageConversionSettings settings;
    settings.setVisionModel(QStringLiteral("vision-a"));
    ConversionServer original, replacement;
    original.source = QStringLiteral("# Original server");
    replacement.source = QStringLiteral("# Replacement server");
    SnowShotApiClient api(original.url());
    Controller controller;
    controller.setProvider(&api);
    const QString key = QStringLiteral("server-identity");
    controller.activate(key, sampleImage(), Format::Markdown);
    until([&]() { return controller.state() == Controller::State::Completed; });
    const auto saved = controller.entries(key);
    require(saved.size() == 1 &&
                saved.first().modelFingerprint == api.modelFingerprint(QStringLiteral("vision-a")),
            "built-in conversion records the server identity used for its request");
    Controller restored;
    restored.setProvider(&api);
    restored.seed(key, saved);
    restored.activate(key, sampleImage(), Format::Markdown);
    require(restored.state() == Controller::State::Completed && original.requests.size() == 1,
            "matching built-in server identity permits persisted cache reuse");
    require(api.setBaseUrl(replacement.url()), "switch the built-in conversion server");
    require(controller.state() == Controller::State::Failed && controller.source().isEmpty() &&
                controller.entries(key).isEmpty() && replacement.requests.isEmpty(),
            "changing the server invalidates completed results without starting a request");
    controller.seed(key, saved);
    require(controller.entries(key).isEmpty(), "old built-in fingerprints cannot be reseeded");
    controller.activate(key, sampleImage(), Format::Markdown);
    until([&]() { return controller.state() == Controller::State::Completed; });
    require(controller.source() == replacement.source && replacement.requests.size() == 1,
            "an unchanged model ID requests a new result from the replacement server");

    replacement.hold = true;
    const QString pendingKey = QStringLiteral("server-pending");
    controller.activate(pendingKey, sampleImage(), Format::Html);
    until([&]() { return controller.source() == QStringLiteral("# Partial"); });
    const QPointer<QTcpSocket> oldSocket = replacement.held;
    require(api.setBaseUrl(original.url()), "switch the server during conversion");
    require(!controller.busy() && controller.source().isEmpty() &&
                controller.entries(pendingKey).isEmpty(),
            "a server change cancels the old stream before its content can be cached");
    until([&]() { return !oldSocket || oldSocket->state() == QAbstractSocket::UnconnectedState; },
          "the old conversion transport is aborted");
    controller.activate(pendingKey, sampleImage(), Format::Html);
    until([&]() { return controller.state() == Controller::State::Completed; });
    require(controller.source() == original.source && original.requests.size() == 2 &&
                controller.entries(pendingKey).first().modelFingerprint ==
                    api.modelFingerprint(QStringLiteral("vision-a")),
            "retry after a server change retains only the new server's result and fingerprint");

    SnowShotApiClient sameServer(original.url());
    controller.setProvider(&sameServer);
    require(controller.state() == Controller::State::Completed &&
                controller.source() == original.source && original.requests.size() == 2,
            "a replacement client for the same server can retain completed conversions");
    SnowShotApiClient otherServer(replacement.url());
    controller.setProvider(&otherServer);
    require(controller.state() == Controller::State::Failed && controller.source().isEmpty() &&
                controller.entries(pendingKey).isEmpty(),
            "a replacement provider validates all cached built-in server identities");

    Controller legacy;
    legacy.seed(key, {{Format::Markdown, QStringLiteral("vision-a"), QStringLiteral("# Legacy")}});
    legacy.activate(key, sampleImage(), Format::Markdown);
    require(legacy.state() == Controller::State::Completed,
            "legacy results without a fingerprint remain viewable offline");
    legacy.setProvider(&api);
    require(legacy.entries(key).isEmpty() && legacy.state() == Controller::State::Failed,
            "offline legacy results cannot acquire the current server's fingerprint");
}

void conversionCacheBoundsAndSeededModels() {
    using Controller = ScreenshotImageConversionController;
    using Format = SnowShotImageConversionFormat;
    const snow_shot::storage::ScreenshotImageConversionSettings settings;
    settings.setVisionModel(QStringLiteral("vision-a"));
    Controller controller;
    for (qsizetype index = 0; index < snow_shot::presentation::kMaximumImageConversionEntries;
         ++index) {
        controller.seed(QString::number(index),
                        {{Format::Markdown, QStringLiteral("vision-a"), QString::number(index)}});
    }
    controller.activate(QStringLiteral("0"), sampleImage(), Format::Markdown);
    require(controller.state() == Controller::State::Completed,
            "a cache hit refreshes the retained target's recency");
    controller.seed(QStringLiteral("newest"),
                    {{Format::Markdown, QStringLiteral("vision-a"), QStringLiteral("# Newest")}});
    require(!controller.entries(QStringLiteral("0")).isEmpty() &&
                controller.entries(QStringLiteral("1")).isEmpty() &&
                !controller.entries(QStringLiteral("newest")).isEmpty(),
            "the bounded conversion cache evicts the least recently used completed result");

    Controller large;
    const QString source(4 * 1024 * 1024, u'x');
    for (int index = 0; index < 3; ++index)
        large.seed(QString::number(index),
                   {{Format::Markdown, QStringLiteral("vision-a"), source}});
    qsizetype retainedBytes = 0;
    for (int index = 0; index < 3; ++index)
        for (const auto& entry : large.entries(QString::number(index)))
            retainedBytes += entry.source.size() * static_cast<qsizetype>(sizeof(QChar));
    require(retainedBytes <= snow_shot::presentation::kMaximumImageConversionCacheBytes &&
                large.entries(QStringLiteral("0")).isEmpty() &&
                !large.entries(QStringLiteral("2")).isEmpty(),
            "conversion cache memory is bounded even when a few source documents are large");

    const QString key = QStringLiteral("seeded-models");
    Controller seeded;
    seeded.seed(key,
                {{Format::Markdown, QStringLiteral("vision-a"), QStringLiteral("# Model A")},
                 {Format::Markdown, QStringLiteral("vision-b"), QStringLiteral("# Model B")},
                 {Format::Html, QStringLiteral("vision-a"), QStringLiteral("<p>Model A</p>")}});
    for (const QString& model :
         {QStringLiteral("vision-a"), QStringLiteral("vision-b"), QStringLiteral("vision-a")}) {
        settings.setVisionModel(model);
        seeded.activate(key, sampleImage(), Format::Markdown);
        require(seeded.state() == Controller::State::Completed &&
                    seeded.source() == (model == QStringLiteral("vision-a")
                                            ? QStringLiteral("# Model A")
                                            : QStringLiteral("# Model B")),
                "seeded results retain independent models for the same conversion format");
    }
    require(seeded.entries(key).size() == 3, "seeded formats and models retain separate entries");
}

void conversionDiscoveryJoinsPendingRefresh() {
    using Controller = ScreenshotImageConversionController;
    using Format = SnowShotImageConversionFormat;
    const snow_shot::storage::ScreenshotImageConversionSettings settings;
    settings.setVisionModel(QStringLiteral("vision-a"));
    ConversionServer server;
    SnowShotApiClient api(server.url());
    const QString locale =
        snow_shot::presentation::LanguageManager::instance().currentLocale().name();
    bool warmed = false;
    require(api.ensureChatModels(locale, &api,
                                 [&](SnowShotChatModelsResult result) {
                                     require(result.succeeded(),
                                             "warm the conversion model catalog");
                                     warmed = true;
                                 }) != 0,
            "initial conversion model discovery starts");
    until([&]() { return warmed; });
    server.holdModels = true;
    bool refreshed = false;
    require(api.ensureChatModels(
                locale, &api,
                [&](SnowShotChatModelsResult result) {
                    require(result.succeeded(), "refresh the conversion model catalog");
                    refreshed = true;
                },
                SnowShotApiClient::ChatModelsCachePolicy::Refresh) != 0,
            "explicit model refresh starts with a warm catalog");
    until([&]() { return server.heldModels != nullptr; });
    Controller controller;
    controller.setProvider(&api);
    controller.activate(QStringLiteral("pending-model-refresh"), sampleImage(), Format::Markdown);
    require(controller.state() == Controller::State::LoadingModels && server.requests.isEmpty() &&
                server.modelRequests == 2,
            "normal conversion discovery joins a pending refresh despite a warm catalog");
    server.models = QJsonArray{server.models.first(), server.models.last()};
    server.respondWithModels(server.heldModels);
    until([&]() { return refreshed && controller.state() == Controller::State::Completed; });
    require(server.modelRequests == 2 && server.requests.size() == 1 &&
                server.requests.first().value(QStringLiteral("model")) ==
                    QStringLiteral("vision-b"),
            "joined discovery selects the refreshed catalog without uploading to a removed model");
}

void customModelWorkflows() {
    using Controller = ScreenshotImageConversionController;
    using Format = SnowShotImageConversionFormat;
    ConversionServer server;
    SnowShotApiClient api(QStringLiteral("http://127.0.0.1:1"));
    snow_shot::CustomAiModelConfiguration model{QUuid::createUuid().toString(QUuid::WithoutBraces),
                                                QStringLiteral("Custom Vision"),
                                                server.url() + QStringLiteral("/v1"),
                                                {},
                                                QStringLiteral("local-vision"),
                                                true};
    auto second = model;
    second.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    second.name = QStringLiteral("Other Model");
    const snow_shot::storage::ApiConfigurationSettings apiSettings;
    const auto previousModels = apiSettings.customModels();
    require(apiSettings.setCustomModels({model, second}), "configure shared custom models");
    snow_shot::translation::TranslationService::forClient(
        api, snow_shot::storage::ApplicationStorage::instance().configuration(), QLocale::English);
    const snow_shot::storage::ScreenshotImageConversionSettings settings;
    settings.setVisionModel(model.selectionId());
    Controller controller;
    controller.setProvider(&api);
    controller.activate(QStringLiteral("custom-image"), sampleImage(), Format::Markdown);
    until([&]() { return controller.state() == Controller::State::Completed; });
    require(server.modelRequests == 0 && server.requests.size() == 1,
            "selected custom model runs without builtin catalog");
    const auto cached = controller.entries(QStringLiteral("custom-image"));
    require(!cached.first().modelFingerprint.isEmpty(),
            "custom conversion records connection identity");
    model.name = QStringLiteral("Renamed Vision");
    require(apiSettings.setCustomModels({model, second}), "rename shared custom model");
    controller.activate(QStringLiteral("custom-image"), sampleImage(), Format::Markdown);
    require(server.requests.size() == 1 && controller.state() == Controller::State::Completed,
            "rename preserves completed conversion");
    require(api.setBaseUrl(QStringLiteral("http://127.0.0.1:2")),
            "change the built-in server while a custom conversion is selected");
    require(controller.state() == Controller::State::Completed &&
                controller.entries(QStringLiteral("custom-image")).size() == 1 &&
                server.requests.size() == 1,
            "changing the built-in server preserves independent custom model results");
    model.model = QStringLiteral("changed-provider-id");
    require(apiSettings.setCustomModels({model, second}), "edit shared custom model connection");
    require(controller.entries(QStringLiteral("custom-image")).isEmpty() && !controller.busy(),
            "connection edit invalidates results without automatic request");
    controller.seed(QStringLiteral("custom-image"), cached);
    require(controller.entries(QStringLiteral("custom-image")).isEmpty(),
            "stale restored custom result cannot be reseeded");
    controller.retry();
    until([&]() { return controller.state() == Controller::State::Completed; });
    require(server.requests.size() == 2 &&
                server.requests.last().value(QStringLiteral("model")) == model.model,
            "retry uses edited provider model");
    QWidget owner;
    owner.resize(800, 700);
    owner.show();
    model.supportsVision = false;
    require(apiSettings.setCustomModels({model, second}),
            "update shared custom model capabilities");
    require(settings.visionModel() == second.selectionId(),
            "vision removal updates the shared fallback model");
    ScreenshotRecognitionSessionActions actions;
    actions.translationSettingsOwner = [&]() { return &owner; };
    ScreenshotRecognitionSessionController session(nullptr, nullptr, &api, actions);
    session.openTranslationSettings();
    auto* translation = session.findChild<adqt::widgets::AdModal*>();
    require(translation != nullptr, "translation settings opens with local models");
    const auto selects = translation->contentWidget()->findChildren<adqt::widgets::AdSelect*>();
    bool found = false;
    for (auto* service : selects) {
        bool hasModel = false, hasVision = false;
        for (const auto& option : service->options()) {
            hasModel = hasModel || option.value == model.selectionId();
            hasVision = hasVision || option.value == second.selectionId();
        }
        found = found || (hasModel && hasVision);
    }
    require(found, "translation includes both text and vision custom models");
    translation->reject();
    server.hold = true;
    Controller other;
    other.setProvider(&api);
    controller.activate(QStringLiteral("active-one"), sampleImage(), Format::Html);
    other.activate(QStringLiteral("active-two"), sampleImage(), Format::Html);
    until([&]() { return server.requests.size() == 4; });
    require(apiSettings.setCustomModels({model}), "delete shared custom model");
    require(!controller.busy() && !other.busy() && settings.visionModel().isEmpty(),
            "deletion cancels all active consumers and clears unavailable vision selection");
    settings.setVisionModel({});
    require(apiSettings.setCustomModels(previousModels), "restore shared custom models");
}

void conversionSourceNormalization() {
    using Format = SnowShotImageConversionFormat;
    const auto check = [](const QString& input, Format format, const QString& expected) {
        const QString actual = normalizedImageConversionSource(input, format);
        require(actual == expected, "conversion normalization preserves document content");
        require(normalizedImageConversionSource(actual, format) == actual,
                "normalized document is stable on repeated normalization");
    };
    check(QStringLiteral("``` HTML\r\n<p>Hello</p>\r\n```  "), Format::Html,
          QStringLiteral("<p>Hello</p>"));
    check(QStringLiteral("~~~md\n# Hello\n~~~~"), Format::Markdown, QStringLiteral("# Hello"));
    check(QStringLiteral("````markdown\n```cpp\nint x;\n```\n````"), Format::Markdown,
          QStringLiteral("```cpp\nint x;\n```"));
    check(QStringLiteral("```html\n```"), Format::Html, {});
    check(QStringLiteral("~~~md\r\n  \r\n~~~"), Format::Markdown, QStringLiteral("  "));
    check(QString(QChar(0xfeff)) + QStringLiteral("# Hello"), Format::Markdown,
          QStringLiteral("# Hello"));
    for (const QString& source :
         {QStringLiteral("```cpp\ncode\n```"), QStringLiteral("```\n# Heading\n```"),
          QStringLiteral("```markdown\n# One\n```\nText\n```markdown\n# Two\n```"),
          QStringLiteral("```md\n# Missing closing fence"),
          QStringLiteral("````md\n# Short closing fence\n```"),
          QStringLiteral("```md\n# Heading\n```\nCommentary"),
          QStringLiteral("  # Heading\n\n    indented code\n")}) {
        check(source, Format::Markdown, source);
    }
    const QString wrongFormat = QStringLiteral("```html\n<p>Hello</p>\n```");
    check(wrongFormat, Format::Markdown, wrongFormat);

    ConversionServer server;
    server.source = QStringLiteral("~~~markdown\r\n  \r\n~~~");
    SnowShotApiClient api(server.url());
    ScreenshotImageConversionController controller;
    controller.setProvider(&api);
    controller.activate(QStringLiteral("empty-wrapper"), sampleImage(), Format::Markdown);
    until(
        [&]() { return controller.state() == ScreenshotImageConversionController::State::Failed; });
    require(controller.entries(QStringLiteral("empty-wrapper")).isEmpty(),
            "empty normalized output is never cached as a completed conversion");
    server.source = QStringLiteral("~~~md\n# Recovered\n~~~");
    controller.retry();
    until([&]() {
        return controller.state() == ScreenshotImageConversionController::State::Completed;
    });
    require(controller.source() == QStringLiteral("# Recovered") &&
                controller.entries(QStringLiteral("empty-wrapper")).size() == 1,
            "retry replaces unusable output with a normalized completed result");
}

void renderingCopyAndPersistence() {
    using Format = SnowShotImageConversionFormat;
    const QString markdown = QStringLiteral("# Heading\n\nA **bold** paragraph.\n\n| A | B |\n| "
                                            "--- | --- |\n| 1 | 2 |\n\n```cpp\nint n = 42;\n```\n");
    ScreenshotImageConversionView view;
    view.resize(480, 240);
    view.show();
    view.setContent(Format::Markdown, markdown, false, {});
    auto* browser = view.findChild<QTextBrowser*>();
    require(browser && browser->toPlainText().contains(QStringLiteral("Heading")) &&
                !browser->toPlainText().contains(QStringLiteral("**bold**")) &&
                browser->toPlainText().contains(QStringLiteral("int n = 42;")),
            "Markdown preview renders structure and preserves fenced code");
#if defined(Q_OS_WIN)
    // Only Windows configures a themed app font for this suite; the preview document
    // must carry the theme's unhinted outline policy either way.
    require(browser->document()->defaultFont().hintingPreference() == QFont::PreferNoHinting,
            "conversion previews must render unhinted outlines");
#endif
    require(view.copyToClipboard() && QApplication::clipboard()->text() == markdown,
            "copy without selection preserves exact Markdown source");
    QTextCursor cursor(browser->document());
    cursor.setPosition(0);
    cursor.setPosition(7, QTextCursor::KeepAnchor);
    browser->setTextCursor(cursor);
    require(view.copyToClipboard() &&
                QApplication::clipboard()->text() == QStringLiteral("Heading"),
            "selected preview text copies as ordinary text");
    view.setContent(Format::Markdown, markdown + QStringLiteral("\nMore"), true, {});
    require(browser->textCursor().selectedText() == QStringLiteral("Heading"),
            "streaming preserves text selection");
    QTemporaryDir directory;
    const auto imagePath = directory.filePath(QStringLiteral("external.png"));
    QImage externalImage(8, 8, QImage::Format_RGB32);
    externalImage.fill(Qt::red);
    require(externalImage.save(imagePath), "write conversion external image fixture");
    const auto imageUrl = QUrl::fromLocalFile(imagePath);
    const QString html =
        QStringLiteral("<h1>Title</h1><table><tr><th>A</th></tr><tr><td>42</td></tr></table>"
                       "<img src='%1'><a href='javascript:alert(1)'>Link</a>")
            .arg(imageUrl.toString(QUrl::FullyEncoded));
    view.setContent(Format::Html, html, false, {});
    require(browser->toPlainText().contains(QStringLiteral("42")) &&
                browser->document()
                    ->resource(QTextDocument::ImageResource, imageUrl)
                    .value<QImage>()
                    .isNull(),
            "HTML renders tables without loading local resources");
    bool opened = false;
    QObject::connect(&view, &ScreenshotImageConversionView::linkActivated, &view,
                     [&](const QUrl&) { opened = true; });
    browser->anchorClicked(QUrl(QStringLiteral("javascript:alert(1)")));
    require(!opened, "non-web link schemes are inert");
    browser->anchorClicked(QUrl(QStringLiteral("https://example.com")));
    require(opened, "explicit web link clicks are forwarded");
    require(
        normalizedImageConversionSource(QStringLiteral("```cpp\ncode\n```"), Format::Markdown) ==
            QStringLiteral("```cpp\ncode\n```"),
        "ordinary code fences survive normalization");
    ScreenshotRecognitionResults results;
    results.key = QStringLiteral("sample");
    results.conversions = {{Format::Markdown, QStringLiteral("vision-a"), markdown},
                           {Format::Html, QStringLiteral("vision-a"), html}};
    results.visibleConversion = Format::Html;
    const QByteArray payload = snow_shot::presentation::encodeImageConversions(results);
    ScreenshotRecognitionResults restored;
    snow_shot::presentation::decodeImageConversions(payload, restored);
    require(restored.conversions.size() == 2 && restored.conversions.first().source == markdown &&
                restored.visibleConversion == Format::Html,
            "conversion formats and visible state round-trip exactly");
    auto legacyRoot = QJsonDocument::fromJson(payload).object();
    auto legacyEntries = legacyRoot.value(QStringLiteral("entries")).toArray();
    for (qsizetype index = 0; index < legacyEntries.size(); ++index) {
        auto entry = legacyEntries.at(index).toObject();
        require(!entry.contains(QStringLiteral("image")), "new payloads omit image hashes");
        entry.insert(QStringLiteral("image"), QString(64, u'a'));
        legacyEntries[index] = entry;
    }
    legacyRoot.insert(QStringLiteral("entries"), legacyEntries);
    snow_shot::presentation::decodeImageConversions(QJsonDocument(legacyRoot).toJson(), restored);
    require(restored.conversions.size() == 2 && restored.conversions.first().source == markdown &&
                restored.visibleConversion == Format::Html,
            "legacy image hashes are ignored when restoring conversions");
    ScreenshotRecognitionResults invalid;
    auto invalidEntry = legacyEntries.first().toObject();
    invalidEntry.insert(QStringLiteral("prompt_version"), 99);
    legacyRoot.insert(QStringLiteral("entries"), QJsonArray{invalidEntry});
    snow_shot::presentation::decodeImageConversions(QJsonDocument(legacyRoot).toJson(), invalid);
    require(invalid.conversions.isEmpty() && !invalid.visibleConversion,
            "unsupported prompt versions remain invalid without image hashes");
    restored.qr = ScreenshotQrRecognitionResult{};
    snow_shot::presentation::decodeImageConversions(QByteArrayLiteral("{invalid"), restored);
    require(restored.qr.has_value() && restored.conversions.size() == 2,
            "malformed optional data preserves recognition results");

    results.conversions.append(
        {Format::Markdown, QStringLiteral("vision-b"), QStringLiteral("# Another model")});
    results.conversions.append(results.conversions.first());
    snow_shot::presentation::decodeImageConversions(
        snow_shot::presentation::encodeImageConversions(results), restored);
    require(restored.conversions.size() == 3 && restored.visibleConversion == Format::Html &&
                std::any_of(restored.conversions.cbegin(), restored.conversions.cend(),
                            [](const auto& entry) {
                                return entry.model == QStringLiteral("vision-b") &&
                                       entry.source == QStringLiteral("# Another model");
                            }),
            "persistence retains multiple models per format and deduplicates request identities");
    QJsonArray excessive;
    for (qsizetype index = 0; index <= snow_shot::presentation::kMaximumImageConversionEntries;
         ++index)
        excessive.append(legacyEntries.first());
    snow_shot::presentation::decodeImageConversions(
        QJsonDocument(QJsonObject{{QStringLiteral("entries"), excessive}}).toJson(), restored);
    require(restored.conversions.size() == 3 && restored.visibleConversion == Format::Html,
            "over-limit optional conversion payloads cannot replace retained results");

    ScreenshotRecognitionResults large;
    large.conversions = {
        {Format::Markdown, QStringLiteral("vision-a"), QString(4 * 1024 * 1024, QChar(0x4e00))},
        {Format::Markdown, QStringLiteral("vision-b"), QString(4 * 1024 * 1024, QChar(0x4e8c))}};
    const auto bounded = snow_shot::presentation::encodeImageConversions(large);
    ScreenshotRecognitionResults boundedRestored;
    snow_shot::presentation::decodeImageConversions(bounded, boundedRestored);
    require(!bounded.isEmpty() &&
                bounded.size() <= snow_shot::presentation::kMaximumImageConversionPayload &&
                boundedRestored.conversions.size() == 1 &&
                boundedRestored.conversions.first().model == QStringLiteral("vision-b"),
            "the persistence byte budget retains the newest usable result instead of losing all");
}

void conversionSessionSwitchesVisionModels() {
    using Mode = ScreenshotRecognitionSessionController::Mode;
    const auto settings = snow_shot::storage::ScreenshotImageConversionSettings();
    const QString previous = settings.visionModel();
    const auto restore = qScopeGuard([&] { settings.setVisionModel(previous); });
    const QString firstModel = QStringLiteral("vision-a");
    const QString secondModel = QStringLiteral("vision-b");
    require(settings.setVisionModel(firstModel), "save the initial conversion model");

    ConversionServer server;
    server.hold = true;
    SnowShotApiClient api(server.url());
    ScreenshotRecognitionModelState modelState;
    auto modelMode = Mode::Text;
    ScreenshotRecognitionSessionActions actions;
    actions.setRecognitionModelState = [&](int mode, const ScreenshotRecognitionModelState& state) {
        const auto publishedMode = static_cast<Mode>(mode);
        if (publishedMode != Mode::Markdown && publishedMode != Mode::Html)
            return;
        modelMode = publishedMode;
        modelState = state;
    };
    ScreenshotRecognitionSessionController session(nullptr, nullptr, &api, actions);
    session.setTarget({QStringLiteral("conversion-models"), sampleImage(), QRectF(0, 0, 240, 120)});
    session.activate(Mode::Markdown);
    require(modelMode == Mode::Markdown && modelState.loading && modelState.selection == firstModel,
            "the Markdown toolbar reports the saved model while loading the catalog");
    until([&] { return server.requests.size() == 1; });
    require(!modelState.loading && modelState.models.size() == 3 && server.modelRequests == 1 &&
                server.requests.first().value(QStringLiteral("model")) == firstModel,
            "the toolbar and conversion share one catalog request");

    server.hold = false;
    session.setRecognitionModel(secondModel);
    until([&] { return session.recognitionResultsSnapshot().visibleConversion.has_value(); });
    const auto markdown = session.recognitionResultsSnapshot();
    require(settings.visionModel() == secondModel && modelState.selection == secondModel &&
                server.requests.size() == 2 &&
                server.requests.last().value(QStringLiteral("model")) == secondModel &&
                markdown.conversions.size() == 1 &&
                markdown.conversions.first().model == secondModel,
            "selecting a new Markdown model replaces the pending request and saves its result");

    server.source = QStringLiteral("<p>HTML</p>");
    session.activate(Mode::Html);
    until([&] { return session.recognitionResultsSnapshot().visibleConversion.has_value(); });
    require(modelMode == Mode::Html && modelState.selection == secondModel &&
                server.requests.size() == 3 &&
                server.requests.last().value(QStringLiteral("model")) == secondModel,
            "HTML starts with the same saved model");
    session.setRecognitionModel(firstModel);
    until([&] { return session.recognitionResultsSnapshot().visibleConversion.has_value(); });
    require(settings.visionModel() == firstModel && modelState.selection == firstModel &&
                server.requests.size() == 4 &&
                server.requests.last().value(QStringLiteral("model")) == firstModel,
            "selecting a model in HTML reruns the active format");
    session.setRecognitionModel(secondModel);
    require(session.recognitionResultsSnapshot().visibleConversion.has_value() &&
                modelState.selection == secondModel && server.requests.size() == 4,
            "switching back reuses the result for that format and model");
}

void conversionThinkingReadoutFollowsReasoningPhase() {
    using Mode = ScreenshotRecognitionSessionController::Mode;
    const snow_shot::storage::ScreenshotImageConversionSettings settings;
    const QString previousModel = settings.visionModel();
    const auto restore = qScopeGuard([&] { settings.setVisionModel(previousModel); });
    require(settings.setVisionModel(QStringLiteral("vision")),
            "select a streaming conversion model");

    translation_tests::Server server;
    SnowShotApiClient api(server.url());
    ScreenshotRecognitionWindow window({});
    const QRectF selection(0, 0, 240, 120);
    require(window.present(
                {QGuiApplication::primaryScreen(), nullptr, QRect(300, 180, 400, 160), selection}),
            "present the conversion thinking fixture");
    ScreenshotRecognitionSessionActions actions;
    actions.ensureContent = [&] { return &window; };
    ScreenshotRecognitionSessionController session(nullptr, nullptr, &api, actions);
    session.setTarget({QStringLiteral("thinking-conversion"), sampleImage(), selection});
    const auto readout = [&] {
        return window.findChild<CanvasStatusReadout*>(
            QStringLiteral("screenshotModelThinkingReadout"));
    };
    const auto showsThinking = [&] { return readout() && readout()->isVisible(); };
    const auto startReasoning = [&](int index) {
        until([&] { return server.streams.size() == index + 1; }, "conversion stream starts");
        require(!showsThinking(),
                "conversion waits for a reasoning delta before showing the readout");
        server.reasoning(index, QStringLiteral("model reasoning"));
        until(showsThinking, "conversion displays the shared thinking readout");
    };

    session.activate(Mode::Markdown);
    startReasoning(0);
    server.delta(0, QStringLiteral("# Markdown"));
    until([&] { return readout()->isHidden(); }, "Markdown output dismisses the thinking readout");
    require(session.busy(Mode::Markdown), "Markdown remains busy until the stream finishes");
    server.finish(0);
    until([&] { return !session.busy(Mode::Markdown); }, "Markdown conversion finishes");

    session.activate(Mode::Html);
    startReasoning(1);
    server.fail(1);
    until([&] { return !session.busy(Mode::Html); }, "HTML conversion reports the stream error");
    require(readout()->isHidden(), "an error during HTML reasoning dismisses the readout");

    session.activate(Mode::Html);
    startReasoning(2);
    session.activate(Mode::Markdown);
    require(readout()->isHidden(), "switching to the cached Markdown result clears HTML thinking");
    until([&] { return server.disconnected(2); }, "switching formats cancels the HTML stream");
}

void conversionSessionRoutesSourceAndClearsOldViews() {
    ConversionServer server;
    SnowShotApiClient api(server.url());
    int captureCopies = 0;
    ScreenshotRecognitionWindowActions windowActions;
    windowActions.resultCopied = [&]() { ++captureCopies; };
    ScreenshotRecognitionWindow window(windowActions);
    window.show();
    window.activateWindow();
    ScreenshotRecognitionSessionActions actions;
    actions.ensureContent = [&]() { return &window; };
    ScreenshotRecognitionSessionController session(nullptr, nullptr, &api, actions);
    session.setProviders(nullptr, nullptr, nullptr);
    session.setTarget({QStringLiteral("selection"), sampleImage(), QRectF(0, 0, 240, 120)});
    session.activate(ScreenshotRecognitionSessionController::Mode::Markdown);
    until([&]() { return session.recognitionResultsSnapshot().visibleConversion.has_value(); });
    auto* browser =
        window.findChild<QTextBrowser*>(QStringLiteral("screenshotImageConversionPreview"));
    require(browser != nullptr, "screenshot session displays the streamed rendered preview");
    browser->selectAll();
    require(session.recognitionClipboardMimeData()->text() == server.source,
            "toolbar Copy returns source even with a preview selection");
    require(window.copyVisibleContentToClipboard() &&
                QApplication::clipboard()->text() != server.source,
            "preview Copy instead returns selected rendered text");
    browser->setFocus();
    QCoreApplication::processEvents();
    QApplication::clipboard()->clear();
    QKeyEvent copy(QEvent::KeyPress, Qt::Key_C, Qt::ControlModifier);
    QApplication::sendEvent(browser, &copy);
    require(copy.isAccepted() && captureCopies == 0 &&
                QApplication::clipboard()->text() == browser->toPlainText(),
            "preview keyboard Copy copies selected text without ending screenshot capture");
    window.showQrContents({QStringLiteral("QR content")});
    require(!window.findChild<ScreenshotImageConversionView*>() &&
                window.copyVisibleContentToClipboard() &&
                QApplication::clipboard()->text() == QStringLiteral("QR content"),
            "switching recognition presentations cannot keep a stale conversion clipboard route");
    session.deactivate();
    require(!session.recognitionResultsSnapshot().visibleConversion &&
                session.cachedRecognitionResults().conversions.size() == 1,
            "session deactivation keeps completed source but not visible state");
}

void conversionClipboardPreservesFormats() {
    using Format = SnowShotImageConversionFormat;
    using Mode = ScreenshotRecognitionSessionController::Mode;
    const snow_shot::storage::ScreenshotImageConversionSettings settings;
    const QString previousModel = settings.visionModel();
    const auto restoreModel = qScopeGuard([&] { settings.setVisionModel(previousModel); });
    settings.setVisionModel(QStringLiteral("vision-clipboard"));
    const QString html = QStringLiteral("<p><b>Snow \u96ea \u03a9</b> &amp; HTML</p>\n"
                                        "<table><tr><th>Name</th><th>Value</th></tr>"
                                        "<tr><td>Item</td><td>42</td></tr></table>");
    const QString markdown = QStringLiteral("# Snow \u96ea\n\n**Markdown**");
    int captureCopies = 0;
    ScreenshotRecognitionWindowActions windowActions;
    windowActions.resultCopied = [&] { ++captureCopies; };
    ScreenshotRecognitionWindow window(windowActions);
    ScreenshotRecognitionSessionActions actions;
    actions.ensureContent = [&] { return &window; };
    ScreenshotRecognitionSessionController session(nullptr, nullptr, nullptr, actions);
    session.setTarget({QStringLiteral("clipboard"), sampleImage(), QRectF(0, 0, 240, 120)});
    ScreenshotRecognitionResults results;
    results.key = QStringLiteral("clipboard");
    results.conversions = {{Format::Html, QStringLiteral("vision-clipboard"), html},
                           {Format::Markdown, QStringLiteral("vision-clipboard"), markdown}};
    session.seedRecognitionResults(results);
    session.activate(Mode::Html);
    const auto sourceMime = session.recognitionClipboardMimeData();
    require(sourceMime && sourceMime->hasFormat(QStringLiteral("text/html")) &&
                sourceMime->html() == html && sourceMime->text() == html,
            "HTML toolbar Copy publishes exact HTML with the existing source text fallback");
    window.show();
    window.activateWindow();
    auto* view = window.findChild<ScreenshotImageConversionView*>();
    auto* browser = view ? view->findChild<QTextBrowser*>() : nullptr;
    require(browser != nullptr, "cached HTML displays its preview without a provider");
    require(window.copyVisibleContentToClipboard() &&
                QApplication::clipboard()->mimeData()->html() == html &&
                QApplication::clipboard()->text() == html,
            "HTML preview Copy without a selection publishes exact HTML source");
    QTextCursor selected = browser->document()->find(QStringLiteral("Snow \u96ea \u03a9"));
    require(selected.hasSelection(), "find the formatted Unicode HTML selection");
    browser->setTextCursor(selected);
    require(view->copyToClipboard() && QApplication::clipboard()->text() == selected.selectedText(),
            "HTML selection Copy preserves the selected Unicode text fallback");
    const auto requireSelectedHtml = [&] {
        const auto* mime = QApplication::clipboard()->mimeData();
        require(mime->hasHtml(), "HTML selection Copy publishes a dedicated HTML format");
        QTextDocument copied;
        copied.setHtml(mime->html());
        require(copied.toPlainText() == selected.selectedText() &&
                    copied.find(selected.selectedText()).charFormat().fontWeight() > QFont::Normal,
                "selected HTML includes only the selected content and preserves bold formatting");
    };
    requireSelectedHtml();
    browser->setFocus();
    QCoreApplication::processEvents();
    QApplication::clipboard()->setText(QStringLiteral("keyboard sentinel"));
    QKeyEvent copy(QEvent::KeyPress, Qt::Key_Q, Qt::ControlModifier, 0x2e, 8, 0);
    QApplication::sendEvent(browser, &copy);
    require(copy.isAccepted() && captureCopies == 0,
            "HTML preview keyboard Copy stays local to recognition");
    requireSelectedHtml();
    bool contextCopyTriggered = false;
    QTimer::singleShot(0, view, [&] {
        auto* menu = view->findChild<adqt::widgets::AdContextMenu*>(
            QStringLiteral("screenshotImageConversionContextMenu"));
        require(menu && !menu->actions().isEmpty(), "HTML preview exposes context Copy");
        menu->actions().first()->trigger();
        contextCopyTriggered = true;
        menu->close();
    });
    QApplication::clipboard()->setText(QStringLiteral("context sentinel"));
    browser->customContextMenuRequested(browser->viewport()->rect().center());
    until([&] { return contextCopyTriggered; }, "HTML context Copy action did not run");
    requireSelectedHtml();
    browser->selectAll();
    require(view->copyToClipboard() &&
                QApplication::clipboard()->mimeData()->html().contains(QStringLiteral("<table")),
            "multi-block HTML selection Copy preserves table structure");
    const auto selectedSourceMime = session.recognitionClipboardMimeData();
    require(selectedSourceMime && selectedSourceMime->html() == html &&
                selectedSourceMime->text() == html,
            "HTML toolbar Copy exports full source independently of preview selection");
    ScreenshotRecognitionSessionController transferred(nullptr, nullptr, nullptr, {});
    transferred.setTarget({results.key, sampleImage(), QRectF(0, 0, 240, 120)});
    transferred.seedRecognitionResults(session.recognitionResultsSnapshot());
    transferred.activate(Mode::Html);
    const auto transferredMime = transferred.recognitionClipboardMimeData();
    require(transferredMime && transferredMime->html() == html,
            "HTML recognition transferred to a pin retains its clipboard format without a view");
    session.activate(Mode::Markdown);
    const auto markdownMime = session.recognitionClipboardMimeData();
    require(markdownMime && markdownMime->text() == markdown && !markdownMime->hasHtml(),
            "Markdown toolbar Copy retains its plain source format");
    browser = window.findChild<QTextBrowser*>(QStringLiteral("screenshotImageConversionPreview"));
    QTextCursor clear(browser->document());
    browser->setTextCursor(clear);
    require(window.copyVisibleContentToClipboard() &&
                QApplication::clipboard()->text() == markdown &&
                !QApplication::clipboard()->mimeData()->hasHtml(),
            "Markdown preview Copy replaces HTML with plain source text");
    view = window.findChild<ScreenshotImageConversionView*>();
    view->setContent(Format::Html, {}, true, {});
    require(!view->copyToClipboard() && QApplication::clipboard()->text() == markdown,
            "an empty HTML conversion leaves the clipboard unchanged");
    session.deactivate();
    window.hide();
}

void recognitionFileSnapshotTracksPartialConversionAndQrValues() {
    using Mode = ScreenshotRecognitionSessionController::Mode;
    ConversionServer server;
    server.hold = true;
    SnowShotApiClient api(server.url());
    ScreenshotRecognitionWindow window(ScreenshotRecognitionWindowActions{});
    ScreenshotRecognitionSessionActions actions;
    actions.ensureContent = [&]() { return &window; };
    ScreenshotRecognitionSessionController session(nullptr, nullptr, &api, actions);
    session.setTarget({QStringLiteral("file-export"), sampleImage(), QRectF(0, 0, 240, 120)});
    ScreenshotRecognitionResults results;
    results.key = QStringLiteral("file-export");
    results.qr =
        ScreenshotQrRecognitionResult{{QStringLiteral("first"), QStringLiteral("second")}, {}, {}};
    session.seedRecognitionResults(results);
    for (const auto mode : {Mode::Markdown, Mode::Html}) {
        session.activate(mode);
        const auto empty = session.fileExportSnapshot();
        require(empty && empty->source.isEmpty(),
                "conversion file snapshot identifies its format before source arrives");
        until([&]() {
            const auto snapshot = session.fileExportSnapshot();
            return snapshot && snapshot->source == QStringLiteral("# Partial");
        });
        const auto snapshot = session.fileExportSnapshot();
        require(snapshot && snapshot->kind == (mode == Mode::Markdown
                                                   ? ScreenshotRecognitionFileKind::Markdown
                                                   : ScreenshotRecognitionFileKind::Html),
                "conversion file snapshot preserves active format and partial source");
        const auto mime = session.recognitionClipboardMimeData();
        require(mime && mime->text() == snapshot->source &&
                    mime->hasHtml() == (mode == Mode::Html) &&
                    (mode != Mode::Html || mime->html() == snapshot->source),
                "partial conversions retain their active clipboard format");
    }
    session.activate(Mode::Qr);
    const auto qr = session.fileExportSnapshot();
    require(qr && qr->kind == ScreenshotRecognitionFileKind::Qr &&
                qr->source == QStringLiteral("first\nsecond"),
            "QR file snapshot joins all recognized values in order");
    session.deactivate();
    require(!session.fileExportSnapshot(), "inactive recognition must not route text save");
}

void conversionUsesRecognitionMessages() {
    using Mode = ScreenshotRecognitionSessionController::Mode;
    ConversionServer server;
    server.hold = true;
    SnowShotApiClient api(server.url());
    ScreenshotRecognitionWindow window(ScreenshotRecognitionWindowActions{});
    window.show();
    QStringList prompts;
    bool loading = false;
    int dismissals = 0;
    ScreenshotRecognitionSessionActions actions;
    actions.ensureContent = [&]() { return &window; };
    actions.showRecognition = [&](const QString& message) {
        prompts.push_back(message);
        loading = true;
    };
    actions.hideLoading = [&]() {
        loading = false;
        ++dismissals;
    };
    ScreenshotRecognitionSessionController session(nullptr, nullptr, &api, actions);
    session.setTarget({QStringLiteral("messages"), sampleImage(), QRectF(0, 0, 240, 120)});
    for (const Mode mode : {Mode::Markdown, Mode::Html}) {
        const auto promptCount = prompts.size();
        session.activate(mode);
        require(loading && prompts.size() == promptCount + 1 &&
                    prompts.last() == (mode == Mode::Markdown
                                           ? QStringLiteral("Converting to Markdown")
                                           : QStringLiteral("Converting to HTML")),
                "both formats start the OCR message callback while loading models");
        until([&]() {
            const auto* browser =
                window.findChild<QTextBrowser*>(QStringLiteral("screenshotImageConversionPreview"));
            return browser && browser->toPlainText().contains(QStringLiteral("Partial"));
        });
        auto* status = window.findChild<QLabel*>(QStringLiteral("screenshotImageConversionStatus"));
        auto* retry = window.findChild<adqt::widgets::AdButton*>(
            QStringLiteral("screenshotImageConversionRetry"));
        require(loading && prompts.size() == promptCount + 1 && status && !status->isVisible() &&
                    retry && !retry->isVisible(),
                "streaming keeps one message without a duplicate inline spinner or Retry");
        server.held->write(ConversionServer::frame(QStringLiteral(" more")));
        server.held->flush();
        until([&]() {
            return session.recognitionClipboardMimeData()->text().endsWith(QStringLiteral(" more"));
        });
        const int beforeCompletion = dismissals;
        server.held->write("data: [DONE]\n\n");
        server.held->disconnectFromHost();
        until([&]() { return !session.busy(); });
        require(!loading && dismissals == beforeCompletion + 1 && prompts.size() == promptCount + 1,
                "completion dismisses the shared message exactly once despite streamed deltas");
        session.activate(mode);
        require(!loading && prompts.size() == promptCount + 1 && !session.busy(),
                "cached previews do not flash a loading message");
    }

    session.setTarget({QStringLiteral("interrupted"), sampleImage(), QRectF(0, 0, 240, 120)});
    session.activate(Mode::Markdown);
    until([&]() { return server.requests.size() == 3 && server.held; });
    server.held->disconnectFromHost();
    until([&]() { return !session.busy(); });
    auto* retry = window.findChild<adqt::widgets::AdButton*>(
        QStringLiteral("screenshotImageConversionRetry"));
    auto* status = window.findChild<QLabel*>(QStringLiteral("screenshotImageConversionStatus"));
    require(!loading && retry && retry->isVisible() && status && status->isVisible() &&
                status->text().contains(QStringLiteral("Incomplete result:")),
            "interrupted conversion dismisses loading and retains the inline error and Retry");
    const auto beforeRetry = prompts.size();
    retry->click();
    require(loading && prompts.size() == beforeRetry + 1 && !retry->isVisible(),
            "Retry starts a fresh message and hides the previous error row");
    session.activate(Mode::Html);
    require(loading && prompts.size() == beforeRetry + 2 &&
                prompts.last() == QStringLiteral("Converting to HTML"),
            "switching formats replaces the cancelled request's message");
    session.activate(Mode::Qr);
    require(!loading, "switching to another recognition tool dismisses conversion loading");
    session.activate(Mode::Html);
    require(loading, "conversion can start again after switching tools");
    session.deactivate();
    require(!loading && !session.busy(), "closing recognition cancels and dismisses loading");
    session.activate(Mode::Html);
    session.invalidate();
    require(!loading && !session.busy(), "changing the capture clears conversion loading");

    server.hold = false;
    server.models = QJsonArray{server.models.first()};
    SnowShotApiClient emptyApi(server.url());
    ScreenshotRecognitionSessionController empty(nullptr, nullptr, &emptyApi, actions);
    empty.setTarget({QStringLiteral("no-models"), sampleImage(), QRectF(0, 0, 240, 120)});
    empty.activate(Mode::Markdown);
    require(loading, "model discovery is covered by the same message");
    until([&]() { return !empty.busy(); });
    require(!loading, "model discovery failure dismisses loading");
}

void previewThemesAndLongDocuments() {
    using namespace adqt::theme;
    const auto previousTheme = ThemeManager::instance().config();
    const QString snapshots = qEnvironmentVariable("SNOW_SHOT_CONVERSION_SNAPSHOTS");
    if (!snapshots.isEmpty()) {
        require(QDir().mkpath(snapshots), "create preview snapshot directory");
    }
    const QString markdown =
        QStringLiteral("# Quarterly report\n\nA short document with **emphasis**, [a "
                       "reference](https://example.com), "
                       "and a faithful reading order.\n\n## Results\n\n| Item | Quantity | Status "
                       "|\n| --- | ---: | --- |\n"
                       "| Screenshots | 42 | Complete |\n| Documents | 18 | Reviewed |\n\n"
                       "- Preserve headings and lists\n- Keep original text and numbers\n\n"
                       "```cpp\nconst int converted = 42;\nreturn converted;\n```\n\n> A note from "
                       "the original document.\n");
    for (const auto scheme : {ThemeScheme::Light, ThemeScheme::Dark}) {
        ThemeManager::instance().setColorScheme(scheme);
        const QString suffix =
            scheme == ThemeScheme::Light ? QStringLiteral("light") : QStringLiteral("dark");
        for (const auto format :
             {SnowShotImageConversionFormat::Markdown, SnowShotImageConversionFormat::Html}) {
            ScreenshotImageConversionView view;
            view.resize(580, 490);
            view.show();
            const QString source =
                format == SnowShotImageConversionFormat::Markdown
                    ? markdown
                    : QStringLiteral("<h1>Quarterly report</h1><p>A short document with "
                                     "<b>emphasis</b> and a faithful reading order.</p>"
                                     "<h2>Results</h2><table><tr><th>Item</th><th>Quantity</"
                                     "th><th>Status</th></tr>"
                                     "<tr><td>Screenshots</td><td>42</td><td>Complete</td></"
                                     "tr><tr><td>Documents</td><td>18</td>"
                                     "<td>Reviewed</td></tr></table><ul><li>Preserve headings and "
                                     "lists</li><li>Keep original text</li></ul>"
                                     "<pre><code>const int converted = 42;\nreturn "
                                     "converted;</code></pre><blockquote>A note from the original "
                                     "document.</blockquote>");
            view.setContent(format, source, false, {});
            QCoreApplication::processEvents();
            auto* browser = view.findChild<QTextBrowser*>();
            require(browser && browser->palette().color(QPalette::Base) ==
                                   ThemeManager::instance().resolveTheme(browser).colorBgContainer,
                    "preview follows the active theme");
            if (!snapshots.isEmpty()) {
                const QString prefix = format == SnowShotImageConversionFormat::Markdown
                                           ? QStringLiteral("markdown-")
                                           : QStringLiteral("html-");
                require(view.grab().save(
                            QDir(snapshots).filePath(prefix + suffix + QStringLiteral(".png"))),
                        "save preview snapshot");
            }
            view.resize(260, 180);
            view.setContent(format, source.repeated(20), false,
                            QStringLiteral("Connection interrupted"));
            QCoreApplication::processEvents();
            require(browser->verticalScrollBar()->maximum() > 0,
                    "small previews scroll long documents");
            browser->verticalScrollBar()->setValue(25);
            view.setContent(format, source.repeated(21), true, {});
            require(browser->verticalScrollBar()->value() == 25,
                    "streaming does not force a scrolled reader to the bottom");
        }
    }
    ThemeManager::instance().setConfig(previousTheme);
}

void conversionToolbarMigration() {
    namespace storage = snow_shot::storage;
    namespace layout = snow_shot::presentation::toolbar_layout;
    const auto airDrop = QStringLiteral("airdrop");
    const bool supportsAirDrop =
        layout::defaultOrder(storage::ScreenshotToolbarLayoutKind::ActionTools).contains(airDrop);
    QStringList hiddenSaveStack{QStringLiteral("save-as-file"), QStringLiteral("upload-to-cloud"),
                                QStringLiteral("quick-save"), QStringLiteral("print")};
    if (supportsAirDrop)
        hiddenSaveStack.append(airDrop);
    hiddenSaveStack.append(QStringLiteral("image-editing"));
    hiddenSaveStack.append(QStringLiteral("open-in-another-app"));
    const storage::ScreenshotToolbarLayout original{
        {{QStringLiteral("text-recognition")},
         {QStringLiteral("barcode-recognition"), QStringLiteral("table-recognition")}},
        {QStringLiteral("save-as-file")}};
    const auto migrated =
        layout::normalizedLayout(original, storage::ScreenshotToolbarLayoutKind::ActionTools);
    require(migrated.positions.at(0) == original.positions.at(0) &&
                migrated.positions.at(1) == QStringList{QStringLiteral("barcode-recognition"),
                                                        QStringLiteral("document-recognition"),
                                                        QStringLiteral("table-recognition"),
                                                        QStringLiteral("convert-to-markdown"),
                                                        QStringLiteral("latex-recognition"),
                                                        QStringLiteral("convert-to-html")} &&
                migrated.hidden == hiddenSaveStack,
            "older layouts gain conversions inside recognition without rearranging other tools");
    const storage::ScreenshotToolbarSettings settings;
    settings.setLayout(storage::ScreenshotToolbarLayoutKind::ActionTools, original);
    const auto persisted = settings.layout(storage::ScreenshotToolbarLayoutKind::ActionTools);
    require(persisted.positions == migrated.positions && persisted.hidden == migrated.hidden,
            "storage and presentation apply identical layout migration");
    auto hidden = migrated;
    hidden.positions[1].removeAll(QStringLiteral("convert-to-markdown"));
    hidden.hidden.push_back(QStringLiteral("convert-to-markdown"));
    const auto retained =
        layout::normalizedLayout(hidden, storage::ScreenshotToolbarLayoutKind::ActionTools);
    require(retained.hidden.contains(QStringLiteral("convert-to-markdown")),
            "explicitly hidden conversion actions stay hidden");

    const auto verify = [&](const storage::ScreenshotToolbarLayout& input,
                            const storage::ScreenshotToolbarLayout& expected) {
        const auto result =
            layout::normalizedLayout(input, storage::ScreenshotToolbarLayoutKind::ActionTools);
        require(result == expected, "recognition group migration matches the expected layout");
        require(layout::normalizedLayout(
                    result, storage::ScreenshotToolbarLayoutKind::ActionTools) == result,
                "recognition group migration is idempotent");
        settings.setLayout(storage::ScreenshotToolbarLayoutKind::ActionTools, input);
        require(settings.layout(storage::ScreenshotToolbarLayoutKind::ActionTools) == result,
                "storage and presentation agree on every migration branch");
    };
    for (const auto kind : {storage::ScreenshotToolbarLayoutKind::ActionTools,
                            storage::ScreenshotToolbarLayoutKind::PinnedActionTools}) {
        for (bool hideSave : {false, true}) {
            storage::ScreenshotToolbarLayout saveLayout;
            if (hideSave)
                saveLayout.hidden = {QStringLiteral("save-as-file")};
            else
                saveLayout.positions = {{QStringLiteral("save-as-file")}};
            const auto result = layout::normalizedLayout(saveLayout, kind);
            if (hideSave) {
                require(result.hidden == hiddenSaveStack,
                        "save actions inherit hidden Save as file visibility in both toolbars");
            } else {
                QStringList expected{
                    QStringLiteral("open-in-another-app"), QStringLiteral("image-editing"),
                    QStringLiteral("upload-to-cloud"),     QStringLiteral("print"),
                    QStringLiteral("quick-save"),          QStringLiteral("save-as-file")};
                if (supportsAirDrop)
                    expected.insert(3, airDrop);
                require(result.positions.front() == expected,
                        "save actions join the existing Save as file stack in both toolbars");
            }
            require(settings.setLayout(kind, saveLayout) && settings.layout(kind) == result,
                    "storage preserves inherited save placement and visibility");
        }
    }
    verify(hidden, retained);
    storage::ScreenshotToolbarLayout defaults{
        layout::defaultPositions(snow_shot::storage::ScreenshotToolbarLayoutKind::ActionTools), {}};
    const QVector<QStringList> formerFixedPositions{
        {QStringLiteral("separator")}, {QStringLiteral("cancel")}, {QStringLiteral("copy")}};
    auto historicalDefaults = defaults;
    historicalDefaults.positions.removeIf(
        [&](const QStringList& position) { return formerFixedPositions.contains(position); });
    auto previousDefault = historicalDefaults;
    previousDefault.positions[0] = {QStringLiteral("barcode-recognition"),
                                    QStringLiteral("table-recognition")};
    previousDefault.positions.insert(1, QStringList{QStringLiteral("convert-to-markdown")});
    previousDefault.positions.insert(2, QStringList{QStringLiteral("convert-to-html")});
    verify(previousDefault, defaults);
    auto previousGroupedDefault = historicalDefaults;
    previousGroupedDefault.positions[0] = {
        QStringLiteral("table-recognition"), QStringLiteral("barcode-recognition"),
        QStringLiteral("convert-to-markdown"), QStringLiteral("convert-to-html")};
    verify(previousGroupedDefault, defaults);
    auto customGrouped = previousGroupedDefault;
    customGrouped.positions.move(0, 1);
    auto expectedCustomGrouped = customGrouped;
    expectedCustomGrouped.positions[1].insert(3, QStringLiteral("latex-recognition"));
    expectedCustomGrouped.positions[1].prepend(QStringLiteral("document-recognition"));
    expectedCustomGrouped.positions += formerFixedPositions;
    verify(customGrouped, expectedCustomGrouped);
    verify({}, defaults);
    auto customized = previousDefault;
    customized.positions.move(1, customized.positions.size() - 1);
    auto expectedCustomized = customized;
    expectedCustomized.positions.last().append(QStringLiteral("latex-recognition"));
    auto& recognitionGroup = expectedCustomized.positions[0];
    recognitionGroup.insert(recognitionGroup.indexOf(QStringLiteral("table-recognition")),
                            QStringLiteral("document-recognition"));
    expectedCustomized.positions += formerFixedPositions;
    verify(customized, expectedCustomized);
    auto qrHidden = original;
    qrHidden.positions[1].removeAll(QStringLiteral("barcode-recognition"));
    qrHidden.hidden.push_back(QStringLiteral("barcode-recognition"));
    auto tableGroup = migrated;
    tableGroup.positions[1].removeAll(QStringLiteral("barcode-recognition"));
    // Recognition keeps its input position before the inherited hidden save companions.
    tableGroup.hidden.insert(1, QStringLiteral("barcode-recognition"));
    verify(qrHidden, tableGroup);
    auto recognitionHidden = defaults;
    recognitionHidden.positions.removeFirst();
    recognitionHidden.hidden = {QStringLiteral("barcode-recognition"),
                                QStringLiteral("table-recognition")};
    auto conversionsOnly = recognitionHidden;
    conversionsOnly.hidden.append(QStringLiteral("document-recognition"));
    conversionsOnly.positions.push_back({QStringLiteral("convert-to-html"),
                                         QStringLiteral("convert-to-markdown"),
                                         QStringLiteral("latex-recognition")});
    verify(recognitionHidden, conversionsOnly);
}
} // namespace

namespace {
void initializeRecognitionTestFonts() {
#if defined(Q_OS_WIN)
    require(QFontDatabase::addApplicationFont(QStringLiteral("C:/Windows/Fonts/segoeui.ttf")) >= 0,
            "offscreen conversion tests require a font");
    require(QFontDatabase::addApplicationFont(QStringLiteral("C:/Windows/Fonts/consola.ttf")) >= 0,
            "offscreen conversion tests require a monospace font");
    auto theme = adqt::theme::ThemeManager::instance().config();
    theme.appFont = QFont(QStringLiteral("Segoe UI"));
    adqt::theme::ThemeManager::instance().setConfig(theme);
    adqt::theme::ThemeManager::instance().applyTo(*qApp);
#endif
}
} // namespace

void runImageConversionNetworkTests() {
    initializeRecognitionTestFonts();
    sourceCopyCancelsConversion();
    detachedConversionKeepsRequestedModel();
    for (const auto& legacy : {QStringLiteral("qwen3.8-flash"), QStringLiteral("qwen-mt-flash")})
        conversionAiModelMigrationPreservesHistoricalOutput(legacy);
    expertConversionRequiresAnExplicitSelection();
    conversionCacheUsesRecognitionKeys();
    conversionLifecycleAndModelSelection();
    conversionServerAndProviderIdentity();
    conversionCacheBoundsAndSeededModels();
    conversionDiscoveryJoinsPendingRefresh();
    customModelWorkflows();
    conversionSourceNormalization();
    renderingCopyAndPersistence();
}

void runRecognitionNotificationLifetimeTests() {
    conversionNotificationsAllowOwnerDeletion();
    conversionProviderBindingsSurviveNotificationReentry();
    conversionProviderReplacementKeepsOnlyCurrentBindings();
    sessionNotificationsAllowOwnerDeletion();
    recognitionCallbacksRetainOwnedStateDuringRetirement();
    recognitionPublicationCallbacksAllowRetirement();
    recognitionEditorsRetainDisplayedDocumentOwners();
    recognitionWindowActionsRetainCapturesDuringRetirement();
    recognitionCopyStopsAfterClipboardRetirement();
    recognitionResizeConsumesRetiredEditorInput();
    synchronousRecognitionCompletionAllowsOwnerDeletion();
}

void runImageConversionTests() {
    runImageConversionNetworkTests();
    conversionSessionSwitchesVisionModels();
    conversionThinkingReadoutFollowsReasoningPhase();
    conversionClipboardPreservesFormats();
    conversionSessionRoutesSourceAndClearsOldViews();
    recognitionFileSnapshotTracksPartialConversionAndQrValues();
    conversionUsesRecognitionMessages();
    previewThemesAndLongDocuments();
    conversionToolbarMigration();
}

void runImageConversionClipboardTests() {
    conversionClipboardPreservesFormats();
    recognitionFileSnapshotTracksPartialConversionAndQrValues();
}

void latexSessionRequestsAreIsolated() {
    using Mode = ScreenshotRecognitionSessionController::Mode;
    QTcpServer server;
    require(server.listen(QHostAddress::LocalHost), "LaTeX session fixture listens");
    int requests = 0;
    bool hold = true;
    bool fail = false;
    QPointer<QTcpSocket> held;
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&]() {
        auto* socket = server.nextPendingConnection();
        auto bytes = std::make_shared<QByteArray>();
        QObject::connect(socket, &QTcpSocket::readyRead, &server, [&, socket, bytes]() {
            *bytes += socket->readAll();
            const auto end = bytes->indexOf("\r\n\r\n");
            if (end < 0 || socket->property("answered").toBool())
                return;
            if (bytes->startsWith("GET /api/v2/chat/models ")) {
                socket->setProperty("answered", true);
                ConversionServer::respond(
                    socket,
                    R"({"data":[{"model":"vision","name":"Vision","supports_vision":true}]})",
                    "application/json");
                return;
            }
            qsizetype length = 0;
            for (const auto& line : bytes->left(end).split('\n'))
                if (line.toLower().startsWith("content-length:"))
                    length = line.mid(line.indexOf(':') + 1).trimmed().toLongLong();
            if (bytes->size() < end + 4 + length)
                return;
            socket->setProperty("answered", true);
            ++requests;
            if (hold) {
                held = socket;
                return;
            }
            const QByteArray body = fail ? R"({"code":"no_formula","detail":"No formula"})"
                                         : R"({"data":{"latex":"x^2"}})";
            socket->write(QByteArray("HTTP/1.1 ") + (fail ? "422 No Formula" : "200 OK") +
                          "\r\nContent-Type: application/json\r\nContent-Length: " +
                          QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
            socket->disconnectFromHost();
        });
    });
    auto api = std::make_unique<SnowShotApiClient>(
        QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort()));
    ScreenshotRecognitionWindow window(ScreenshotRecognitionWindowActions{});
    ScreenshotRecognitionSessionActions actions;
    actions.ensureContent = [&]() { return &window; };
    ScreenshotRecognitionSessionController session(nullptr, nullptr, api.get(), actions);
    auto* screen = QGuiApplication::primaryScreen();
    require(screen != nullptr, "LaTeX recognition lifecycle fixture has a screen");
    const QRect geometry(screen->availableGeometry().topLeft() + QPoint(320, 120), QSize(360, 220));
    require(window.present({screen, nullptr, geometry, QRectF(0, 0, 240, 120)}),
            "LaTeX recognition lifecycle fixture presents");
    const auto preview = [&]() {
        return window.findChild<ScreenshotOriginalImagePreviewWindow*>();
    };
    const auto requireNoPreview = [&](const char* message) {
        QCoreApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        require(preview() == nullptr, message);
    };
    const auto requirePreviewVisible = [&]() {
        until([&] { return preview() && preview()->isVisible(); },
              "successful LaTeX recognition displays the formula preview");
    };
    const auto target = [&](const QString& key) {
        session.setTarget({key, sampleImage(), QRectF(0, 0, 240, 120)});
    };
    target(QStringLiteral("success"));
    session.activate(Mode::Latex);
    until([&] { return held != nullptr; });
    require(session.busy(Mode::Latex), "LaTeX recognition remains pending until the response");
    requireNoPreview("switching to LaTeX cannot create a preview before successful recognition");
    ConversionServer::respond(held, R"({"data":{"latex":"x^2"}})", "application/json");
    held.clear();
    hold = false;
    until([&] { return !session.busy(Mode::Latex); });
    require(requests == 1 && session.cachedRecognitionResults().latex.has_value(),
            "successful LaTeX request caches result");
    requirePreviewVisible();
    session.deactivate();
    requireNoPreview("deactivation releases the successful formula preview");
    session.activate(Mode::Latex);
    require(requests == 1 && !session.busy(), "cached reactivation does not upload");
    requirePreviewVisible();
    session.activate(Mode::Qr);
    requireNoPreview("switching recognition tools releases the formula preview");
    session.activate(Mode::Latex);
    requirePreviewVisible();
    fail = true;
    target(QStringLiteral("retry"));
    session.activate(Mode::Latex);
    until([&] { return !session.busy(); });
    require(!session.cachedRecognitionResults().latex &&
                !session.workflowState().value(QStringLiteral("error")).toString().isEmpty(),
            "failed recognition reports error without caching");
    requireNoPreview("failed LaTeX recognition cannot create or retain a preview");
    fail = false;
    session.activate(Mode::Latex);
    until([&] { return !session.busy(); });
    require(requests == 3 && session.cachedRecognitionResults().latex.has_value(),
            "reactivation retries a failed request");
    requirePreviewVisible();
    hold = true;
    target(QStringLiteral("old"));
    session.activate(Mode::Latex);
    until([&] { return held != nullptr; });
    requireNoPreview(
        "a new target cannot display the preceding formula while recognition is pending");
    session.deactivate();
    require(!session.active(), "mode exit retains no active result view");
    target(QStringLiteral("new"));
    held->write("HTTP/1.1 200 OK\r\nContent-Length: 24\r\n\r\n{\"data\":{\"latex\":\"old\"}}");
    held->disconnectFromHost();
    QCoreApplication::processEvents();
    require(!session.cachedRecognitionResults().latex && !session.busy(),
            "target changes cancel stale results");
    requireNoPreview("a stale recognition response cannot create a formula preview");
    held.clear();
    session.activate(Mode::Latex);
    until([&] { return held != nullptr; });
    api.reset();
    require(!session.busy() && !session.cachedRecognitionResults().latex,
            "provider destruction releases pending recognition");
    requireNoPreview("provider destruction cannot create a formula preview");
    session.activate(Mode::Latex);
    requireNoPreview("an unavailable recognition provider cannot create a formula preview");
}

void latexVisionPublishesProvisionalSourceBeforeCompletion() {
    using Mode = ScreenshotRecognitionSessionController::Mode;
    const snow_shot::storage::ScreenshotRecognitionModelSettings settings;
    const QString previousModel = settings.latexModel();
    const auto restore = qScopeGuard([&] { settings.setLatexModel(previousModel); });
    settings.setLatexModel(QStringLiteral("vision"));
    translation_tests::Server server;
    SnowShotApiClient api(server.url());
    ScreenshotRecognitionWindow window(ScreenshotRecognitionWindowActions{});
    ScreenshotRecognitionSessionActions actions;
    actions.ensureContent = [&] { return &window; };
    bool editingAvailable = false;
    bool canUndo = false;
    actions.setLatexEditingState = [&](const ScreenshotRecognitionLatexState& latex) {
        editingAvailable = latex.available;
        canUndo = latex.canUndo;
    };
    ScreenshotRecognitionSessionController session(nullptr, nullptr, &api, actions);
    session.setTarget({QStringLiteral("streaming-formula"), sampleImage(), QRectF(0, 0, 240, 120)});
    session.activate(Mode::Latex);
    translation_tests::waitUntil([&] { return server.streams.size() == 1; },
                                 "formula session starts a streaming vision request");
    const auto readout = [&] {
        return window.findChild<CanvasStatusReadout*>(
            QStringLiteral("screenshotModelThinkingReadout"));
    };
    server.reasoning(0, QStringLiteral("formula reasoning"));
    until([&] { return readout() && !readout()->isHidden(); },
          "formula reasoning shows the shared thinking readout");
    server.delta(0, QStringLiteral("`"));
    until([&] { return readout()->isHidden(); }, "the first formula delta hides the readout");
    server.delta(0, QStringLiteral("``la"));
    server.delta(0, QStringLiteral("tex\r\nx"));
    const auto editor = [&] {
        return window.findChild<QTextEdit*>(QStringLiteral("screenshotOcrEditor"));
    };
    until([&] { return editor() && editor()->toPlainText() == QStringLiteral("x"); },
          "source appears before completion without a fragmented opening fence");
    const QPointer<QTextDocument> streamingDocument = editor()->document();
    auto* spin = window.findChild<adqt::widgets::AdSpin*>();
    require(session.busy(Mode::Latex) && editor()->isReadOnly() && spin && spin->spinning() &&
                !editingAvailable && !canUndo &&
                session.cachedRecognitionResults().latexEntries.isEmpty() &&
                session.workflowResult().isEmpty(),
            "streamed source is read-only progress rather than an editable or persisted result");
    server.delta(0, QStringLiteral("+\\frac{a}"));
    until([&] { return editor()->toPlainText() == QStringLiteral("x+\\frac{a}"); },
          "incomplete LaTeX source is displayed incrementally");
    require(editor()->document() == streamingDocument,
            "streaming updates mutate the bound document instead of replacing the editor");
    server.delta(0, QStringLiteral("{b}\n`"));
    until([&] { return editor()->toPlainText() == QStringLiteral("x+\\frac{a}{b}"); },
          "a fragmented closing fence never enters the formula source");
    server.delta(0, QStringLiteral("``"));
    server.finish(0);
    until([&] { return !session.busy(Mode::Latex); }, "formula streaming completes");
    const QString finalSource = QStringLiteral("x+\\frac{a}{b}");
    require(editor() && !editor()->isReadOnly() && editor()->toPlainText() == finalSource &&
                editingAvailable && !canUndo && !spin->spinning() &&
                session.cachedRecognitionResults().latexEntries.size() == 1 &&
                session.workflowResult().value(QStringLiteral("text")) == finalSource,
            "completion installs the normalized editable result with no generated undo steps");
    require(streamingDocument.isNull(), "the editor safely releases its provisional document");
    session.undoTextEdit();
    require(session.latexDraft() == finalSource,
            "undo after completion cannot restore an intermediate formula");
    session.setTextDraft(QStringLiteral("edited"));
    session.undoTextEdit();
    require(session.latexDraft() == finalSource,
            "the first user edit undoes to the complete recognized formula");
}

void latexVisionRetiresProvisionalOutput() {
    using Mode = ScreenshotRecognitionSessionController::Mode;
    const snow_shot::storage::ScreenshotRecognitionModelSettings settings;
    const QString previousModel = settings.latexModel();
    const auto restore = qScopeGuard([&] { settings.setLatexModel(previousModel); });
    for (int variant = 0; variant < 7; ++variant) {
        settings.setLatexModel(QStringLiteral("vision"));
        translation_tests::Server server;
        auto api = std::make_unique<SnowShotApiClient>(server.url());
        ScreenshotRecognitionWindow window(ScreenshotRecognitionWindowActions{});
        ScreenshotRecognitionSessionActions actions;
        actions.ensureContent = [&] { return &window; };
        auto session = std::make_unique<ScreenshotRecognitionSessionController>(nullptr, nullptr,
                                                                                api.get(), actions);
        session->setTarget(
            {QStringLiteral("retired-formula"), sampleImage(), QRectF(0, 0, 240, 120)});
        session->activate(Mode::Latex);
        translation_tests::waitUntil([&] { return server.streams.size() == 1; },
                                     "retirement fixture starts a formula stream");
        const auto readout = [&] {
            return window.findChild<CanvasStatusReadout*>(
                QStringLiteral("screenshotModelThinkingReadout"));
        };
        if (variant == 6) {
            server.reasoning(0, QStringLiteral("formula reasoning"));
            until([&] { return readout() && !readout()->isHidden(); },
                  "formula reasoning is visible before deactivation");
        }
        server.delta(0, QStringLiteral("x+\\frac{a}{"));
        if (variant != 6) {
            until(
                [&] {
                    auto* editor =
                        window.findChild<QTextEdit*>(QStringLiteral("screenshotOcrEditor"));
                    return editor && editor->toPlainText() == QStringLiteral("x+\\frac{a}{");
                },
                "retirement fixture displays provisional source");
        }
        const auto snapshot = session->cachedRecognitionResults();
        require(snapshot.latexEntries.isEmpty(),
                "partial formulas never enter recognition snapshots");
        if (variant == 0)
            server.fail(0);
        else if (variant == 1)
            server.finish(0); // Complete transport, incomplete formula.
        else if (variant == 2)
            session->setRecognitionModel(QStringLiteral("general"));
        else if (variant == 3)
            session->setTarget(
                {QStringLiteral("new-target"), sampleImage(), QRectF(0, 0, 240, 120)});
        else if (variant == 4)
            api.reset();
        else if (variant == 5)
            session.reset();
        else {
            session->deactivate();
            require(readout()->isHidden(), "deactivating formula recognition clears thinking");
        }
        translation_tests::waitUntil([&] { return server.disconnected(0); },
                                     "retiring formula progress cancels its transport");
        // The peer can disconnect before the client handles finished, and preview widgets
        // deliberately use deleteLater when recognition tears down their event handlers.
        const auto message =
            QStringLiteral("retired formula variant %1 releases its editor and preview")
                .arg(variant)
                .toStdString();
        until(
            [&] {
                return window.findChild<QTextEdit*>(QStringLiteral("screenshotOcrEditor")) ==
                           nullptr &&
                       window.findChild<ScreenshotOriginalImagePreviewWindow*>() == nullptr;
            },
            message.c_str());
        if (session) {
            require(session->cachedRecognitionResults().latexEntries.isEmpty(),
                    "failure or cancellation never commits partial formula output");
            if (variant == 0 || variant == 1 || variant == 4)
                require(!session->busy(Mode::Latex) && !session->workflowState()
                                                            .value(QStringLiteral("error"))
                                                            .toString()
                                                            .isEmpty(),
                        "failed formula progress settles with the existing recognition error");
        }
    }
}

void latexPendingResultReplacesBorrowedDocumentSafely() {
    using Mode = ScreenshotRecognitionSessionController::Mode;
    QTcpServer server;
    require(server.listen(QHostAddress::LocalHost), "LaTeX replacement fixture listens");
    QPointer<QTcpSocket> held;
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&]() {
        auto* socket = server.nextPendingConnection();
        auto bytes = std::make_shared<QByteArray>();
        QObject::connect(socket, &QTcpSocket::readyRead, &server, [&, socket, bytes]() {
            *bytes += socket->readAll();
            const auto end = bytes->indexOf("\r\n\r\n");
            if (end < 0)
                return;
            if (bytes->startsWith("GET /api/v2/chat/models ")) {
                socket->setProperty("answered", true);
                ConversionServer::respond(
                    socket,
                    R"({"data":[{"model":"vision","name":"Vision","supports_vision":true}]})",
                    "application/json");
                return;
            }
            qsizetype length = 0;
            for (const auto& line : bytes->left(end).split('\n'))
                if (line.toLower().startsWith("content-length:"))
                    length = line.mid(line.indexOf(':') + 1).trimmed().toLongLong();
            if (bytes->size() >= end + 4 + length)
                held = socket;
        });
    });
    SnowShotApiClient api(QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort()));
    ScreenshotRecognitionWindow window(ScreenshotRecognitionWindowActions{});
    ScreenshotRecognitionSessionActions actions;
    actions.ensureContent = [&]() { return &window; };
    ScreenshotRecognitionSessionController session(nullptr, nullptr, &api, actions);
    const QString key = QStringLiteral("latex-pending-seed");
    session.setTarget({key, sampleImage(), QRectF(0, 0, 240, 120)});
    session.activate(Mode::Latex);
    until([&]() { return held != nullptr; });
    ScreenshotRecognitionResults seed;
    seed.key = key;
    seed.latex = SnowShotLatexResult{QStringLiteral("a\r\n+b"), {}, {}};
    session.seedRecognitionResults(seed);
    auto* editor = window.findChild<QTextEdit*>(QStringLiteral("screenshotOcrEditor"));
    require(editor && session.busy(),
            "active seeding attaches a source while recognition is pending");
    auto* originalDocument = editor->document();
    QPointer<QTextDocument> originalGuard(originalDocument);
    bool oldDocumentRetired = false;
    QObject::connect(originalDocument, &QObject::destroyed, &window, [&]() {
        const auto* currentEditor =
            window.findChild<QTextEdit*>(QStringLiteral("screenshotOcrEditor"));
        require(currentEditor && currentEditor->document() != originalDocument,
                "a replaced source document must outlive the editor's detach");
        oldDocumentRetired = true;
    });
    QTextCursor cursor(originalDocument);
    cursor.movePosition(QTextCursor::End);
    cursor.insertText(QStringLiteral("+c"));
    require(session.latexDraft() == QStringLiteral("a\r\n+b+c"),
            "the seeded document remains editable while the request is pending");
    const QByteArray body = R"({"data":{"latex":"x^2"}})";
    held->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
    held->disconnectFromHost();
    until([&]() { return !session.busy(); });
    editor = window.findChild<QTextEdit*>(QStringLiteral("screenshotOcrEditor"));
    require(editor && editor->toPlainText() == QStringLiteral("x^2") &&
                session.latexDraft() == QStringLiteral("x^2") &&
                session.fileExportSnapshot()->source == QStringLiteral("x^2") &&
                oldDocumentRetired && originalGuard.isNull(),
            "late recognition safely rebinds the editor before retiring the seeded source");
}

void latexRepeatedSeedingPreservesBaselineAndHistory() {
    using Mode = ScreenshotRecognitionSessionController::Mode;
    ScreenshotRecognitionWindow window(ScreenshotRecognitionWindowActions{});
    ScreenshotRecognitionSessionActions actions;
    actions.ensureContent = [&]() { return &window; };
    ScreenshotRecognitionSessionController session(nullptr, nullptr, nullptr, actions);
    ScreenshotRecognitionResults initial;
    initial.key = QStringLiteral("latex-repeated-seed");
    const QString original = QStringLiteral("\\alpha\r\n+\u00a0a");
    initial.latex = SnowShotLatexResult{original, {}, {}};
    session.setTarget({initial.key, sampleImage(), QRectF(0, 0, 240, 120)});
    session.seedRecognitionResults(initial);
    session.activate(Mode::Latex);
    auto* editor = window.findChild<QTextEdit*>(QStringLiteral("screenshotOcrEditor"));
    require(editor != nullptr, "repeated LaTeX seeding fixture exposes an editor");
    QPointer<QTextDocument> sourceDocument(editor->document());
    const QString edited = original + QStringLiteral("+x");
    session.setTextDraft(edited);
    ScreenshotRecognitionResults repeated;
    repeated.key = initial.key;
    repeated.latex = SnowShotLatexResult{QStringLiteral("\\beta\u2028+b"), {}, {}};
    repeated.latexDraft = QStringLiteral("\\gamma\u2029+c");
    session.seedRecognitionResults(repeated);
    const auto cached = session.cachedRecognitionResults();
    require(sourceDocument && editor->document() == sourceDocument && cached.latex &&
                cached.latex->latex == original && cached.latexDraft == edited &&
                session.latexDraft() == edited,
            "repeated seeding preserves the paired recognized baseline and edited document");
    session.undoTextEdit();
    require(session.latexDraft() == original && !session.cachedRecognitionResults().latexDraft,
            "repeated seeding preserves formula undo history and its original exact source");
    session.redoTextEdit();
    require(session.latexDraft() == edited, "repeated seeding preserves formula redo history");
    require(session.editWorkflow({{QStringLiteral("action"), QStringLiteral("reset_text")}}) &&
                session.latexDraft() == cached.latex->latex,
            "reset restores the same recognition baseline exported by the cached snapshot");
}

void latexSourcePreservesWhitespace() {
    using Mode = ScreenshotRecognitionSessionController::Mode;
    const QString source = QStringLiteral("\\text{a\u00a0b}\r\n+x\u2028+y\u2029+z\r+1\n");
    ScreenshotRecognitionWindow window(ScreenshotRecognitionWindowActions{});
    ScreenshotRecognitionSessionActions actions;
    actions.ensureContent = [&]() { return &window; };
    ScreenshotRecognitionSessionController session(nullptr, nullptr, nullptr, actions);
    session.setTarget({QStringLiteral("latex-whitespace"), sampleImage(), QRectF(0, 0, 240, 120)});
    ScreenshotRecognitionResults seed;
    seed.key = QStringLiteral("latex-whitespace");
    seed.latex = SnowShotLatexResult{source, {}, {}};
    session.seedRecognitionResults(seed);
    session.activate(Mode::Latex);
    auto* editor = window.findChild<QTextEdit*>(QStringLiteral("screenshotOcrEditor"));
    require(editor && editor->document()->toPlainText() != source,
            "fixture includes whitespace normalized by QTextDocument");
    const auto sourceIs = [&](const QString& expected) {
        require(!editor->textCursor().hasSelection(),
                "whole-source checks require no active editor selection");
        const auto file = session.fileExportSnapshot();
        const auto mime = session.recognitionClipboardMimeData();
        return session.latexDraft() == expected && mime && mime->text() == expected && file &&
               file->source == expected &&
               session.workflowResult().value(QStringLiteral("text")).toString() == expected;
    };
    const auto verifyCopy = [&](const QString& expected, const char* message) {
        const QString sentinel = QStringLiteral("LaTeX clipboard sentinel");
        QApplication::clipboard()->setText(sentinel);
        const auto mime = session.recognitionClipboardMimeData();
        require(mime && mime->text() == expected, message);
        require(QApplication::clipboard()->text() == sentinel,
                "LaTeX clipboard payload creation must not modify the system clipboard");
        require(window.copyVisibleContentToClipboard() &&
                    QApplication::clipboard()->text() == expected,
                message);
    };
    require(sourceIs(source) && !session.cachedRecognitionResults().latexDraft,
            "recognized whitespace remains verbatim through every source export");
    QTextCursor copyCursor(editor->document());
    editor->setTextCursor(copyCursor);
    verifyCopy(source, "LaTeX copy without a selection preserves every original source character");
    copyCursor.select(QTextCursor::Document);
    editor->setTextCursor(copyCursor);
    verifyCopy(source, "LaTeX Select All copy preserves CRLF, NBSP and Unicode separators");
    const QString raw = editor->document()->toRawText();
    copyCursor.setPosition(static_cast<int>(raw.indexOf(QLatin1Char('a'))));
    copyCursor.setPosition(static_cast<int>(raw.indexOf(QLatin1Char('z')) + 1),
                           QTextCursor::KeepAnchor);
    editor->setTextCursor(copyCursor);
    const qsizetype sourceStart = source.indexOf(QLatin1Char('a'));
    const QString selectedSource =
        source.mid(sourceStart, source.indexOf(QLatin1Char('z')) + 1 - sourceStart);
    verifyCopy(selectedSource, "partial LaTeX copy maps document positions to exact source spans");
    const auto selectedFile = session.fileExportSnapshot();
    require(selectedFile && selectedFile->source == source && session.latexDraft() == source &&
                session.workflowResult().value(QStringLiteral("text")).toString() == source,
            "LaTeX selection copying leaves whole-source exports unchanged");
    copyCursor.setPosition(static_cast<int>(raw.indexOf(QLatin1Char('z')) + 1));
    copyCursor.setPosition(static_cast<int>(raw.indexOf(QLatin1Char('a'))),
                           QTextCursor::KeepAnchor);
    editor->setTextCursor(copyCursor);
    verifyCopy(selectedSource, "reversed LaTeX selections preserve the same exact source span");
    const int paragraphPosition = static_cast<int>(raw.indexOf(QChar::ParagraphSeparator));
    require(paragraphPosition >= 0, "LaTeX copy fixture contains a normalized CRLF paragraph");
    copyCursor.setPosition(paragraphPosition);
    copyCursor.setPosition(paragraphPosition + 1, QTextCursor::KeepAnchor);
    editor->setTextCursor(copyCursor);
    verifyCopy(QStringLiteral("\r\n"),
               "copying one document paragraph preserves the source CRLF pair");
    copyCursor.clearSelection();
    editor->setTextCursor(copyCursor);
    verifyCopy(source, "clearing the LaTeX selection restores exact whole-source copying");

    QString edited = source;
    QTextCursor cursor(editor->document());
    cursor.setPosition(static_cast<int>(editor->document()->toRawText().indexOf(QChar(0x00a0))));
    cursor.insertText(QStringLiteral("X"));
    edited.insert(edited.indexOf(QChar(0x00a0)), QStringLiteral("X"));
    require(sourceIs(edited), "native insertion preserves adjacent NBSP and all line separators");
    const auto separator =
        static_cast<int>(editor->document()->toRawText().indexOf(QChar::ParagraphSeparator));
    cursor.setPosition(separator);
    cursor.setPosition(separator + 1, QTextCursor::KeepAnchor);
    cursor.removeSelectedText();
    edited.remove(edited.indexOf(QStringLiteral("\r\n")), 2);
    require(sourceIs(edited), "native paragraph deletion consumes exactly its retained CRLF pair");
    cursor.movePosition(QTextCursor::End);
    cursor.insertText(QStringLiteral("\n"));
    edited += QLatin1Char('\n');
    require(sourceIs(edited), "new paragraphs use LF while untouched source spans stay exact");
    session.undoTextEdit();
    require(sourceIs(edited.chopped(1)), "undo preserves original line separator spelling");
    session.redoTextEdit();
    require(sourceIs(edited), "redo preserves original line separator spelling");

    const QString replacement = QStringLiteral("\\alpha\r\n+\u00a0x\u2028+y\u2029+z\r");
    require(session.editWorkflow({{QStringLiteral("action"), QStringLiteral("set_text")},
                                  {QStringLiteral("text"), replacement}}) &&
                sourceIs(replacement) &&
                session.cachedRecognitionResults().latexDraft == replacement,
            "workflow replacement and persisted draft retain exact source whitespace");
    session.undoTextEdit();
    require(sourceIs(edited), "workflow undo restores the native source without normalization");
    session.redoTextEdit();
    require(sourceIs(replacement),
            "workflow redo restores the supplied source without normalization");
    require(session.editWorkflow({{QStringLiteral("action"), QStringLiteral("reset_text")}}) &&
                sourceIs(source) && !session.cachedRecognitionResults().latexDraft,
            "reset restores the exact recognized baseline and clears the persisted draft");

    QTextCursor lineBreak(editor->document());
    lineBreak.setPosition(paragraphPosition);
    lineBreak.setPosition(paragraphPosition + 1, QTextCursor::KeepAnchor);
    editor->setTextCursor(lineBreak);
    session.detachForCopy(
        ScreenshotRecognitionCopy::Result, false,
        ScreenshotClipboardService::reservePublication(QApplication::clipboard()));
    bool copied = false;
    session.prepareBackgroundCopy([&](auto mime, const QString& error) {
        require(mime && mime->text() == u"\r\n" && error.isEmpty(),
                "a detached result preserves an explicitly selected LaTeX line break");
        copied = true;
    });
    until([&] { return copied; });

    ScreenshotOcrTextEditingSession detached(source, true);
    QTextCursor detachedCursor(detached.document());
    detachedCursor.setPosition(
        static_cast<int>(detached.document()->toRawText().indexOf(QChar(0x00a0)) + 1));
    detachedCursor.insertText(QStringLiteral("Y"));
    QString detachedExpected = source;
    detachedExpected.insert(detachedExpected.indexOf(QChar(0x00a0)) + 1, QStringLiteral("Y"));
    require(detached.text() == detachedExpected,
            "headless document edits also retain untouched source spans");
    ScreenshotOcrTextEditingSession repeated(QStringLiteral("a\r\n\r\n\nb"), true);
    static_cast<void>(repeated.document()->documentLayout());
    QTextCursor repeatedCursor(repeated.document());
    repeatedCursor.setPosition(2);
    repeatedCursor.deleteChar();
    require(repeated.text() == QStringLiteral("a\r\n\nb"),
            "native deletion identifies the correct span among repeated normalized paragraphs");
    ScreenshotOcrTextEditingSession textRecognition(source);
    require(textRecognition.text() == textRecognition.document()->toPlainText(),
            "OCR editing keeps its existing plain-text normalization");
    QTextEdit survivingEditor;
    bool documentDestroyed = false;
    auto transient = std::make_unique<ScreenshotOcrTextEditingSession>(source, true);
    survivingEditor.setDocument(transient->document());
    QObject::connect(transient->document(), &QObject::destroyed, &survivingEditor,
                     [&]() { documentDestroyed = true; });
    QTextCursor transientCursor(transient->document());
    transientCursor.insertText(QStringLiteral("X"));
    survivingEditor.setDocument(nullptr);
    transient.reset();
    require(documentDestroyed && survivingEditor.toPlainText().isEmpty(),
            "detached session teardown preserves the editor and external destruction observers");
}

void latexKeyboardHistoryRoutesToSession() {
    using Mode = ScreenshotRecognitionSessionController::Mode;
    QPointer<ScreenshotRecognitionSessionController> activeSession;
    int undoCallbacks = 0;
    int redoCallbacks = 0;
    int copyCallbacks = 0;
    ScreenshotRecognitionWindowActions windowActions;
    windowActions.handleUndoTextEdit = [&]() {
        require(activeSession != nullptr, "LaTeX keyboard undo has a live session");
        ++undoCallbacks;
        activeSession->undoTextEdit();
    };
    windowActions.handleRedoTextEdit = [&]() {
        require(activeSession != nullptr, "LaTeX keyboard redo has a live session");
        ++redoCallbacks;
        activeSession->redoTextEdit();
    };
    windowActions.resultCopied = [&]() { ++copyCallbacks; };
    ScreenshotRecognitionWindow window(windowActions);
    ScreenshotRecognitionSessionActions actions;
    actions.ensureContent = [&]() { return &window; };
    ScreenshotRecognitionSessionController session(nullptr, nullptr, nullptr, actions);
    activeSession = &session;
    const QString original = QStringLiteral("\\alpha");
    ScreenshotRecognitionResults seed;
    seed.key = QStringLiteral("latex-keyboard-history");
    seed.latex = SnowShotLatexResult{original, {}, {}};
    session.setTarget({seed.key, sampleImage(), QRectF(0, 0, 240, 120)});
    session.seedRecognitionResults(seed);
    session.activate(Mode::Latex);
    auto* editor = window.findChild<QTextEdit*>(QStringLiteral("screenshotOcrEditor"));
    require(editor != nullptr, "LaTeX keyboard fixture attaches the source editor");
    auto* screen = QGuiApplication::primaryScreen();
    require(screen != nullptr, "LaTeX keyboard fixture has a screen");
    const QRect geometry(screen->availableGeometry().topLeft() + QPoint(320, 120), QSize(360, 220));
    require(window.present({screen, nullptr, geometry, QRectF(0, 0, 240, 120)}),
            "LaTeX keyboard fixture presents the selection and source editor");
    // The offscreen platform activates passive tool windows on their first show.
    // Settle the companion before focusing the input whose shortcuts are under test.
    until(
        [&]() {
            const auto* preview = window.findChild<ScreenshotOriginalImagePreviewWindow*>();
            return preview && preview->isVisible() && preview->accessibleDescription().isEmpty();
        },
        "LaTeX keyboard fixture's initial formula preview did not settle");
    window.activateWindow();
    editor->setFocus();
    until([&]() { return editor->hasFocus(); },
          "LaTeX keyboard fixture's presented source editor did not receive focus");
    QTextCursor cursor(editor->document());
    cursor.movePosition(QTextCursor::End);
    cursor.insertText(QStringLiteral("+x"));
    const QString edited = original + QStringLiteral("+x");
    require(session.latexDraft() == edited, "keyboard fixture records a native source edit");
    const auto sendStandardKey = [&](QKeySequence::StandardKey standard) {
        const auto bindings = QKeySequence::keyBindings(standard);
        require(!bindings.isEmpty() && bindings.front().count() == 1,
                "LaTeX source editing has a platform standard shortcut");
        const auto combination = bindings.front()[0];
        PhysicalKeyEvent press(QEvent::KeyPress, combination.key(),
                               combination.keyboardModifiers());
        QApplication::sendEvent(editor, &press);
        PhysicalKeyEvent release(QEvent::KeyRelease, combination.key(),
                                 combination.keyboardModifiers());
        QApplication::sendEvent(editor, &release);
    };
    sendStandardKey(QKeySequence::Undo);
    require(undoCallbacks == 1 && redoCallbacks == 0 && session.latexDraft() == original &&
                editor->toPlainText() == original,
            "focused LaTeX Undo invokes the window callback and session history");
    sendStandardKey(QKeySequence::Redo);
    require(undoCallbacks == 1 && redoCallbacks == 1 && session.latexDraft() == edited &&
                editor->toPlainText() == edited,
            "focused LaTeX Redo invokes the window callback and session history");
    const QString exactSource = QStringLiteral("\\text{a\u00a0b}\r\n+x\u2028+y\u2029+z\r+w\n");
    session.setTextDraft(exactSource);
    const QString raw = editor->document()->toRawText();
    QTextCursor selection(editor->document());
    selection.setPosition(static_cast<int>(raw.indexOf(QLatin1Char('a'))));
    selection.setPosition(static_cast<int>(raw.indexOf(QLatin1Char('z')) + 1),
                          QTextCursor::KeepAnchor);
    editor->setTextCursor(selection);
    const qsizetype sourceStart = exactSource.indexOf(QLatin1Char('a'));
    const QString selectedSource =
        exactSource.mid(sourceStart, exactSource.indexOf(QLatin1Char('z')) + 1 - sourceStart);
    QApplication::clipboard()->setText(QStringLiteral("clipboard sentinel"));
    sendStandardKey(QKeySequence::Copy);
    require(QApplication::clipboard()->text() == selectedSource && copyCallbacks == 0 &&
                session.active() && session.latexDraft() == exactSource,
            "LaTeX keyboard Copy preserves a selected source span without finishing capture");
    bool contextCopyTriggered = false;
    QApplication::clipboard()->setText(QStringLiteral("clipboard sentinel"));
    QTimer::singleShot(0, &window, [&]() {
        auto* menu = window.findChild<adqt::widgets::AdContextMenu*>(
            QStringLiteral("screenshotTextEditorContextMenu"));
        require(menu && !menu->actions().isEmpty() && menu->actions().first()->isEnabled(),
                "selected LaTeX source exposes the local context Copy action");
        menu->actions().first()->trigger();
        contextCopyTriggered = true;
        menu->close();
    });
    const QPoint menuPosition = editor->viewport()->rect().center();
    QContextMenuEvent context(QContextMenuEvent::Mouse, menuPosition,
                              editor->viewport()->mapToGlobal(menuPosition));
    QApplication::sendEvent(editor->viewport(), &context);
    // AdContextMenu::popupAt returns before the queued action runs.
    until([&] { return contextCopyTriggered; }, "LaTeX context Copy action did not run");
    require(context.isAccepted() && QApplication::clipboard()->text() == selectedSource &&
                copyCallbacks == 0,
            "LaTeX context Copy preserves the selected source without finishing capture");
    window.activateWindow();
    editor->setFocus();
    until([&]() { return editor->hasFocus(); },
          "LaTeX source editor did not regain focus after its context menu");
    sendStandardKey(QKeySequence::SelectAll);
    QApplication::clipboard()->setText(QStringLiteral("clipboard sentinel"));
    sendStandardKey(QKeySequence::Copy);
    require(QApplication::clipboard()->text() == exactSource && copyCallbacks == 0,
            "LaTeX keyboard Select All and Copy preserve the complete exact source");
    selection = editor->textCursor();
    selection.clearSelection();
    editor->setTextCursor(selection);
    QApplication::clipboard()->setText(QStringLiteral("clipboard sentinel"));
    sendStandardKey(QKeySequence::Copy);
    require(QApplication::clipboard()->text() == exactSource && copyCallbacks == 0 &&
                session.active(),
            "LaTeX keyboard Copy without a selection stays local and preserves the whole source");
    session.deactivate();
    window.hide();
}

void runLatexRecognitionTests() {
    const snow_shot::storage::ScreenshotRecognitionModelSettings modelSettings;
    const QString previousModel = modelSettings.latexModel();
    const auto restoreModel = qScopeGuard([&] { modelSettings.setLatexModel(previousModel); });
    // These lifecycle regressions explicitly exercise the retained dedicated API contract.
    modelSettings.setLatexModel(screenshotDedicatedRecognitionModelId());
    initializeRecognitionTestFonts();
    latexSessionRequestsAreIsolated();
    latexPendingResultReplacesBorrowedDocumentSafely();
    latexRepeatedSeedingPreservesBaselineAndHistory();
    latexSourcePreservesWhitespace();
    latexKeyboardHistoryRoutesToSession();
    latexVisionPublishesProvisionalSourceBeforeCompletion();
    latexVisionRetiresProvisionalOutput();
    using Mode = ScreenshotRecognitionSessionController::Mode;
    namespace layout = snow_shot::presentation::toolbar_layout;
    using Kind = snow_shot::storage::ScreenshotToolbarLayoutKind;
    const QString source = QStringLiteral("\\frac{a_b}{c^2} <x> & \\alpha\n+1");
    ScreenshotRecognitionWindow window(ScreenshotRecognitionWindowActions{});
    ScreenshotRecognitionSessionActions actions;
    actions.ensureContent = [&]() { return &window; };
    ScreenshotRecognitionSessionController session(nullptr, nullptr, nullptr, actions);
    session.setTarget({QStringLiteral("latex-image"), sampleImage(), QRectF(0, 0, 240, 120)});
    ScreenshotRecognitionResults seed;
    seed.key = QStringLiteral("latex-image");
    seed.latex = SnowShotLatexResult{source, {}, {}};
    session.seedRecognitionResults(seed);
    session.activate(Mode::Latex);
    auto* editor = window.findChild<QTextEdit*>(QStringLiteral("screenshotOcrEditor"));
    require(editor && !editor->isReadOnly() && editor->toPlainText() == source,
            "LaTeX opens an editable source document without interpreting source");
    QPointer<QTextDocument> sourceDocument(editor->document());
    require(session.recognitionClipboardMimeData()->text() == source,
            "LaTeX clipboard source is verbatim");
    const auto file = session.fileExportSnapshot();
    require(file && file->kind == ScreenshotRecognitionFileKind::Latex && file->source == source,
            "LaTeX saves as text");
    session.setShowOriginalImage(true);
    require(session.showOriginalImage() && session.recognitionClipboardMimeData()->text() == source,
            "original image toggle retains source");
    session.activate(Mode::Latex);
    editor = window.findChild<QTextEdit*>(QStringLiteral("screenshotOcrEditor"));
    require(editor && sourceDocument && editor->document() == sourceDocument && !session.busy() &&
                session.workflowResult().value(QStringLiteral("text")).toString() == source,
            "reactivation reuses the cached source document in the current editor");
    const auto snapshot = session.recognitionResultsSnapshot();
    require(snapshot.latex && snapshot.visibleLatex, "snapshot preserves visible LaTeX result");
    ScreenshotRecognitionSessionController pinned(nullptr, nullptr, nullptr, {});
    pinned.setTarget({seed.key, sampleImage(), QRectF(0, 0, 240, 120)});
    pinned.seedRecognitionResults(snapshot);
    pinned.activate(Mode::Latex);
    require(pinned.recognitionClipboardMimeData()->text() == source,
            "pin transfer needs no API call");
    const QString edited = QStringLiteral("\\frac{x+1}{y} \\text{edited}\n");
    int changes = 0;
    QObject::connect(&session, &ScreenshotRecognitionSessionController::recognitionResultsChanged,
                     &window, [&]() { ++changes; });
    QTextCursor cursor(editor->document());
    cursor.select(QTextCursor::Document);
    cursor.insertText(edited);
    require(changes > 0 && session.latexDraft() == edited &&
                session.workflowResult().value(QStringLiteral("text")) == edited &&
                session.recognitionClipboardMimeData()->text() == edited &&
                session.fileExportSnapshot()->source == edited,
            "direct document edits reach persistence, workflow, clipboard and save source");
    require(session.cachedRecognitionResults().latex->latex == source &&
                session.cachedRecognitionResults().latexDraft == edited,
            "edited LaTeX preserves the successful recognition baseline");
    session.undoTextEdit();
    require(session.latexDraft() == source, "LaTeX undo restores the original source");
    session.redoTextEdit();
    require(session.latexDraft() == edited, "LaTeX redo restores the edited source");
    session.deactivate();
    session.activate(Mode::Latex);
    editor = window.findChild<QTextEdit*>(QStringLiteral("screenshotOcrEditor"));
    require(editor && sourceDocument && editor->document() == sourceDocument &&
                editor->toPlainText() == edited && !session.busy(),
            "reactivation preserves the document, edit and history without recognition");
    require(session.editWorkflow({{QStringLiteral("action"), QStringLiteral("set_text")},
                                  {QStringLiteral("text"), QString()}}),
            "LaTeX workflow accepts an empty draft");
    const auto emptySnapshot = session.recognitionResultsSnapshot();
    require(emptySnapshot.latex && emptySnapshot.latex->succeeded() && emptySnapshot.latexDraft &&
                emptySnapshot.latexDraft->isEmpty() &&
                session.workflowState().value(QStringLiteral("editing")).toBool(),
            "an empty edit remains a recognized editable result");
    ScreenshotRecognitionSessionController emptyTransfer(nullptr, nullptr, nullptr, {});
    emptyTransfer.setTarget({seed.key, sampleImage(), QRectF(0, 0, 240, 120)});
    emptyTransfer.seedRecognitionResults(emptySnapshot);
    emptyTransfer.activate(Mode::Latex);
    require(emptyTransfer.recognitionClipboardMimeData()->text().isEmpty() &&
                emptyTransfer.fileExportSnapshot()->source.isEmpty() &&
                emptyTransfer.editWorkflow(
                    {{QStringLiteral("action"), QStringLiteral("reset_text")}}) &&
                emptyTransfer.latexDraft() == source,
            "headless transfer preserves empty source and reset baseline");
    require(!session.editWorkflow({{QStringLiteral("action"), QStringLiteral("format")},
                                   {QStringLiteral("value"), QStringLiteral("smart")}}),
            "LaTeX source does not accept text recognition transforms");
    require(session.editWorkflow({{QStringLiteral("action"), QStringLiteral("reset_text")}}) &&
                session.latexDraft() == source,
            "reset restores recognized LaTeX exactly");
    session.setTarget({QStringLiteral("other"), sampleImage(), QRectF(0, 0, 240, 120)});
    require(!session.cachedRecognitionResults().latex, "another target cannot reuse this formula");
    for (const auto kind : {Kind::ActionTools, Kind::PinnedActionTools}) {
        snow_shot::storage::ScreenshotToolbarLayout old;
        old.positions = {{QStringLiteral("convert-to-html"), QStringLiteral("convert-to-markdown"),
                          QStringLiteral("barcode-recognition")}};
        const auto migrated = layout::normalizedLayout(old, kind);
        require(migrated.positions.front().at(2) == QStringLiteral("latex-recognition"),
                "migration inserts LaTeX immediately after Markdown");
        snow_shot::storage::ScreenshotToolbarLayout previousDefault;
        previousDefault.positions = {
            {QStringLiteral("convert-to-html"), QStringLiteral("latex-recognition"),
             QStringLiteral("convert-to-markdown"), QStringLiteral("barcode-recognition"),
             QStringLiteral("table-recognition")}};
        const auto updated = layout::normalizedLayout(previousDefault, kind);
        require(updated.positions.front().at(1) == QStringLiteral("convert-to-markdown") &&
                    updated.positions.front().at(2) == QStringLiteral("latex-recognition"),
                "previous default moves LaTeX to Markdown's left in the reversed popup");
        old.hidden = {QStringLiteral("latex-recognition")};
        const auto hidden = layout::normalizedLayout(old, kind);
        require(hidden.hidden.contains(QStringLiteral("latex-recognition")) &&
                    !hidden.positions.front().contains(QStringLiteral("latex-recognition")),
                "explicitly hidden LaTeX stays hidden");
    }
}
