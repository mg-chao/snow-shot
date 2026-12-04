#include "translation_test_support.h"
#include "snow_shot/storage/configurationstore.h"
#include "snow_shot/translation/freetranslation.h"
#include "snow_shot/translation/translationlanguages.h"
#include "snow_shot/translation/translationservice.h"
#include "../src/network/freetranslationprotocol.h"

#include <QDateTime>
#include <QFile>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QTimer>
#include <QTranslator>
#include <algorithm>
#include <memory>

using namespace translation_tests;
using namespace snow_shot::translation;
using snow_shot::storage::ConfigurationStore;

class SnowShotApiClientTestAccess {
  public:
    static void endpoint(SnowShotApiClient& client, const QString& url) {
        client.m_freeTranslationBaseUrl = url;
    }
    static qsizetype requests(const SnowShotApiClient& client) {
        return client.m_requests.size();
    }
    static void timeout(SnowShotApiClient& client) {
        for (auto* timer : client.findChildren<QTimer*>())
            if (timer->isActive())
                timer->setInterval(1);
    }
    static void durations(SnowShotApiClient& client, int firstTextMs, int deadlineMs = 120'000) {
        client.m_freeTranslationFirstTextMs = firstTextMs;
        client.m_freeTranslationDeadlineMs = deadlineMs;
    }
    static void expireCooldown(SnowShotApiClient& client) {
        require(client.m_freeTranslationCooldownUntilMs > client.m_builtinChatClock.elapsed(),
                "the client is in cooldown");
        client.m_freeTranslationCooldownUntilMs = client.m_builtinChatClock.elapsed();
    }
    static bool coolingDown(const SnowShotApiClient& client) {
        return client.m_freeTranslationCooldownUntilMs > client.m_builtinChatClock.elapsed();
    }
};

namespace {
using snow_shot::network::freeTranslationFallbackModel;
using snow_shot::network::freeTranslationPrimaryModel;

const QString modelKey = QStringLiteral("screenshot_translation/model");
const QString message = QStringLiteral(
    "The free translation service may no longer be available. Please update the app or report "
    "the issue");

SnowShotTranslationRequest request() {
    return {freeTranslationId, QStringLiteral("auto"), QStringLiteral("zh-Hant"),
            QStringLiteral("Hello\nworld")};
}

void configure(Server& server, SnowShotApiClient& client) {
    server.streamPath = QByteArrayLiteral("/v1/chat/completions");
    SnowShotApiClientTestAccess::endpoint(client, server.url() + QStringLiteral("/v1"));
}

struct PendingTranslation {
    QObject owner;
    QString output;
    SnowShotTranslationResult result;
    int completions = 0;

    SnowShotApiClient::RequestToken start(SnowShotApiClient& client) {
        const auto token = client.streamTranslation(
            request(), &owner, [this](const QString& delta) { output += delta; },
            [this](SnowShotTranslationResult outcome) {
                result = std::move(outcome);
                ++completions;
            });
        require(token != 0, "start a free translation request");
        return token;
    }
};

void expectModel(const Server& server, int index, const QString& model) {
    waitUntil([&] { return server.streams.size() > index; }, "expected model request arrives");
    require(server.streams.at(index).body.value(QStringLiteral("model")) == model,
            "request uses the expected wire model");
}

void translate(Server& server, int index, const QString& text = QStringLiteral("translated")) {
    server.delta(index, text);
    server.finish(index);
}

QByteArray response(const QByteArray& status, const QByteArray& body,
                    const QByteArray& headers = {}) {
    return "HTTP/1.1 " + status + "\r\n" + headers +
           "Content-Length: " + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" +
           body;
}

void requestAndStreaming() {
    Server server;
    SnowShotApiClient client{QString()};
    configure(server, client);
    client.setAccountAccessToken("private-account-token");
    QObject owner;
    QString output;
    int completions = 0;
    require(client.streamTranslation(
                request(), &owner, [&](const QString& text) { output += text; },
                [&](auto result) {
                    require(result.succeeded(), "free stream succeeds");
                    ++completions;
                }) != 0,
            "free service works without a Snow Shot server");
    waitUntil([&] { return server.streams.size() == 1; }, "public endpoint receives request");
    const auto& stream = server.streams.first();
    const auto body = stream.body;
    const auto messages = body.value(QStringLiteral("messages")).toArray();
    const QString prompt = messages.first().toObject().value(QStringLiteral("content")).toString();
    require(body.value(QStringLiteral("model")) == QStringLiteral("Index-Translate-9B") &&
                body.value(QStringLiteral("stream")).toBool() &&
                body.value(QStringLiteral("temperature")).toInt(-1) == 0 &&
                body.value(QStringLiteral("max_tokens")).toInt() == 4096 &&
                body.value(QStringLiteral("chat_template_kwargs"))
                        .toObject()
                        .value(QStringLiteral("enable_thinking")) == QJsonValue(false) &&
                messages.size() == 1 &&
                messages.first().toObject().value(QStringLiteral("role")) ==
                    QStringLiteral("user") &&
                prompt.contains(QStringLiteral("Traditional Chinese")) &&
                prompt.endsWith(request().text) && !prompt.contains(QStringLiteral("auto")),
            "request follows public API contract and distinguishes Chinese scripts");
    require(!stream.headers.toLower().contains("authorization:") &&
                stream.headers.contains("User-Agent: Index-Translate-Client/1.0") &&
                server.modelRequests == 0,
            "public service requires neither credentials nor model discovery");
    server.send(0, "data: {\"choices\":[]}\r\n\r\ndata: {\"choices\":[{\"delta\":{\"content\":\"");
    server.send(0, QStringLiteral("你好").toUtf8().left(2));
    flushEvents();
    server.send(0, QStringLiteral("你好").toUtf8().mid(2) + "\"}}]}\r\n\r\n");
    server.send(0, "data: {\"usage\":{}}\n\ndata: "
                   "{\"choices\":[{\"delta\":null,\"finish_reason\":\"stop\"}]}\n\n");
    server.finish(0);
    waitUntil([&] { return completions == 1; }, "fragmented UTF-8 stream finishes once");
    require(output == QStringLiteral("你好") && SnowShotApiClientTestAccess::requests(client) == 0,
            "stream delivers text and releases requests");
    for (const auto& language : translationLanguages()) {
        auto input = request();
        input.sourceLanguage = QStringLiteral("en");
        input.targetLanguage = QString::fromLatin1(language.code);
        const auto translatedPrompt =
            snow_shot::network::freeTranslationBody(input, freeTranslationPrimaryModel)
                .value(QStringLiteral("messages"))
                .toArray()
                .first()
                .toObject()
                .value(QStringLiteral("content"))
                .toString();
        require(translatedPrompt.contains(QString::fromLatin1(language.name)) &&
                    translatedPrompt.contains(QStringLiteral("English text")),
                "every existing language has a stable protocol name");
    }
    const auto fingerprint = client.modelFingerprint(freeTranslationId);
    require(client.setBaseUrl(QStringLiteral("http://127.0.0.1:1")) &&
                client.modelFingerprint(freeTranslationId) == fingerprint,
            "free service identity does not depend on the Snow Shot server");
}

void failuresAndCancellation() {
    for (int scenario = 0; scenario < 12; ++scenario) {
        Server server;
        SnowShotApiClient client{QString()};
        configure(server, client);
        if (scenario == 0 || scenario == 1) {
            server.streamRejection = [scenario](int) {
                const QByteArray body = "{\"error\":\"unavailable\"}";
                return QByteArray("HTTP/1.1 ") +
                       (scenario == 0 ? "503 Unavailable" : "429 Limited") +
                       "\r\nContent-Type: application/json\r\nContent-Length: " +
                       QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
            };
        }
        QObject owner;
        int completed = 0;
        SnowShotTranslationResult result;
        require(client.streamTranslation(
                    request(), &owner, [](const QString&) {},
                    [&](auto value) {
                        result = value;
                        ++completed;
                    }) != 0,
                "error fixture starts asynchronously");
        waitUntil([&] { return server.streams.size() == 1; }, "error fixture receives request");
        switch (scenario) {
        case 0:
        case 1:
            break;
        case 2:
            server.fail(0);
            break;
        case 3:
            server.send(0, "data: {\"error\":\"service removed\"}\n\n");
            break;
        case 4:
            server.send(0, "data: invalid json\n\n");
            break;
        case 5:
            server.delta(0, QStringLiteral("partial"));
            server.streams[0].socket->disconnectFromHost();
            break;
        case 6:
            server.finish(0);
            break;
        case 7:
            SnowShotApiClientTestAccess::timeout(client);
            break;
        case 8:
            server.send(0, "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"length\"}]}\n\n");
            break;
        case 9:
            server.delta(0, QStringLiteral("partial"));
            server.send(0, "data: {\"choices\":[{\"delta\":42}]}\n\n");
            break;
        case 10:
            server.delta(0, QStringLiteral("partial"));
            server.send(0, "data: [DONE]\n\ngarbage");
            server.streams[0].socket->disconnectFromHost();
            break;
        case 11:
            server.streams[0].socket->abort();
            break;
        }
        const bool earlyEnd = scenario == 6 || scenario == 11;
        if (earlyEnd) {
            expectModel(server, 1, freeTranslationFallbackModel);
            server.finish(1);
        }
        waitUntil([&] { return completed == 1; }, "free service failure completes once");
        require(result.error == message && !result.succeeded() &&
                    server.streams.size() == (earlyEnd ? 2 : 1) &&
                    SnowShotApiClientTestAccess::requests(client) == 0,
                "terminal failures show the exact message and release the request");
    }
    for (const bool destroyOwner : {false, true}) {
        Server server;
        SnowShotApiClient client{QString()};
        configure(server, client);
        auto owner = std::make_unique<QObject>();
        int completed = 0;
        auto token = client.streamTranslation(
            request(), owner.get(), [](const QString&) {}, [&](auto) { ++completed; });
        waitUntil([&] { return server.streams.size() == 1; }, "cancellable request starts");
        if (destroyOwner)
            owner.reset();
        else
            client.cancel(token);
        waitUntil([&] { return server.disconnected(0); }, "cancellation releases connection");
        require(completed == 0 && SnowShotApiClientTestAccess::requests(client) == 0,
                "cancellation is silent and releases request state");
    }
}

void firstTextAndSharedDeadline() {
    enum class FallbackAction { Finish, WaitForDeadline, Cancel };
    for (const auto action :
         {FallbackAction::Finish, FallbackAction::WaitForDeadline, FallbackAction::Cancel}) {
        Server server;
        SnowShotApiClient client{QString()};
        configure(server, client);
        constexpr int firstTextMs = 300;
        constexpr int overallMs = 900;
        SnowShotApiClientTestAccess::durations(client, firstTextMs, overallMs);
        QElapsedTimer elapsed;
        elapsed.start();
        PendingTranslation translation;
        const auto token = translation.start(client);
        expectModel(server, 0, freeTranslationPrimaryModel);
        server.send(0, ": heartbeat\n\ndata: {\"choices\":[]}\n\n");
        server.reasoning(0, QStringLiteral("not a translation"));
        server.delta(0, QStringLiteral(" \t\n"));
        expectModel(server, 1, freeTranslationFallbackModel);
        require(elapsed.elapsed() >= firstTextMs && translation.output.isEmpty() &&
                    translation.completions == 0,
                "a heartbeat, reasoning, and whitespace cannot satisfy the first-text timer");
        waitUntil([&] { return server.disconnected(0); }, "first attempt is aborted");

        if (action == FallbackAction::Cancel) {
            client.cancel(token);
            waitUntil([&] { return server.disconnected(1); },
                      "cancellation also aborts the fallback");
            require(translation.completions == 0 &&
                        SnowShotApiClientTestAccess::requests(client) == 0,
                    "the original token silently cancels both attempts");
            continue;
        }
        if (action == FallbackAction::Finish) {
            server.delta(1, QStringLiteral("\n "));
            translate(server, 1, QStringLiteral("fallback"));
        } else {
            const auto timers = client.findChildren<QTimer*>();
            require(std::any_of(timers.cbegin(), timers.cend(),
                                [](const QTimer* timer) {
                                    return timer->isActive() && timer->interval() == overallMs &&
                                           timer->remainingTime() <= overallMs - firstTextMs;
                                }),
                    "the original deadline is still running when the fallback starts");
        }
        waitUntil([&] { return translation.completions == 1; }, "the fallback settles once");
        if (action == FallbackAction::Finish) {
            require(translation.result.succeeded() && translation.output == u"\n fallback",
                    "the fallback publishes its own formatting without the primary's whitespace");
        } else {
            require(translation.result.code == u"translation_timeout" &&
                        translation.result.error == message,
                    "the fallback uses the remainder of the original deadline");
        }
    }
}

void timeoutStreakUsesIndependentJobs(const QString& directory) {
    Server server;
    SnowShotApiClient client{QString()};
    configure(server, client);
    SnowShotApiClientTestAccess::durations(client, 350);
    ConfigurationStore settings(directory + QStringLiteral("/free-health.json"), true, true, 60000);
    auto& service = TranslationService::forClient(client, settings, QLocale::English);
    QObject owner;
    auto* screenshot = service.createJob(
        {QStringLiteral("block 1"), QStringLiteral("block 2"), QStringLiteral("block 3")}, &owner);
    screenshot->start();
    for (int index = 0; index < 3; ++index)
        expectModel(server, index, freeTranslationPrimaryModel);
    for (int index = 3; index < 6; ++index) {
        expectModel(server, index, freeTranslationFallbackModel);
        translate(server, index);
    }
    waitUntil([&] { return !screenshot->busy(); }, "OCR translation settles");
    require(screenshot->state() == TranslationJob::State::Completed &&
                !SnowShotApiClientTestAccess::coolingDown(client),
            "three timeout events in one screenshot count once");

    PendingTranslation healthy;
    healthy.start(client);
    expectModel(server, 6, freeTranslationPrimaryModel);
    translate(server, 6);
    waitUntil([&] { return healthy.completions == 1; }, "a healthy job settles");

    for (const int index : {7, 9}) {
        PendingTranslation stalled;
        stalled.start(client);
        expectModel(server, index, freeTranslationPrimaryModel);
        expectModel(server, index + 1, freeTranslationFallbackModel);
        translate(server, index + 1);
        waitUntil([&] { return stalled.completions == 1; }, "a standalone stalled job settles");
        require(SnowShotApiClientTestAccess::coolingDown(client) == (index == 9),
                "two independent timeouts after a healthy job start cooldown");
    }
    PendingTranslation cooling;
    cooling.start(client);
    expectModel(server, 11, freeTranslationFallbackModel);
    translate(server, 11);
    waitUntil([&] { return cooling.completions == 1; }, "cooldown fallback completes");
}

void explicitUnavailabilityAndProbeRecovery() {
    Server server;
    SnowShotApiClient client{QString()};
    configure(server, client);
    server.streamRejection = [](int index) {
        return index == 0 ? response("503 Service Unavailable",
                                     R"({"error":{"code":"model_unavailable"}})",
                                     "Content-Type: application/json\r\n")
                          : QByteArray();
    };
    PendingTranslation initial;
    initial.start(client);
    expectModel(server, 0, freeTranslationPrimaryModel);
    expectModel(server, 1, freeTranslationFallbackModel);
    translate(server, 1);
    waitUntil([&] { return initial.completions == 1; },
              "explicit HTTP model failure uses fallback");

    SnowShotApiClientTestAccess::expireCooldown(client);
    PendingTranslation cancelled;
    const auto cancelledToken = cancelled.start(client);
    expectModel(server, 2, freeTranslationPrimaryModel);
    client.cancel(cancelledToken);
    waitUntil([&] { return server.disconnected(2); }, "cancelled probe disconnects promptly");
    require(cancelled.completions == 0, "probe cancellation is silent");

    PendingTranslation probe;
    probe.start(client);
    expectModel(server, 3, freeTranslationPrimaryModel);
    server.delta(3, QStringLiteral("probe"));
    waitUntil([&] { return probe.output == u"probe"; }, "probe has text but is incomplete");
    PendingTranslation concurrent;
    concurrent.start(client);
    expectModel(server, 4, freeTranslationFallbackModel);
    translate(server, 4);
    server.finish(3);
    waitUntil([&] { return probe.completions == 1; }, "probe completes before 9B is restored");

    PendingTranslation unavailableAfterText;
    unavailableAfterText.start(client);
    expectModel(server, 5, freeTranslationPrimaryModel);
    server.delta(5, QStringLiteral("partial"));
    server.send(5, "event: error\ndata: {\"error\":{\"type\":\"model_not_loaded\"}}\n\n");
    waitUntil([&] { return unavailableAfterText.completions == 1; }, "partial stream fails");
    require(unavailableAfterText.output == u"partial" && !unavailableAfterText.result.succeeded() &&
                server.streams.size() == 6,
            "an explicit failure after published text cannot retry with another model");

    for (const bool emptyResponse : {true, false}) {
        SnowShotApiClientTestAccess::expireCooldown(client);
        if (!emptyResponse)
            SnowShotApiClientTestAccess::durations(client, 225);
        const auto index = static_cast<int>(server.streams.size());
        PendingTranslation failedProbe;
        failedProbe.start(client);
        expectModel(server, index, freeTranslationPrimaryModel);
        if (emptyResponse)
            server.finish(index);
        expectModel(server, index + 1, freeTranslationFallbackModel);
        require(SnowShotApiClientTestAccess::coolingDown(client),
                emptyResponse ? "an empty probe renews cooldown"
                              : "a probe timeout renews cooldown");
        translate(server, index + 1);
        waitUntil([&] { return failedProbe.completions == 1; }, "the failed probe finishes on 2B");

        PendingTranslation stillCooling;
        stillCooling.start(client);
        expectModel(server, index + 2, freeTranslationFallbackModel);
        translate(server, index + 2);
        waitUntil([&] { return stillCooling.completions == 1; },
                  "the renewed cooldown routes to 2B");
    }
}

void oldPrimaryRepliesCannotChangeProbeHealth() {
    Server server;
    SnowShotApiClient client{QString()};
    configure(server, client);
    PendingTranslation old;
    old.start(client);
    expectModel(server, 0, freeTranslationPrimaryModel);
    server.delta(0, QStringLiteral("old"));
    PendingTranslation unavailable;
    unavailable.start(client);
    expectModel(server, 1, freeTranslationPrimaryModel);
    const auto unavailableEvent =
        QByteArrayLiteral("event: error\ndata: {\"error\":{\"code\":\"model_unavailable\"}}\n\n");
    server.send(1, unavailableEvent);
    expectModel(server, 2, freeTranslationFallbackModel);
    translate(server, 2);
    SnowShotApiClientTestAccess::expireCooldown(client);

    PendingTranslation probe;
    probe.start(client);
    expectModel(server, 3, freeTranslationPrimaryModel);
    server.send(0, unavailableEvent);
    waitUntil([&] { return old.completions == 1; }, "old primary stream settles during the probe");
    require(old.output == u"old" && !old.result.succeeded() &&
                !SnowShotApiClientTestAccess::coolingDown(client),
            "a failure from before cooldown cannot restart cooldown during the probe");
    translate(server, 3);
    waitUntil([&] { return probe.completions == 1; }, "the current probe succeeds");
    PendingTranslation restored;
    restored.start(client);
    expectModel(server, 4, freeTranslationPrimaryModel);
    translate(server, 4);
    waitUntil([&] { return restored.completions == 1; }, "restored translation succeeds on 9B");
}

void rateLimitsKeepTheModel() {
    enum class RateLimitResponse { HttpStatus, EventStatus, EventCode };
    for (const auto format : {RateLimitResponse::HttpStatus, RateLimitResponse::EventStatus,
                              RateLimitResponse::EventCode}) {
        const bool useDate = format == RateLimitResponse::EventStatus;
        Server server;
        SnowShotApiClient client{QString()};
        configure(server, client);
        SnowShotApiClientTestAccess::durations(client, 225);
        int index = 0;
        if (useDate) {
            PendingTranslation unavailable;
            unavailable.start(client);
            expectModel(server, 0, freeTranslationPrimaryModel);
            server.send(0, "event: error\ndata: {\"error\":{\"code\":\"model_not_found\"}}\n\n");
            expectModel(server, 1, freeTranslationFallbackModel);
            translate(server, 1);
            waitUntil([&] { return unavailable.completions == 1; },
                      "enter cooldown before 2B limit");
            index = 2;
        }
        QElapsedTimer rejectedAt;
        QDateTime resumeAt;
        server.streamRejection = [&](int requestIndex) {
            if (requestIndex != index)
                return QByteArray();
            rejectedAt.start();
            if (format == RateLimitResponse::HttpStatus)
                return response("429 Too Many Requests", "{}", "Retry-After: 1\r\n");
            if (format == RateLimitResponse::EventCode)
                return response("200 OK", "data: {\"error\":{\"code\":429}}\n\n",
                                "Content-Type: text/event-stream\r\nRetry-After: 1\r\n");
            resumeAt = QDateTime::fromSecsSinceEpoch(QDateTime::currentSecsSinceEpoch() + 2,
                                                     QTimeZone::utc());
            const auto header =
                resumeAt.toString(QStringLiteral("ddd, dd MMM yyyy HH:mm:ss 'GMT'"));
            return response("200 OK", "event: error\ndata: {\"status\":429}\n\n",
                            "Content-Type: text/event-stream\r\nRetry-After: " + header.toLatin1() +
                                "\r\n");
        };
        const auto& model = useDate ? freeTranslationFallbackModel : freeTranslationPrimaryModel;
        PendingTranslation limited;
        const auto limitedToken = limited.start(client);
        expectModel(server, index, model);
        waitUntil([&] { return client.isQueued(limitedToken); },
                  "rate limit queues the same request");
        PendingTranslation cancelled;
        const auto cancelledToken = cancelled.start(client);
        client.cancel(cancelledToken);
        PendingTranslation concurrent;
        concurrent.start(client);
        expectModel(server, index + 1, model);
        require(useDate ? QDateTime::currentDateTimeUtc() >= resumeAt
                        : rejectedAt.elapsed() >= 1000,
                "no request is sent to the endpoint before Retry-After elapses");
        translate(server, index + 1, QStringLiteral("retry"));
        expectModel(server, index + 2, model);
        translate(server, index + 2);
        waitUntil([&] { return limited.completions == 1 && concurrent.completions == 1; },
                  "the limited request retries and unrelated work resumes");
        require(limited.result.succeeded() && limited.output == u"retry" &&
                    cancelled.completions == 0 &&
                    SnowShotApiClientTestAccess::coolingDown(client) == useDate,
                "rate limiting preserves the selected model and its health");
    }

    Server server;
    SnowShotApiClient client{QString()};
    configure(server, client);
    SnowShotApiClientTestAccess::durations(client, 200, 500);
    server.streamRejection = [](int) {
        return response("429 Too Many Requests", "{}", "Retry-After: 60\r\n");
    };
    PendingTranslation limited;
    limited.start(client);
    waitUntil([&] { return limited.completions == 1; },
              "a wait beyond the deadline returns an error");
    require(limited.result.httpStatus == 429 && limited.result.error == message,
            "the terminal rate-limit failure uses the free translation error");
    PendingTranslation queued;
    queued.start(client);
    waitUntil([&] { return queued.completions == 1; }, "new work still respects the endpoint wait");
    require(server.streams.size() == 1 && queued.result.code == u"translation_timeout" &&
                !SnowShotApiClientTestAccess::coolingDown(client),
            "a long Retry-After gates the endpoint without starting model cooldown");
}

void migration(const QString& directory) {
    const QString path = directory + QStringLiteral("/migration.json");
    const int futureVersion = ConfigurationStore::currentSchemaVersion() + 1;
    const QStringList selections{
        QString(), QStringLiteral("ai-model"), QStringLiteral("qwen-mt-flash"),
        QStringLiteral("custom:11111111-1111-4111-8111-111111111111"),
        QStringLiteral("translation:22222222-2222-4222-8222-222222222222")};
    for (int version = 1; version <= futureVersion; ++version) {
        for (const auto& selected : selections) {
            const auto bytes =
                QJsonDocument(
                    QJsonObject{{QStringLiteral("storage"),
                                 QJsonObject{{QStringLiteral("schema_version"), version}}},
                                {QStringLiteral("screenshot_translation"),
                                 QJsonObject{{QStringLiteral("model"), selected}}}})
                    .toJson();
            {
                QFile file(path);
                require(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size(),
                        "write versioned settings fixture");
            }
            const bool migrate = version < 5 && !selected.startsWith(u"custom:") &&
                                 !selected.startsWith(u"translation:");
            const QString expected = migrate ? freeTranslationId : selected;
            {
                ConfigurationStore settings(path, true, true, 60000);
                require(settings.value(modelKey) == expected,
                        "only older built-in and empty selections are replaced");
                require(settings.flushNow().success, "flush migration");
                if (version == futureVersion) {
                    QFile file(path);
                    require(file.open(QIODevice::ReadOnly) && file.readAll() == bytes &&
                                !settings.isWritable(),
                            "future settings stay untouched");
                }
            }
            ConfigurationStore reloaded(path, true, true, 60000);
            require(reloaded.value(modelKey) == expected && !reloaded.isDirty(),
                    "migration persists and is idempotent");
            if (version < futureVersion) {
                require(reloaded.setValue(modelKey, QStringLiteral("chosen-later")) &&
                            reloaded.flushNow().success,
                        "choose another provider after upgrade");
                ConfigurationStore again(path, true, true, 60000);
                require(again.value(modelKey) == QStringLiteral("chosen-later"),
                        "later choices survive reload");
                require(reloaded.applySnapshot({{modelKey, selected}}, version) &&
                            reloaded.value(modelKey) == expected,
                        "imports use the same migration");
            }
        }
    }
    ConfigurationStore fresh(directory + QStringLiteral("/fresh.json"), true, true, 60000);
    require(fresh.value(modelKey) == freeTranslationId &&
                fresh.setValue(modelKey, QStringLiteral("ai-model")) && fresh.applySnapshot({}) &&
                fresh.value(modelKey) == freeTranslationId,
            "new installs and resets default to Free Translation");
    require(fresh.applySnapshot({}, 4) && fresh.value(modelKey) == freeTranslationId,
            "older imports missing a selection use the new default");
    const snow_shot::CustomAiModelConfiguration custom{
        QStringLiteral("11111111-1111-4111-8111-111111111111"),
        QStringLiteral("Custom"),
        QStringLiteral("http://127.0.0.1:1/v1"),
        {},
        QStringLiteral("custom-model"),
        false};
    const snow_shot::TextTranslationConfiguration configured{
        QStringLiteral("22222222-2222-4222-8222-222222222222"),
        QStringLiteral("Configured"),
        QStringLiteral("deeplx"),
        QStringLiteral("http://127.0.0.1:1/translate"),
        {},
        {}};
    for (const auto& selected : {custom.selectionId(), configured.selectionId()}) {
        require(
            fresh.applySnapshot({{modelKey, selected},
                                 {QStringLiteral("api_configuration/custom_models"),
                                  snow_shot::customAiModelsToJson({custom})},
                                 {QStringLiteral("api_configuration/text_translation"),
                                  snow_shot::textTranslationConfigurationsToJson({configured})}},
                                4),
            "import older settings with both user-configured provider types");
        SnowShotApiClient client{QString()};
        auto& service = TranslationService::forClient(client, fresh, QLocale::English);
        require(service.preferences().modelId == selected && service.models().size() == 3,
                "initial catalog publication preserves the selected configured provider");
    }
}

void boundedQueueAndQueuedCancellation() {
    Server server;
    SnowShotApiClient client{QString()};
    configure(server, client);
    client.setAccountAccessToken("original-account-token");
    auto owner = std::make_unique<QObject>();
    QVector<SnowShotApiClient::RequestToken> tokens;
    int completed = 0;
    int started = 0;
    for (int i = 0; i < 10; ++i) {
        auto input = request();
        input.text = QString::number(i);
        tokens.append(client.streamTranslation(
            input, owner.get(), [&](const QString&) { ++started; },
            [&](auto result) {
                require(result.succeeded(), "queued request succeeds");
                ++completed;
            }));
    }
    waitUntil([&] { return server.streams.size() == 8; }, "free service fills eight shared slots");
    require(client.isQueued(tokens[8]) && client.isQueued(tokens[9]),
            "excess free requests wait in the bounded queue");
    client.setAccountAccessToken("refreshed-account-token", true);
    require(client.isQueued(tokens[8]) && client.isQueued(tokens[9]),
            "account token refresh preserves queued free translation");
    client.setAccountAccessToken({});
    require(client.isQueued(tokens[8]) && client.isQueued(tokens[9]),
            "signing out preserves queued free translation");
    client.cancel(tokens[8]);
    for (int index = 0; index < 8; ++index)
        server.delta(index, QStringLiteral("started"));
    waitUntil([&] { return started == 8; }, "all active streams have published their first text");
    SnowShotApiClientTestAccess::durations(client, 125);
    QElapsedTimer queueTime;
    queueTime.start();
    waitUntil([&] { return queueTime.elapsed() >= 175; }, "wait past the first-text interval");
    require(client.isQueued(tokens[9]) && server.streams.size() == 8,
            "the first-text timer excludes time spent waiting for a network slot");
    server.finish(0);
    expectModel(server, 8, freeTranslationPrimaryModel);
    for (const auto& stream : server.streams)
        require(!stream.headers.toLower().contains("authorization:"),
                "free translation never sends account credentials, including queued requests");
    require(server.streams.last()
                .body.value(QStringLiteral("messages"))
                .toArray()
                .first()
                .toObject()
                .value(QStringLiteral("content"))
                .toString()
                .endsWith(u"\n\n9"),
            "a cancelled queued input never reaches the provider");
    owner.reset();
    require(completed == 1 && SnowShotApiClientTestAccess::requests(client) == 0,
            "owner destruction cancels all remaining free requests");
}

class Translator final : public QTranslator {
  public:
    bool isEmpty() const override {
        return false;
    }
    QString translate(const char*, const char* source, const char*, int) const override {
        if (QString::fromUtf8(source) == u"Free translation")
            return QStringLiteral("Localized free translation");
        if (QString::fromUtf8(source) == message)
            return QStringLiteral("Localized failure");
        return {};
    }
};

void localCatalogAndRetry(const QString& directory) {
    Server catalog;
    catalog.rejectModels = true;
    Server free;
    SnowShotApiClient client(catalog.url());
    configure(free, client);
    ConfigurationStore settings(directory + QStringLiteral("/catalog.json"), true, true, 60000);
    auto& service = TranslationService::forClient(client, settings, QLocale::English);
    require(service.models().size() == 1 && service.models().first().id == freeTranslationId &&
                !service.models().first().supportsVision && client.cachedChatModels().isEmpty(),
            "free option is locally available only to translation consumers");
    service.refreshModels();
    QObject owner;
    auto* job = service.createJob({QStringLiteral("Hello")}, &owner);
    job->start();
    waitUntil([&] { return free.streams.size() == 1 && !service.loadingModels(); },
              "translation runs despite catalog failure");
    require(service.errorText().isEmpty() && service.preferences().modelId == freeTranslationId,
            "catalog failure does not invalidate the free option");
    free.fail(0);
    waitUntil([&] { return job->state() == TranslationJob::State::Failed; }, "job reports failure");
    require(job->errorText() == message, "job shows the exact availability message");
    Translator translator;
    QCoreApplication::installTranslator(&translator);
    service.setLocale(QLocale::German);
    require(service.models().first().name == u"Localized free translation" &&
                job->errorText() == u"Localized failure",
            "cached label and error retranslate");
    QCoreApplication::removeTranslator(&translator);
    job->retry();
    waitUntil([&] { return free.streams.size() == 2; }, "manual retry uses the same provider");
    free.delta(1, QStringLiteral("translated"));
    free.finish(1);
    waitUntil([&] { return job->state() == TranslationJob::State::Completed; }, "retry completes");
    require(job->errorText().isEmpty() && service.preferences().modelId == freeTranslationId,
            "successful retry clears the error without changing selection");
    require(settings.setValue(modelKey, QStringLiteral("custom:removed")) &&
                settings.setValue(
                    QStringLiteral("api_configuration/custom_models"),
                    snow_shot::customAiModelsToJson({snow_shot::CustomAiModelConfiguration{
                        QStringLiteral("33333333-3333-4333-8333-333333333333"),
                        QStringLiteral("Other custom model"),
                        catalog.url(),
                        {},
                        QStringLiteral("custom-model"),
                        false}})) &&
                service.preferences().modelId == freeTranslationId,
            "missing custom selection falls back to Free Translation");
    const int index = translationModelIndex(service.models(), freeTranslationId);
    require(index > 0 && service.models()[index - 1].translationMode == u"default" &&
                service.models()[index].translationMode != u"default",
            "free option leads the translation group after general models");
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    QTemporaryDir directory;
    require(directory.isValid(), "isolated free translation fixtures");
    requestAndStreaming();
    failuresAndCancellation();
    firstTextAndSharedDeadline();
    timeoutStreakUsesIndependentJobs(directory.path());
    explicitUnavailabilityAndProbeRecovery();
    oldPrimaryRepliesCannotChangeProbeHealth();
    rateLimitsKeepTheModel();
    boundedQueueAndQueuedCancellation();
    migration(directory.path());
    localCatalogAndRetry(directory.path());
    return 0;
}
