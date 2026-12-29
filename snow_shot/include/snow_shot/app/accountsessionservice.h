#ifndef SNOW_SHOT_APP_ACCOUNTSESSIONSERVICE_H
#define SNOW_SHOT_APP_ACCOUNTSESSIONSERVICE_H

#include <QDateTime>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QTimer>
#include <QUrlQuery>

#include <functional>
#include <memory>
#include <optional>

class QNetworkAccessManager;
class QNetworkReply;
class SnowShotApiClient;

namespace snow_shot::storage {
class AccountSecretStore;
}
namespace snow_shot::app {
class AccountSessionService;

class AccountPurchaseCoordinator final : public QObject {
    Q_OBJECT
  public:
    explicit AccountPurchaseCoordinator(QObject* parent = nullptr);
    [[nodiscard]] const QJsonObject& request() const {
        return m_request;
    }
    [[nodiscard]] bool pending() const;
    [[nodiscard]] bool canRefreshPayment() const;
    [[nodiscard]] bool shouldPollPayment() const;
    [[nodiscard]] bool polling() const {
        return m_pollBusy;
    }
    [[nodiscard]] bool queryingPlatform() const {
        return m_pollBusy && m_queryPlatform;
    }
    [[nodiscard]] bool cancelling() const {
        return m_cancelBusy;
    }
    [[nodiscard]] bool canReplace() const;
    [[nodiscard]] bool replacing() const {
        return m_replaceBusy;
    }
    [[nodiscard]] bool registration() const {
        return m_registration;
    }
    [[nodiscard]] qint64 remainingSeconds() const;
    [[nodiscard]] int nextPollDelayMs() const {
        return m_poll.interval();
    }
    [[nodiscard]] QString notice() const;

  signals:
    void changed();
    void refreshRequested();

  private:
    friend class AccountSessionService;
    QJsonObject m_request;
    QString m_proof;
    QString m_notice;
    QTimer m_poll;
    quint64 m_generation = 0;
    bool m_registration = true;
    bool m_pollBusy = false;
    bool m_queryPlatform = false;
    bool m_cancelBusy = false;
    bool m_replaceBusy = false;
    bool m_recoverReplacement = false;
    bool m_autoClaim = true;
    bool m_claimBusy = false;
    qint64 m_serverOffsetMs = 0;
    int m_failures = 0;
};

class AccountSessionService final : public QObject {
    Q_OBJECT
  public:
    struct Options {
        bool persistSecrets = true;
        QString secretDirectory;
        QString profileIdentity;
        int pollIntervalMs = 3000;
        QString previousProfileIdentity{};
    };
    explicit AccountSessionService(SnowShotApiClient& client, QObject* parent = nullptr);
    AccountSessionService(SnowShotApiClient& client, Options options, QObject* parent = nullptr);
    ~AccountSessionService() override;
    static AccountSessionService* forClient(SnowShotApiClient* client);

    struct SettingsSyncAccount {
        QString serviceUrl;
        QString accountId;
        bool authenticated = false;
        bool canRestore = false;
    };
    using SettingsSyncCompletion = std::function<void(const QJsonObject&, int)>;

    [[nodiscard]] SettingsSyncAccount settingsSyncAccount() const;
    void requestSettingsSync(const QUrlQuery& query, const QJsonObject& update,
                             SettingsSyncCompletion completion);
    void cancelSettingsSyncRequest();
    void restoreSettingsSyncSession();

    [[nodiscard]] bool signedIn() const {
        return !m_accessToken.isEmpty();
    }
    [[nodiscard]] bool busy() const {
        return m_busy;
    }
    [[nodiscard]] QString error() const;
    [[nodiscard]] QString fieldError(const QString& field) const;
    [[nodiscard]] QString storageNotice() const;
    [[nodiscard]] const QJsonObject& account() const {
        return m_account;
    }
    [[nodiscard]] const QJsonObject& captcha() const {
        return m_captcha;
    }
    [[nodiscard]] const QJsonArray& transactions() const {
        return m_transactions;
    }
    [[nodiscard]] bool hasMoreTransactions() const {
        return !m_nextCursor.isEmpty();
    }
    [[nodiscard]] AccountPurchaseCoordinator& purchase() {
        return m_purchase;
    }
    [[nodiscard]] QJsonArray previousRegistrations() const;
    [[nodiscard]] static QString formatCredits(const QString& nanos);
    [[nodiscard]] static QString formatCreditAmount(const QString& nanos);

    void signIn(const QString& username, const QString& password);
    void signOut();
    void loadCaptcha();
    void registerAccount(const QString& username, const QString& password,
                         const QString& confirmation, const QString& answer);
    void beginTopUp();
    void replacePurchase();
    void refreshPurchase(bool queryPlatform = false);
    void refreshPreviousRegistration(const QString& requestId);
    void dismissPreviousRegistration(const QString& requestId);
    void cancelPurchase();
    void dismissPurchase();
    void setAccountPageVisible(bool visible);
    void refreshAccount();
    void loadTransactions(bool append = false);
    void clearError();
    void clearFieldError(const QString& field);

  signals:
    void changed();
    void requestFailed();
    void signedInChanged(bool signedIn);
    void settingsSyncAccountChanged(bool discardPending);
    void registrationActivated();

  private:
    struct RequestFailure {
        QString code;
        int status = 0;
        [[nodiscard]] bool isEmpty() const {
            return code.isEmpty();
        }
    };
    using Completion = std::function<void(const QJsonObject&, const RequestFailure&)>;
    void send(const QByteArray& method, const QString& path, const QJsonObject& body,
              Completion completion, bool authenticated = false, const QString& proof = {},
              const QString& operation = {}, bool retried = false,
              std::optional<quint64> syncGeneration = std::nullopt);
    void refreshSession(std::function<void(bool)> completion, bool quiet = false);
    void acceptSession(const QJsonObject& session, bool sameAccountRefresh = false);
    void acceptPurchase(const QJsonObject& request, bool registration);
    void mergePurchaseStatus(const QJsonObject& data);
    void clearTopUps();
    void pollPreviousTopUp();
    void retainPreviousRegistration();
    [[nodiscard]] qsizetype previousRegistrationIndex(const QString& requestId) const;
    [[nodiscard]] int purchasePollDelay() const;
    void startPurchasePoll(int delay);
    [[nodiscard]] int previousRegistrationPollDelay() const;
    void schedulePreviousRegistrationPoll();
    void scheduleAccountRefresh();
    void refreshAccountAfterChange();
    void pollPreviousRegistration();
    void queryPreviousRegistration(const QString& requestId, bool queryPlatform);
    void clearPurchase();
    void resetPurchase();
    void claimRegistration();
    void resetRegistrationClaimRetry();
    void resetOrigin();
    void persist();
    void setBusy(bool value);
    void fail(const QString& message);
    void fail(const RequestFailure& failure);
    void failField(const QString& field, const QString& message);
    void suppressAutomaticSignIn();

    QPointer<SnowShotApiClient> m_client;
    QNetworkAccessManager* m_network = nullptr;
    std::unique_ptr<storage::AccountSecretStore> m_secrets;
    Options m_options;
    AccountPurchaseCoordinator m_purchase;
    QElapsedTimer m_purchasePollElapsed;
    QStringList m_previousTopUps;
    QTimer m_previousTopUpPoll;
    QJsonArray m_previousRegistrations;
    QSet<QString> m_previousRegistrationQueries;
    QSet<QString> m_previousManualRefreshes;
    QTimer m_previousRegistrationPoll;
    QElapsedTimer m_previousRegistrationPollElapsed;
    qsizetype m_previousRegistrationCursor = 0;
    QTimer m_accountRefresh;
    QTimer m_registrationClaimRetry;
    int m_registrationClaimFailures = 0;
    QTimer m_tokenRefresh;
    QSet<QNetworkReply*> m_replies;
    QString m_origin;
    QString m_accountId;
    QString m_accessToken;
    QString m_refreshToken;
    QString m_error;
    QMap<QString, QString> m_fieldErrors;
    QString m_storageNotice;
    QString m_nextCursor;
    QJsonObject m_account;
    QJsonObject m_captcha;
    QJsonArray m_transactions;
    quint64 m_generation = 0;
    quint64 m_settingsSyncGeneration = 0;
    QPointer<QNetworkReply> m_settingsSyncReply;
    bool m_busy = false;
    bool m_accountBusy = false;
    bool m_accountPageVisible = false;
    bool m_accountRefreshPending = false;
    bool m_transactionsBusy = false;
    bool m_transactionsRefreshPending = false;
    bool m_refreshing = false;
    bool m_reportRefreshFailure = false;
    QList<std::function<void(bool)>> m_refreshWaiters;
};
} // namespace snow_shot::app

#endif
