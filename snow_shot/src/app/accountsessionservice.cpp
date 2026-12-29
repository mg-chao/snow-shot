#include "snow_shot/app/accountsessionservice.h"

#include "snow_shot/app/edition.h"
#include "snow_shot/network/snowshotapiclient.h"
#include "snow_shot/storage/accountsecretstore.h"
#include "snow_shot/storage/applicationstorage.h"

#include "../network/boundednetworkresponse.h"

#include <QCoreApplication>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QUrlQuery>
#include <QUuid>

#include <algorithm>
#include <limits>
#include <utility>

namespace snow_shot::app {
namespace {
QString translatedAccountMessage(const QString& source) {
    if (source.isEmpty())
        return {};
    const auto bytes = source.toUtf8();
    const QString translated =
        QCoreApplication::translate("AccountSessionService", bytes.constData());
    return translated == source ? QCoreApplication::translate(
                                      "snow_shot::app::AccountSessionService", bytes.constData())
                                : translated;
}
QString accountError(const QString& code) {
    if (code == u"invalid_credentials")
        return QString::fromUtf8(
            QT_TRANSLATE_NOOP("AccountSessionService", "The username or password is incorrect"));
    if (code == u"account_inactive")
        return QString::fromUtf8(QT_TRANSLATE_NOOP(
            "AccountSessionService", "Complete your first payment to activate this account"));
    if (code == u"username_unavailable")
        return QString::fromUtf8(QT_TRANSLATE_NOOP(
            "AccountSessionService", "This username is already taken or temporarily reserved"));
    if (code == u"invalid_captcha")
        return QString::fromUtf8(
            QT_TRANSLATE_NOOP("AccountSessionService",
                              "The image code is incorrect or expired. Refresh it and try again"));
    if (code == u"password_mismatch")
        return QString::fromUtf8(
            QT_TRANSLATE_NOOP("AccountSessionService", "The passwords do not match"));
    if (code == u"payments_unavailable")
        return QString::fromUtf8(
            QT_TRANSLATE_NOOP("AccountSessionService",
                              "Purchases are currently unavailable. Please try again later"));
    if (code == u"wechat_link_conflict")
        return QString::fromUtf8(QT_TRANSLATE_NOOP(
            "AccountSessionService",
            "This purchase must use the WeChat account linked to your Snow Shot account"));
    if (code == u"request_expired")
        return QString::fromUtf8(
            QT_TRANSLATE_NOOP("AccountSessionService",
                              "This purchase code has expired. Generate a new code to continue"));
    if (code == u"payment_pending" || code == u"payment_not_received")
        return QString::fromUtf8(QT_TRANSLATE_NOOP(
            "AccountSessionService", "Payment has not been confirmed. We will keep checking"));
    if (code == u"reconciliation_required")
        return QString::fromUtf8(QT_TRANSLATE_NOOP(
            "AccountSessionService",
            "The payment result needs confirmation. Your request remains reserved"));
    if (code == u"invalid_session")
        return QString::fromUtf8(
            QT_TRANSLATE_NOOP("AccountSessionService", "Your session has expired. Sign in again"));
    if (code == u"rate_limited")
        return QString::fromUtf8(QT_TRANSLATE_NOOP(
            "AccountSessionService", "Too many requests. Wait a moment and try again"));
    return QString::fromUtf8(
        QT_TRANSLATE_NOOP("AccountSessionService",
                          "Unable to complete the request. Check your connection and try again"));
}
bool continuingPurchase(const QString& state) {
    return state == u"awaiting_payment" || state == u"payment_pending" ||
           state == u"reconciliation_required";
}
QString registrationOrderState(const QJsonObject& entry) {
    const auto orderState = entry.value(QStringLiteral("order_state")).toString();
    // Older APIs only reported a failed request when closing an issued registration order.
    if (orderState.isEmpty() && entry.value(QStringLiteral("state")).toString() == u"failed" &&
        !entry.value(QStringLiteral("order_id")).toString().isEmpty())
        return QStringLiteral("closed");
    return orderState;
}
bool canDismissPreviousRegistration(const QJsonObject& entry) {
    return registrationOrderState(entry) == u"closed" ||
           entry.value(QStringLiteral("registration_proof")).toString().isEmpty();
}
int remainingPollDelay(int delay, const QElapsedTimer& elapsed) {
    return static_cast<int>(std::max<qint64>(0, delay - elapsed.elapsed()));
}

qint64 wholeCredits(const QString& nanos) {
    // Only the presentation drops fractional credits; account values remain in nano-yuan.
    constexpr qint64 nanosPerCredit = 10000000;
    return nanos.toLongLong() / nanosPerCredit;
}

QString formatWholeCredits(qint64 credits) {
    return credits < 0 ? u'−' + QString::number(-credits) : QString::number(credits);
}
} // namespace

AccountPurchaseCoordinator::AccountPurchaseCoordinator(QObject* parent) : QObject(parent) {
    m_poll.setSingleShot(true);
    connect(&m_poll, &QTimer::timeout, this, &AccountPurchaseCoordinator::refreshRequested);
}
bool AccountPurchaseCoordinator::pending() const {
    return continuingPurchase(m_request.value(QStringLiteral("state")).toString());
}
bool AccountPurchaseCoordinator::canReplace() const {
    return m_request.value(QStringLiteral("state")).toString() == u"payment_pending" &&
           !m_request.value(QStringLiteral("request_id")).toString().isEmpty() &&
           (!m_registration || !m_proof.isEmpty());
}
bool AccountPurchaseCoordinator::canRefreshPayment() const {
    if (pending())
        return true;
    const auto state = m_request.value(QStringLiteral("state")).toString();
    if (!m_registration || m_proof.isEmpty() || (state != u"expired" && state != u"failed") ||
        m_request.value(QStringLiteral("order_id")).toString().isEmpty())
        return false;
    const auto orderState = registrationOrderState(m_request);
    return orderState.isEmpty() || orderState == u"payment_pending" ||
           orderState == u"reconciliation_required" || orderState == u"closed";
}
bool AccountPurchaseCoordinator::shouldPollPayment() const {
    return canRefreshPayment() && registrationOrderState(m_request) != u"closed";
}
qint64 AccountPurchaseCoordinator::remainingSeconds() const {
    const auto expiry = QDateTime::fromString(
        m_request.value(QStringLiteral("expires_at")).toString(), Qt::ISODateWithMs);
    return std::max<qint64>(
        0, QDateTime::currentDateTimeUtc().addMSecs(m_serverOffsetMs).secsTo(expiry));
}

QString AccountPurchaseCoordinator::notice() const {
    return translatedAccountMessage(m_notice);
}
QString AccountSessionService::error() const {
    return translatedAccountMessage(m_error);
}
QString AccountSessionService::fieldError(const QString& field) const {
    return translatedAccountMessage(m_fieldErrors.value(field));
}
QString AccountSessionService::storageNotice() const {
    return translatedAccountMessage(m_storageNotice);
}

AccountSessionService::AccountSessionService(SnowShotApiClient& client, QObject* parent)
    : AccountSessionService(client, Options{}, parent) {}
AccountSessionService::AccountSessionService(SnowShotApiClient& client, Options options,
                                             QObject* parent)
    : QObject(parent), m_client(&client), m_network(new QNetworkAccessManager(this)),
      m_options(std::move(options)), m_purchase(this) {
    setObjectName(QStringLiteral("accountSessionService"));
    connect(&client, &SnowShotApiClient::baseUrlChanged, this, &AccountSessionService::resetOrigin);
    client.configureNetworkProxy(*m_network);
    connect(&client, &SnowShotApiClient::proxyConfigurationChanged, this,
            [this, &client] { client.configureNetworkProxy(*m_network); });
    connect(&client, &SnowShotApiClient::officialCallSettled, this,
            &AccountSessionService::scheduleAccountRefresh);
    connect(&m_purchase, &AccountPurchaseCoordinator::refreshRequested, this,
            [this] { refreshPurchase(); });
    connect(&m_purchase, &AccountPurchaseCoordinator::changed, this,
            &AccountSessionService::changed);
    m_previousTopUpPoll.setSingleShot(true);
    connect(&m_previousTopUpPoll, &QTimer::timeout, this,
            &AccountSessionService::pollPreviousTopUp);
    m_previousRegistrationPoll.setSingleShot(true);
    connect(&m_previousRegistrationPoll, &QTimer::timeout, this,
            &AccountSessionService::pollPreviousRegistration);
    m_registrationClaimRetry.setSingleShot(true);
    connect(&m_registrationClaimRetry, &QTimer::timeout, this,
            &AccountSessionService::claimRegistration);
    m_accountRefresh.setSingleShot(true);
    m_accountRefresh.setInterval(250);
    connect(&m_accountRefresh, &QTimer::timeout, this,
            &AccountSessionService::refreshAccountAfterChange);
    m_tokenRefresh.setSingleShot(true);
    connect(&m_tokenRefresh, &QTimer::timeout, this, [this] {
        if (!m_refreshToken.isEmpty())
            refreshSession([](bool) {});
    });
    resetOrigin();
}
AccountSessionService::~AccountSessionService() = default;

AccountSessionService* AccountSessionService::forClient(SnowShotApiClient* client) {
    if (!client || edition::isMini)
        return nullptr;
    for (auto* service :
         client->findChildren<AccountSessionService*>(QString(), Qt::FindDirectChildrenOnly))
        return service;
    Options options;
    const auto& appStorage = storage::ApplicationStorage::instance();
    if (appStorage.isInitialized()) {
        const auto profile = appStorage.accountProfileIdentity();
        options.profileIdentity = profile.current;
        options.previousProfileIdentity = profile.previous;
    }
    return new AccountSessionService(*client, std::move(options), client);
}

AccountSessionService::SettingsSyncAccount AccountSessionService::settingsSyncAccount() const {
    return {m_origin, m_accountId, signedIn(), !m_refreshToken.isEmpty()};
}

void AccountSessionService::requestSettingsSync(const QUrlQuery& query, const QJsonObject& update,
                                                SettingsSyncCompletion completion) {
    if (!signedIn() || m_accountId.isEmpty()) {
        completion({}, 401);
        return;
    }
    QString path = QStringLiteral("/account/settings-sync");
    if (!query.isEmpty())
        path += u'?' + query.toString(QUrl::FullyEncoded);
    send(
        update.isEmpty() ? "GET" : "POST", path, update,
        [completion = std::move(completion)](const QJsonObject& data,
                                             const RequestFailure& failure) {
            if (failure.isEmpty())
                completion(data, 200);
            else
                completion({}, failure.status >= 400 ? failure.status : 0);
        },
        true, {}, {}, false, m_settingsSyncGeneration);
}

void AccountSessionService::cancelSettingsSyncRequest() {
    ++m_settingsSyncGeneration;
    if (auto reply = std::exchange(m_settingsSyncReply, {}))
        reply->abort();
}

void AccountSessionService::restoreSettingsSyncSession() {
    if (!signedIn() && !m_refreshToken.isEmpty() && !m_busy && !m_refreshing)
        refreshSession([](bool) {}, true);
}

QString AccountSessionService::formatCredits(const QString& nanos) {
    const qint64 credits = wholeCredits(nanos);
    const qint64 magnitude = credits < 0 ? -credits : credits;
    // Qt takes an int for numerus. Preserve the last two digits for larger amounts,
    // without reducing them to the special cases for zero or one.
    const int count = static_cast<int>(
        magnitude <= std::numeric_limits<int>::max() ? magnitude : 100 + magnitude % 100);
    return tr("%1 credits", nullptr, count).arg(formatWholeCredits(credits));
}

QString AccountSessionService::formatCreditAmount(const QString& nanos) {
    return formatWholeCredits(wholeCredits(nanos));
}

void AccountSessionService::send(const QByteArray& method, const QString& path,
                                 const QJsonObject& body, Completion completion, bool authenticated,
                                 const QString& proof, const QString& operation, bool retried,
                                 std::optional<quint64> syncGeneration) {
    if (syncGeneration && *syncGeneration != m_settingsSyncGeneration)
        return;
    const quint64 generation = m_generation;
    const QString requestId =
        operation.isEmpty() ? QUuid::createUuid().toString(QUuid::Id128) : operation;
    QNetworkRequest request(QUrl(m_origin + QStringLiteral("/api/v2") + path));
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::SameOriginRedirectPolicy);
    request.setTransferTimeout(20000);
    request.setRawHeader("Accept", "application/json");
    request.setRawHeader("Content-Type", "application/json");
    request.setRawHeader("X-Request-ID", requestId.toUtf8());
    if (path == u"/registration/requests" || path == u"/purchases/requests" ||
        path.endsWith(u"/replace"))
        request.setRawHeader("X-SnowShot-Accept-Jpeg", "1");
    if (authenticated && !m_accessToken.isEmpty())
        request.setRawHeader("Authorization", "Bearer " + m_accessToken.toUtf8());
    if (!proof.isEmpty())
        request.setRawHeader("X-Registration-Proof", proof.toUtf8());
    auto* reply = method == "GET"
                      ? m_network->get(request)
                      : m_network->sendCustomRequest(
                            request, method, QJsonDocument(body).toJson(QJsonDocument::Compact));
    m_replies.insert(reply);
    if (syncGeneration)
        m_settingsSyncReply = reply;
    const auto* response = new network::BoundedNetworkResponse(
        reply, syncGeneration ? 256 * 1024 : network::kMaximumJsonResponseBytes);
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, response, generation, method, path, body, completion, authenticated,
             proof, requestId, retried, syncGeneration] {
                m_replies.remove(reply);
                if (m_settingsSyncReply == reply)
                    m_settingsSyncReply.clear();
                const int status =
                    reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                reply->deleteLater();
                if (generation != m_generation ||
                    (syncGeneration && *syncGeneration != m_settingsSyncGeneration))
                    return;
                const auto object = QJsonDocument::fromJson(response->body()).object();
                const bool success = status >= 200 && status < 300 && !response->tooLarge() &&
                                     reply->error() == QNetworkReply::NoError &&
                                     object.value(QStringLiteral("code")).toInt(-1) == 0 &&
                                     object.value(QStringLiteral("data")).isObject();
                if (status == 401 && authenticated && !retried && !m_refreshToken.isEmpty()) {
                    refreshSession(
                        [this, method, path, body, completion, proof, requestId, generation,
                         syncGeneration](bool refreshed) {
                            if (generation != m_generation ||
                                (syncGeneration && *syncGeneration != m_settingsSyncGeneration))
                                return;
                            if (refreshed)
                                send(method, path, body, completion, true, proof, requestId, true,
                                     syncGeneration);
                            else
                                completion({}, {QStringLiteral("invalid_session"), 401});
                        },
                        syncGeneration.has_value());
                    return;
                }
                QString code = object.value(QStringLiteral("code")).toString();
                if (!success && code.isEmpty())
                    code = QStringLiteral("request_failed");
                completion(object.value(QStringLiteral("data")).toObject(),
                           {success ? QString() : code, status});
            });
}

void AccountSessionService::resetOrigin() {
    const QString previousOrigin = m_origin;
    ++m_generation;
    cancelSettingsSyncRequest();
    const auto replies = m_replies;
    for (auto* reply : replies)
        reply->abort();
    m_refreshWaiters.clear();
    m_refreshing = m_busy = m_accountBusy = m_transactionsBusy = false;
    resetPurchase();
    m_previousTopUpPoll.stop();
    m_previousTopUps.clear();
    m_previousRegistrations = {};
    m_previousRegistrationQueries.clear();
    m_previousManualRefreshes.clear();
    m_previousRegistrationPoll.stop();
    m_previousRegistrationCursor = 0;
    m_origin = m_client ? m_client->baseUrl() : QString();
    m_accountId.clear();
    m_accessToken.clear();
    m_refreshToken.clear();
    m_account = {};
    m_captcha = {};
    m_transactions = {};
    m_nextCursor.clear();
    m_error.clear();
    m_fieldErrors.clear();
    m_storageNotice.clear();
    m_accountRefresh.stop();
    m_accountRefreshPending = m_transactionsRefreshPending = false;
    m_tokenRefresh.stop();
    const auto identity = [this](const QString& profile) {
        return QCoreApplication::applicationName() + u'|' + profile + u'|' + m_origin;
    };
    m_secrets = std::make_unique<storage::AccountSecretStore>(identity(m_options.profileIdentity),
                                                              m_options.secretDirectory);
    if (m_options.persistSecrets) {
        const auto previous = m_options.previousProfileIdentity.isEmpty()
                                  ? QString()
                                  : identity(m_options.previousProfileIdentity);
        if (!m_secrets->migrate(previous))
            qWarning("Could not import the existing account session");
        const auto stored = QJsonDocument::fromJson(m_secrets->read()).object();
        m_refreshToken = stored.value(QStringLiteral("refresh_token")).toString();
        if (!m_refreshToken.isEmpty())
            m_accountId = stored.value(QStringLiteral("account_id")).toString();
        m_purchase.m_request = stored.value(QStringLiteral("purchase")).toObject();
        m_purchase.m_request.remove(QStringLiteral("server_time"));
        m_purchase.m_proof = stored.value(QStringLiteral("registration_proof")).toString();
        m_purchase.m_registration = stored.value(QStringLiteral("registration")).toBool(true);
        m_purchase.m_autoClaim = stored.value(QStringLiteral("auto_claim")).toBool(false);
        m_previousRegistrations = stored.value(QStringLiteral("previous_registrations")).toArray();
        m_purchase.m_recoverReplacement =
            stored.value(QStringLiteral("replacing_purchase")).toBool();
        if (!m_accountId.isEmpty()) {
            for (const auto& id : stored.value(QStringLiteral("previous_top_ups")).toArray())
                m_previousTopUps.append(id.toString());
        } else if (!m_purchase.m_registration) {
            clearTopUps();
        }
    }
    if (!m_refreshToken.isEmpty()) {
        // A stored session expresses an existing account choice. Never race its
        // restoration against a registration's bootstrap-session claim.
        m_purchase.m_autoClaim = false;
        persist();
        refreshSession([this](bool success) {
            if (success && m_accountPageVisible)
                refreshAccountAfterChange();
        });
    }
    if (m_purchase.shouldPollPayment() && m_purchase.m_registration)
        startPurchasePoll(0);
    else if (m_purchase.m_autoClaim && m_purchase.m_registration &&
             m_purchase.m_request.value(QStringLiteral("state")).toString() == u"fulfilled")
        QTimer::singleShot(0, this, &AccountSessionService::claimRegistration);
    schedulePreviousRegistrationPoll();
    emit settingsSyncAccountChanged(!previousOrigin.isEmpty() && previousOrigin != m_origin);
    emit changed();
}

void AccountSessionService::persist() {
    if (!m_options.persistSecrets || !m_secrets)
        return;
    const QJsonObject state{
        {QStringLiteral("refresh_token"), m_refreshToken},
        {QStringLiteral("account_id"), m_accountId},
        {QStringLiteral("purchase"), m_purchase.m_request},
        {QStringLiteral("replacing_purchase"), m_purchase.m_recoverReplacement},
        {QStringLiteral("previous_top_ups"), QJsonArray::fromStringList(m_previousTopUps)},
        {QStringLiteral("registration_proof"), m_purchase.m_proof},
        {QStringLiteral("registration"), m_purchase.m_registration},
        {QStringLiteral("auto_claim"), m_purchase.m_autoClaim},
        {QStringLiteral("previous_registrations"), m_previousRegistrations}};
    if (m_secrets->write(QJsonDocument(state).toJson(QJsonDocument::Compact)))
        m_storageNotice.clear();
    else
        m_storageNotice = QString::fromUtf8(QT_TRANSLATE_NOOP(
            "snow_shot::app::AccountSessionService",
            "Your session could not be saved securely. Keep this app open until "
            "payment is confirmed; you may need to sign in again after restarting"));
}

void AccountSessionService::refreshSession(std::function<void(bool)> completion, bool quiet) {
    m_reportRefreshFailure = m_refreshing ? m_reportRefreshFailure || !quiet : !quiet;
    m_refreshWaiters.append(std::move(completion));
    if (m_refreshing)
        return;
    m_refreshing = true;
    send("POST", QStringLiteral("/auth/refresh"),
         {{QStringLiteral("refresh_token"), m_refreshToken}},
         [this](const QJsonObject& data, const RequestFailure& error) {
             m_refreshing = false;
             const bool reportFailure = std::exchange(m_reportRefreshFailure, false);
             const bool success = error.isEmpty() &&
                                  !data.value(QStringLiteral("access_token")).toString().isEmpty();
             if (success)
                 acceptSession(data, true);
             else if (error.status == 401) {
                 m_accessToken.clear();
                 m_refreshToken.clear();
                 m_accountId.clear();
                 clearTopUps();
                 if (m_client)
                     m_client->setAccountAccessToken({});
                 m_accountRefresh.stop();
                 m_accountRefreshPending = m_transactionsRefreshPending = false;
                 m_account = {};
                 m_transactions = {};
                 m_nextCursor.clear();
                 persist();
                 emit settingsSyncAccountChanged(false);
                 emit signedInChanged(false);
             }
             const auto waiters = std::exchange(m_refreshWaiters, {});
             for (const auto& waiter : waiters)
                 waiter(success);
             if (!success && reportFailure)
                 fail(error);
         });
}
void AccountSessionService::acceptSession(const QJsonObject& session, bool sameAccountRefresh) {
    if (session.value(QStringLiteral("access_token")).toString().isEmpty() ||
        session.value(QStringLiteral("refresh_token")).toString().isEmpty()) {
        fail(accountError({}));
        return;
    }
    const QString previousAccountId = m_accountId;
    const QString accountId = session.value(QStringLiteral("account_id")).toString();
    if (!sameAccountRefresh || !accountId.isEmpty())
        m_accountId = accountId.size() <= 256 ? accountId : QString();
    if (previousAccountId != m_accountId)
        clearTopUps();
    if (!m_previousTopUps.isEmpty() && !m_previousTopUpPoll.isActive())
        m_previousTopUpPoll.start(0);
    m_accessToken = session.value(QStringLiteral("access_token")).toString();
    m_refreshToken = session.value(QStringLiteral("refresh_token")).toString();
    if (m_client)
        m_client->setAccountAccessToken(m_accessToken.toUtf8(), sameAccountRefresh);
    if (!sameAccountRefresh) {
        m_account = {};
        m_transactions = {};
        m_nextCursor.clear();
    }
    const auto expires = QDateTime::fromString(
        session.value(QStringLiteral("expires_at")).toString(), Qt::ISODateWithMs);
    if (expires.isValid())
        m_tokenRefresh.start(static_cast<int>(std::clamp<qint64>(
            QDateTime::currentDateTimeUtc().msecsTo(expires) - 60000, 1000, 3600000)));
    if (m_purchase.shouldPollPayment() && !m_purchase.m_pollBusy && !m_purchase.m_poll.isActive())
        startPurchasePoll(0);
    persist();
    emit settingsSyncAccountChanged(!previousAccountId.isEmpty() &&
                                    previousAccountId != m_accountId);
    emit signedInChanged(signedIn());
    emit changed();
}
void AccountSessionService::setBusy(bool value) {
    m_busy = value;
    emit changed();
}
void AccountSessionService::fail(const QString& message) {
    m_error = message;
    emit changed();
    emit requestFailed();
}
void AccountSessionService::fail(const RequestFailure& failure) {
    fail(accountError(failure.code));
}
void AccountSessionService::failField(const QString& field, const QString& message) {
    m_fieldErrors.insert(field, message);
    emit changed();
}
void AccountSessionService::clearError() {
    m_error.clear();
    m_fieldErrors.clear();
    emit changed();
}
void AccountSessionService::clearFieldError(const QString& field) {
    if (m_fieldErrors.remove(field) > 0)
        emit changed();
}
void AccountSessionService::suppressAutomaticSignIn() {
    resetRegistrationClaimRetry();
    m_purchase.m_autoClaim = false;
    persist();
}

void AccountSessionService::signIn(const QString& username, const QString& password) {
    if (m_busy || m_purchase.replacing())
        return;
    clearError();
    if (username.trimmed().isEmpty())
        m_fieldErrors.insert(QStringLiteral("username"),
                             QString::fromUtf8(QT_TRANSLATE_NOOP(
                                 "snow_shot::app::AccountSessionService", "Enter your username")));
    if (password.isEmpty())
        m_fieldErrors.insert(QStringLiteral("password"),
                             QString::fromUtf8(QT_TRANSLATE_NOOP(
                                 "snow_shot::app::AccountSessionService", "Enter your password")));
    if (!m_fieldErrors.isEmpty()) {
        emit changed();
        return;
    }
    suppressAutomaticSignIn();
    m_accountRefresh.stop();
    m_accountRefreshPending = m_transactionsRefreshPending = false;
    ++m_generation;
    m_previousRegistrationQueries.clear();
    m_previousManualRefreshes.clear();
    const auto replies = m_replies;
    for (auto* reply : replies)
        reply->abort();
    m_refreshWaiters.clear();
    m_refreshing = m_accountBusy = m_transactionsBusy = false;
    m_purchase.m_pollBusy = m_purchase.m_queryPlatform = m_purchase.m_cancelBusy =
        m_purchase.m_claimBusy = false;
    if (m_purchase.shouldPollPayment())
        startPurchasePoll(purchasePollDelay());
    m_error.clear();
    setBusy(true);
    send("POST", QStringLiteral("/auth/login"),
         {{QStringLiteral("username"), username}, {QStringLiteral("password"), password}},
         [this](const QJsonObject& data, const RequestFailure& error) {
             setBusy(false);
             if (!error.isEmpty()) {
                 if (error.code == u"invalid_credentials")
                     failField(QStringLiteral("password"), accountError(error.code));
                 else
                     fail(error);
                 return;
             }
             acceptSession(data);
             refreshAccountAfterChange();
         });
}
void AccountSessionService::signOut() {
    const auto refresh = m_refreshToken;
    m_purchase.m_poll.stop();
    ++m_generation;
    cancelSettingsSyncRequest();
    m_previousRegistrationQueries.clear();
    m_previousManualRefreshes.clear();
    const auto replies = m_replies;
    for (auto* reply : replies)
        reply->abort();
    m_refreshWaiters.clear();
    m_refreshing = m_busy = m_accountBusy = m_transactionsBusy = false;
    m_purchase.m_pollBusy = m_purchase.m_queryPlatform = m_purchase.m_cancelBusy =
        m_purchase.m_claimBusy = false;
    suppressAutomaticSignIn();
    m_accountRefresh.stop();
    m_accountRefreshPending = m_transactionsRefreshPending = false;
    m_tokenRefresh.stop();
    m_accessToken.clear();
    m_refreshToken.clear();
    m_accountId.clear();
    clearTopUps();
    m_account = {};
    m_transactions = {};
    m_nextCursor.clear();
    m_error.clear();
    m_fieldErrors.clear();
    if (m_client)
        m_client->setAccountAccessToken({});
    emit settingsSyncAccountChanged(true);
    persist();
    if (!refresh.isEmpty())
        send("POST", QStringLiteral("/auth/logout"), {{QStringLiteral("refresh_token"), refresh}},
             [](const auto&, const auto&) {});
    emit signedInChanged(false);
    emit changed();
    if (m_purchase.shouldPollPayment() && m_purchase.m_registration)
        startPurchasePoll(purchasePollDelay());
}

void AccountSessionService::loadCaptcha() {
    send("GET", QStringLiteral("/registration/captcha"), {},
         [this](const QJsonObject& data, const RequestFailure& error) {
             if (!error.isEmpty()) {
                 fail(error);
                 return;
             }
             m_captcha = data;
             emit changed();
         });
}
void AccountSessionService::registerAccount(const QString& username, const QString& password,
                                            const QString& confirmation, const QString& answer) {
    if (m_busy || m_purchase.m_claimBusy || m_purchase.pending())
        return;
    clearError();
    if (!QRegularExpression(QStringLiteral("^[A-Za-z0-9_.-]{3,32}$")).match(username).hasMatch()) {
        m_fieldErrors.insert(
            QStringLiteral("username"),
            QString::fromUtf8(QT_TRANSLATE_NOOP(
                "snow_shot::app::AccountSessionService",
                "Use 3–32 letters, numbers, underscores, dots, or hyphens for your username")));
    }
    if (password.size() < 8 || password.size() > 16) {
        m_fieldErrors.insert(
            QStringLiteral("password"),
            QString::fromUtf8(QT_TRANSLATE_NOOP("snow_shot::app::AccountSessionService",
                                                "Use a password between 8 and 16 characters")));
    }
    if (confirmation.isEmpty()) {
        m_fieldErrors.insert(
            QStringLiteral("password_confirmation"),
            QString::fromUtf8(QT_TRANSLATE_NOOP("snow_shot::app::AccountSessionService",
                                                "Confirm your password")));
    } else if (password != confirmation) {
        m_fieldErrors.insert(QStringLiteral("password_confirmation"),
                             accountError(QStringLiteral("password_mismatch")));
    }
    if (answer.trimmed().isEmpty()) {
        m_fieldErrors.insert(QStringLiteral("captcha_answer"),
                             QString::fromUtf8(QT_TRANSLATE_NOOP(
                                 "snow_shot::app::AccountSessionService", "Enter the image code")));
    }
    if (!m_fieldErrors.isEmpty()) {
        emit changed();
        return;
    }
    m_error.clear();
    setBusy(true);
    send("POST", QStringLiteral("/registration/requests"),
         {{QStringLiteral("username"), username},
          {QStringLiteral("password"), password},
          {QStringLiteral("password_confirmation"), confirmation},
          {QStringLiteral("captcha_id"), m_captcha.value(QStringLiteral("captcha_id"))},
          {QStringLiteral("captcha_answer"), answer}},
         [this](const QJsonObject& data, const RequestFailure& error) {
             setBusy(false);
             m_captcha = {};
             if (!error.isEmpty()) {
                 if (error.code == u"username_unavailable")
                     failField(QStringLiteral("username"), accountError(error.code));
                 else if (error.code == u"invalid_captcha")
                     failField(QStringLiteral("captcha_answer"), accountError(error.code));
                 else if (error.code == u"password_mismatch")
                     failField(QStringLiteral("password_confirmation"), accountError(error.code));
                 else
                     fail(error);
                 loadCaptcha();
                 if (error.code == u"username_unavailable" && m_purchase.registration() &&
                     m_purchase.canRefreshPayment())
                     refreshPurchase();
                 else
                     claimRegistration();
                 return;
             }
             acceptPurchase(data, true);
         });
}
void AccountSessionService::beginTopUp() {
    if (!signedIn() || m_busy || m_purchase.pending())
        return;
    m_error.clear();
    setBusy(true);
    send(
        "POST", QStringLiteral("/purchases/requests"), {},
        [this](const QJsonObject& data, const RequestFailure& error) {
            setBusy(false);
            if (!error.isEmpty())
                fail(error);
            else
                acceptPurchase(data, false);
        },
        true);
}
void AccountSessionService::acceptPurchase(const QJsonObject& request, bool registration) {
    resetRegistrationClaimRetry();
    if (request.value(QStringLiteral("request_id")) !=
        m_purchase.m_request.value(QStringLiteral("request_id")))
        retainPreviousRegistration();
    m_purchase.m_poll.stop();
    ++m_purchase.m_generation;
    m_purchase.m_pollBusy = false;
    m_purchase.m_queryPlatform = false;
    m_purchase.m_cancelBusy = false;
    m_purchase.m_claimBusy = false;
    m_purchase.m_replaceBusy = m_purchase.m_recoverReplacement = false;
    m_purchase.m_request = request;
    m_purchase.m_proof = request.value(QStringLiteral("registration_proof")).toString();
    m_purchase.m_request.remove(QStringLiteral("registration_proof"));
    m_purchase.m_request.remove(QStringLiteral("server_time"));
    m_purchase.m_registration = registration;
    m_purchase.m_autoClaim = registration;
    m_purchase.m_notice.clear();
    m_purchase.m_failures = 0;
    const auto serverTime = QDateTime::fromString(
        request.value(QStringLiteral("server_time")).toString(), Qt::ISODateWithMs);
    if (serverTime.isValid())
        m_purchase.m_serverOffsetMs = QDateTime::currentDateTimeUtc().msecsTo(serverTime);
    persist();
    startPurchasePoll(purchasePollDelay());
    emit changed();
}

void AccountSessionService::retainPreviousRegistration() {
    auto previous = m_purchase.m_request;
    const auto state = previous.value(QStringLiteral("state")).toString();
    if (!m_purchase.m_registration ||
        (state != u"expired" && state != u"fulfilled" && state != u"failed") ||
        previous.value(QStringLiteral("order_id")).toString().isEmpty())
        return;
    previous.remove(QStringLiteral("mini_program_code_data_url"));
    const auto requestId = previous.value(QStringLiteral("request_id")).toString();
    if (requestId.isEmpty() || previousRegistrationIndex(requestId) >= 0)
        return;
    if (m_purchase.canRefreshPayment() && !m_purchase.m_proof.isEmpty())
        previous.insert(QStringLiteral("registration_proof"), m_purchase.m_proof);
    else if (state == u"fulfilled")
        previous.insert(QStringLiteral("order_state"), QStringLiteral("paid"));
    m_previousRegistrations.append(previous);
    schedulePreviousRegistrationPoll();
}

QJsonArray AccountSessionService::previousRegistrations() const {
    QJsonArray result;
    for (const auto& value : m_previousRegistrations) {
        auto entry = value.toObject();
        const auto requestId = entry.value(QStringLiteral("request_id")).toString();
        entry.insert(QStringLiteral("order_state"), registrationOrderState(entry));
        entry.insert(QStringLiteral("can_dismiss"), canDismissPreviousRegistration(entry));
        entry.insert(QStringLiteral("can_refresh"),
                     !entry.take(QStringLiteral("registration_proof")).toString().isEmpty());
        entry.insert(QStringLiteral("refreshing"), m_previousManualRefreshes.contains(requestId));
        result.append(entry);
    }
    return result;
}

qsizetype AccountSessionService::previousRegistrationIndex(const QString& requestId) const {
    for (qsizetype index = 0; index < m_previousRegistrations.size(); ++index)
        if (m_previousRegistrations.at(index).toObject().value(QStringLiteral("request_id")) ==
            requestId)
            return index;
    return -1;
}

int AccountSessionService::purchasePollDelay() const {
    const auto state = m_purchase.m_request.value(QStringLiteral("state")).toString();
    const auto orderState = registrationOrderState(m_purchase.m_request);
    const bool slow = !m_accountPageVisible || state == u"expired" || state == u"failed" ||
                      state == u"reconciliation_required" ||
                      orderState == u"reconciliation_required";
    const int multiplier = (slow ? 4 : 1) << m_purchase.m_failures;
    return static_cast<int>(std::min<qint64>(30000, qint64(m_options.pollIntervalMs) * multiplier));
}

void AccountSessionService::startPurchasePoll(int delay) {
    if (delay > 0)
        m_purchasePollElapsed.start();
    else
        m_purchasePollElapsed.invalidate();
    m_purchase.m_poll.start(delay);
}

int AccountSessionService::previousRegistrationPollDelay() const {
    return static_cast<int>(
        std::min<qint64>(30000, qint64(m_options.pollIntervalMs) * (m_accountPageVisible ? 2 : 4)));
}

void AccountSessionService::schedulePreviousRegistrationPoll() {
    const bool pending =
        std::any_of(m_previousRegistrations.begin(), m_previousRegistrations.end(),
                    [](auto value) { return !canDismissPreviousRegistration(value.toObject()); });
    if (!pending)
        m_previousRegistrationPoll.stop();
    else if (!m_previousRegistrationPoll.isActive()) {
        m_previousRegistrationPollElapsed.start();
        m_previousRegistrationPoll.start(previousRegistrationPollDelay());
    }
}

void AccountSessionService::pollPreviousRegistration() {
    schedulePreviousRegistrationPoll();
    if (!m_previousRegistrationQueries.isEmpty())
        return;
    const auto count = m_previousRegistrations.size();
    for (qsizetype offset = 0; offset < count; ++offset) {
        const auto index = (m_previousRegistrationCursor + offset) % count;
        const auto entry = m_previousRegistrations.at(index).toObject();
        const auto id = entry.value(QStringLiteral("request_id")).toString();
        if (canDismissPreviousRegistration(entry))
            continue;
        m_previousRegistrationCursor = (index + 1) % count;
        queryPreviousRegistration(id, false);
        return;
    }
}

void AccountSessionService::refreshPreviousRegistration(const QString& requestId) {
    queryPreviousRegistration(requestId, true);
}

void AccountSessionService::dismissPreviousRegistration(const QString& requestId) {
    const auto index = previousRegistrationIndex(requestId);
    if (index < 0 || !canDismissPreviousRegistration(m_previousRegistrations.at(index).toObject()))
        return;
    m_previousRegistrations.removeAt(index);
    persist();
    emit changed();
}

void AccountSessionService::queryPreviousRegistration(const QString& requestId,
                                                      bool queryPlatform) {
    const auto index = previousRegistrationIndex(requestId);
    if (index < 0)
        return;
    const auto proof = m_previousRegistrations.at(index)
                           .toObject()
                           .value(QStringLiteral("registration_proof"))
                           .toString();
    if (proof.isEmpty())
        return;
    if (m_previousRegistrationQueries.contains(requestId)) {
        if (queryPlatform && !m_previousManualRefreshes.contains(requestId)) {
            m_previousManualRefreshes.insert(requestId);
            emit changed();
        }
        return;
    }
    m_previousRegistrationQueries.insert(requestId);
    if (queryPlatform) {
        m_previousManualRefreshes.insert(requestId);
        emit changed();
    }
    const auto path = QStringLiteral("/registration/requests/") + requestId +
                      (queryPlatform ? QStringLiteral("/refresh") : QString());
    send(
        queryPlatform ? "POST" : "GET", path, {},
        [this, requestId, queryPlatform](const QJsonObject& data, const RequestFailure& error) {
            m_previousRegistrationQueries.remove(requestId);
            const bool manualRefresh = m_previousManualRefreshes.remove(requestId);
            const auto index = previousRegistrationIndex(requestId);
            if (index < 0)
                return;
            const auto previous = m_previousRegistrations.at(index).toObject();
            auto entry = previous;
            QString orderState;
            if (error.isEmpty() &&
                data.value(QStringLiteral("request_id")).toString() == requestId) {
                orderState = registrationOrderState(data);
                const auto state = data.value(QStringLiteral("state")).toString();
                if (!state.isEmpty())
                    entry.insert(QStringLiteral("state"), state);
                if (state == u"fulfilled")
                    orderState = QStringLiteral("paid");
            }
            if (error.code == u"invalid_registration_proof")
                orderState = QStringLiteral("unavailable");
            else if (!error.isEmpty() && queryPlatform)
                fail(error);
            if (!orderState.isEmpty()) {
                entry.insert(QStringLiteral("order_state"), orderState);
                if (orderState == u"paid" || orderState == u"refunded" || orderState == u"failed" ||
                    orderState == u"unavailable")
                    entry.remove(QStringLiteral("registration_proof"));
            }
            const bool updated = entry != previous;
            if (updated) {
                m_previousRegistrations.replace(index, entry);
                persist();
                schedulePreviousRegistrationPoll();
            }
            if (manualRefresh && !queryPlatform &&
                entry.contains(QStringLiteral("registration_proof"))) {
                queryPreviousRegistration(requestId, true);
            } else if (updated || manualRefresh) {
                emit changed();
            }
        },
        false, proof);
}

void AccountSessionService::mergePurchaseStatus(const QJsonObject& data) {
    m_purchase.m_notice.clear();
    m_purchase.m_failures = 0;
    const auto serverTime = QDateTime::fromString(
        data.value(QStringLiteral("server_time")).toString(), Qt::ISODateWithMs);
    if (serverTime.isValid())
        m_purchase.m_serverOffsetMs = QDateTime::currentDateTimeUtc().msecsTo(serverTime);
    for (auto it = data.begin(); it != data.end(); ++it) {
        if (it.key() == u"server_time")
            continue;
        if (m_purchase.m_registration && it.key() == u"username" && it.value().isNull())
            continue;
        if (it.key() != u"mini_program_code_data_url" || !it.value().isNull())
            m_purchase.m_request.insert(it.key(), it.value());
    }
    if (data.value(QStringLiteral("state")).toString() == u"expired")
        m_purchase.m_request.remove(QStringLiteral("mini_program_code_data_url"));
}

void AccountSessionService::replacePurchase() {
    const bool registration = m_purchase.registration();
    if (!m_purchase.canReplace() || m_purchase.replacing() || m_purchase.cancelling() ||
        m_purchase.queryingPlatform() || m_busy || (registration ? signedIn() : !signedIn()))
        return;

    const auto id = m_purchase.m_request.value(QStringLiteral("request_id")).toString();
    const auto path = (registration ? QStringLiteral("/registration/requests/")
                                    : QStringLiteral("/purchases/requests/")) +
                      id + QStringLiteral("/replace");
    // An older GET may still be in flight. Only the replacement may advance the current code.
    const auto generation = ++m_purchase.m_generation;
    m_purchase.m_poll.stop();
    m_purchase.m_pollBusy = m_purchase.m_queryPlatform = false;
    m_purchase.m_replaceBusy = true;
    m_purchase.m_recoverReplacement = true;
    m_error.clear();
    persist();
    emit changed();
    send(
        "POST", path, {},
        [this, generation, registration, id](const QJsonObject& data, const RequestFailure& error) {
            if (generation != m_purchase.m_generation)
                return;
            m_purchase.m_replaceBusy = false;
            const auto previous = data.value(QStringLiteral("previous")).toObject();
            const auto next = data.value(QStringLiteral("replacement")).toObject();
            const auto nextId = next.value(QStringLiteral("request_id")).toString();
            const auto nextState = next.value(QStringLiteral("state")).toString();
            if (!error.isEmpty() || previous.value(QStringLiteral("request_id")).toString() != id ||
                (!next.isEmpty() &&
                 (nextId.isEmpty() || nextId == id || nextState.isEmpty() ||
                  (registration &&
                   next.value(QStringLiteral("registration_proof")).toString().isEmpty()) ||
                  (nextState == u"awaiting_payment" &&
                   next.value(QStringLiteral("mini_program_code_data_url"))
                       .toString()
                       .isEmpty())))) {
                // A dropped reply can hide a successful commit. The original ID
                // recovers that same operation, including after a restart.
                m_purchase.m_recoverReplacement =
                    error.status == 0 || error.status == 502 || error.status == 504;
                m_purchase.m_failures = std::min(m_purchase.m_failures + 1, 4);
                persist();
                startPurchasePoll(purchasePollDelay());
                fail(error.isEmpty() ? RequestFailure{QStringLiteral("request_failed"), 0} : error);
                return;
            }
            m_purchase.m_recoverReplacement = false;
            mergePurchaseStatus(previous);
            if (!next.isEmpty()) {
                if (!registration) {
                    m_previousTopUps.append(id);
                    if (!m_previousTopUpPoll.isActive())
                        m_previousTopUpPoll.start(previousRegistrationPollDelay());
                }
                acceptPurchase(next, registration);
            } else {
                persist();
                if (m_purchase.shouldPollPayment())
                    startPurchasePoll(purchasePollDelay());
                emit changed();
            }
            if (!registration)
                refreshAccountAfterChange();
            else if (m_purchase.m_request.value(QStringLiteral("state")).toString() == u"fulfilled")
                claimRegistration();
        },
        !registration, m_purchase.m_proof);
}

void AccountSessionService::clearTopUps() {
    m_previousTopUpPoll.stop();
    m_previousTopUps.clear();
    if (!m_purchase.registration())
        resetPurchase();
}

void AccountSessionService::pollPreviousTopUp() {
    if (!signedIn() || m_previousTopUps.isEmpty())
        return;
    const auto id = m_previousTopUps.first();
    send(
        "GET", QStringLiteral("/purchases/requests/") + id, {},
        [this, id, owner = m_accountId](const QJsonObject& data, const RequestFailure& error) {
            if (!signedIn() || owner != m_accountId || !m_previousTopUps.removeOne(id))
                return;
            const auto state = data.value(QStringLiteral("state")).toString();
            if (error.status == 404 ||
                (error.isEmpty() && data.value(QStringLiteral("request_id")).toString() == id &&
                 !state.isEmpty() && !continuingPurchase(state))) {
                persist();
                refreshAccountAfterChange();
            } else {
                m_previousTopUps.append(id);
            }
            if (!m_previousTopUps.isEmpty())
                m_previousTopUpPoll.start(previousRegistrationPollDelay());
        },
        true);
}

void AccountSessionService::refreshPurchase(bool queryPlatform) {
    if (m_purchase.m_request.isEmpty() || m_purchase.m_cancelBusy || m_purchase.replacing())
        return;
    if (m_purchase.m_recoverReplacement && m_purchase.canReplace() &&
        m_purchase.registration() != signedIn()) {
        replacePurchase();
        return;
    }
    if (m_purchase.m_registration ? m_purchase.m_proof.isEmpty() : !signedIn())
        return;
    if (m_purchase.m_pollBusy) {
        // Run a requested manual refresh after the current automatic poll finishes.
        if (queryPlatform && !m_purchase.m_queryPlatform) {
            m_purchase.m_queryPlatform = true;
            emit changed();
        }
        return;
    }
    m_purchase.m_poll.stop();
    if (queryPlatform)
        m_purchase.m_failures = 0;
    m_purchase.m_pollBusy = true;
    m_purchase.m_queryPlatform = queryPlatform;
    emit changed();
    const QString id = m_purchase.m_request.value(QStringLiteral("request_id")).toString();
    const quint64 purchaseGeneration = m_purchase.m_generation;
    const QString path = (m_purchase.m_registration ? QStringLiteral("/registration/requests/")
                                                    : QStringLiteral("/purchases/requests/")) +
                         id + (queryPlatform ? QStringLiteral("/refresh") : QString());
    send(
        queryPlatform ? "POST" : "GET", path, {},
        [this, purchaseGeneration, queryPlatform](const QJsonObject& data,
                                                  const RequestFailure& error) {
            if (m_purchase.m_generation != purchaseGeneration)
                return;
            if (m_purchase.m_registration && error.code == u"invalid_registration_proof") {
                m_purchase.m_request.insert(QStringLiteral("state"), QStringLiteral("expired"));
                m_purchase.m_request.insert(QStringLiteral("order_state"),
                                            QStringLiteral("unavailable"));
                m_purchase.m_request.remove(QStringLiteral("mini_program_code_data_url"));
                m_purchase.m_proof.clear();
                m_purchase.m_notice.clear();
                suppressAutomaticSignIn();
            } else if (!error.isEmpty()) {
                fail(error);
                m_purchase.m_failures = std::min(m_purchase.m_failures + 1, 4);
            } else {
                const auto previousRequest = m_purchase.m_request;
                mergePurchaseStatus(data);
                if (m_purchase.m_request != previousRequest || !m_storageNotice.isEmpty())
                    persist();
                if (data.value(QStringLiteral("state")).toString() == u"fulfilled") {
                    if (m_purchase.m_registration && m_purchase.m_autoClaim && !signedIn())
                        claimRegistration();
                    else if (signedIn()) {
                        refreshAccountAfterChange();
                    }
                }
            }
            m_purchase.m_pollBusy = false;
            if (!queryPlatform && m_purchase.m_queryPlatform && m_purchase.canRefreshPayment()) {
                refreshPurchase(true);
                return;
            }
            if (m_purchase.shouldPollPayment())
                startPurchasePoll(purchasePollDelay());
            emit changed();
        },
        !m_purchase.m_registration, m_purchase.m_proof);
}
void AccountSessionService::claimRegistration() {
    if (m_busy || m_purchase.m_claimBusy || m_registrationClaimRetry.isActive() ||
        !m_purchase.m_registration || !m_purchase.m_autoClaim || signedIn() || m_refreshing ||
        m_purchase.m_proof.isEmpty() ||
        m_purchase.m_request.value(QStringLiteral("state")).toString() != u"fulfilled")
        return;
    m_purchase.m_claimBusy = true;
    const QString id = m_purchase.m_request.value(QStringLiteral("request_id")).toString();
    const quint64 purchaseGeneration = m_purchase.m_generation;
    send(
        "POST", QStringLiteral("/registration/requests/") + id + QStringLiteral("/claim"), {},
        [this, purchaseGeneration](const QJsonObject& data, const RequestFailure& error) {
            if (m_purchase.m_generation != purchaseGeneration)
                return;
            m_purchase.m_claimBusy = false;
            if (!m_purchase.m_autoClaim || signedIn())
                return;
            if (!error.isEmpty()) {
                fail(error);
                m_purchase.m_notice = QString::fromUtf8(
                    QT_TRANSLATE_NOOP("snow_shot::app::AccountSessionService",
                                      "Your account is activated. Sign in with your username "
                                      "and password if automatic sign-in does not complete"));
                if (error.status == 0 || error.status == 429 || error.status >= 500) {
                    m_registrationClaimRetry.start(std::min(
                        30000, m_options.pollIntervalMs * (1 << m_registrationClaimFailures)));
                    m_registrationClaimFailures = std::min(m_registrationClaimFailures + 1, 4);
                } else {
                    m_purchase.m_autoClaim = false;
                }
            } else {
                resetRegistrationClaimRetry();
                m_purchase.m_poll.stop();
                ++m_purchase.m_generation;
                m_purchase.m_pollBusy = false;
                m_purchase.m_queryPlatform = false;
                m_purchase.m_autoClaim = false;
                m_purchase.m_proof.clear();
                m_purchase.m_request = {};
                acceptSession(data);
                refreshAccountAfterChange();
                if (signedIn())
                    emit registrationActivated();
            }
            persist();
            emit changed();
        },
        false, m_purchase.m_proof);
}
void AccountSessionService::resetRegistrationClaimRetry() {
    m_registrationClaimRetry.stop();
    m_registrationClaimFailures = 0;
}
void AccountSessionService::cancelPurchase() {
    if (m_purchase.m_registration || !m_purchase.pending() || m_purchase.replacing() ||
        m_purchase.m_cancelBusy || !signedIn())
        return;
    m_purchase.m_poll.stop();
    const quint64 purchaseGeneration = ++m_purchase.m_generation;
    m_purchase.m_pollBusy = false;
    m_purchase.m_queryPlatform = false;
    m_purchase.m_cancelBusy = true;
    m_purchase.m_notice.clear();
    emit changed();
    const QString id = m_purchase.m_request.value(QStringLiteral("request_id")).toString();
    send(
        "POST", QStringLiteral("/purchases/requests/") + id + QStringLiteral("/cancel"), {},
        [this, purchaseGeneration](const QJsonObject& data, const RequestFailure& error) {
            if (m_purchase.m_generation != purchaseGeneration)
                return;
            m_purchase.m_cancelBusy = false;
            if (!error.isEmpty()) {
                fail(error);
            } else {
                for (auto it = data.begin(); it != data.end(); ++it) {
                    if (it.key() != u"server_time" &&
                        (it.key() != u"mini_program_code_data_url" || !it.value().isNull()))
                        m_purchase.m_request.insert(it.key(), it.value());
                }
                const QString state =
                    m_purchase.m_request.value(QStringLiteral("state")).toString();
                if (state == u"failed" || state == u"expired") {
                    clearPurchase();
                    return;
                }
                if (state == u"fulfilled") {
                    refreshAccountAfterChange();
                } else if (m_purchase.pending()) {
                    m_purchase.m_notice = QString::fromUtf8(
                        QT_TRANSLATE_NOOP("snow_shot::app::AccountSessionService",
                                          "This payment is already being processed. We will keep "
                                          "checking its result"));
                }
                persist();
            }
            if (m_purchase.pending())
                startPurchasePoll(purchasePollDelay());
            emit changed();
        },
        true);
}
void AccountSessionService::dismissPurchase() {
    if (m_purchase.pending())
        return;
    if (m_purchase.canRefreshPayment())
        retainPreviousRegistration();
    clearPurchase();
}
void AccountSessionService::clearPurchase() {
    resetPurchase();
    persist();
    emit changed();
}
void AccountSessionService::resetPurchase() {
    resetRegistrationClaimRetry();
    m_purchase.m_poll.stop();
    ++m_purchase.m_generation;
    m_purchase.m_replaceBusy = m_purchase.m_recoverReplacement = false;
    m_purchase.m_request = {};
    m_purchase.m_proof.clear();
    m_purchase.m_notice.clear();
    m_purchase.m_pollBusy = false;
    m_purchase.m_queryPlatform = false;
    m_purchase.m_cancelBusy = false;
    m_purchase.m_claimBusy = false;
    m_purchase.m_autoClaim = false;
    m_purchase.m_failures = 0;
}
void AccountSessionService::setAccountPageVisible(bool visible) {
    if (m_accountPageVisible == visible)
        return;
    m_accountPageVisible = visible;
    if (m_previousRegistrationPoll.isActive())
        m_previousRegistrationPoll.start(
            remainingPollDelay(previousRegistrationPollDelay(), m_previousRegistrationPollElapsed));
    if (m_purchase.m_poll.isActive() && m_purchasePollElapsed.isValid())
        m_purchase.m_poll.start(remainingPollDelay(purchasePollDelay(), m_purchasePollElapsed));
    if (visible) {
        refreshAccountAfterChange();
    } else {
        m_accountRefresh.stop();
        m_accountRefreshPending = m_transactionsRefreshPending = false;
    }
}

void AccountSessionService::scheduleAccountRefresh() {
    if (signedIn() && m_accountPageVisible && !m_accountRefresh.isActive())
        m_accountRefresh.start();
}

void AccountSessionService::refreshAccountAfterChange() {
    m_accountRefresh.stop();
    if (m_accountBusy)
        m_accountRefreshPending = m_accountPageVisible;
    else
        refreshAccount();
    if (m_accountPageVisible)
        loadTransactions();
}

void AccountSessionService::refreshAccount() {
    if (!signedIn() || m_accountBusy)
        return;
    m_accountRefreshPending = false;
    m_accountBusy = true;
    send(
        "GET", QStringLiteral("/account"), {},
        [this](const QJsonObject& data, const RequestFailure& error) {
            m_accountBusy = false;
            if (m_accountRefreshPending)
                refreshAccount();
            if (!error.isEmpty())
                fail(error);
            else {
                m_account = data;
                emit changed();
            }
        },
        true);
}
void AccountSessionService::loadTransactions(bool append) {
    if (!signedIn())
        return;
    if (m_transactionsBusy) {
        if (!append && m_accountPageVisible)
            m_transactionsRefreshPending = true;
        return;
    }
    m_transactionsRefreshPending = false;
    m_transactionsBusy = true;
    QString path = QStringLiteral("/account/transactions?limit=20");
    if (append && !m_nextCursor.isEmpty())
        path +=
            QStringLiteral("&cursor=") + QString::fromLatin1(QUrl::toPercentEncoding(m_nextCursor));
    send(
        "GET", path, {},
        [this, append](const QJsonObject& data, const RequestFailure& error) {
            m_transactionsBusy = false;
            if (m_transactionsRefreshPending)
                loadTransactions();
            if (!error.isEmpty()) {
                fail(error);
                return;
            }
            if (!append)
                m_transactions = {};
            for (const auto& item : data.value(QStringLiteral("items")).toArray())
                m_transactions.append(item);
            m_nextCursor = data.value(QStringLiteral("next_cursor")).toString();
            emit changed();
        },
        true);
}
} // namespace snow_shot::app
