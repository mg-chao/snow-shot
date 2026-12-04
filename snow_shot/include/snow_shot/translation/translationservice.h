#ifndef SNOW_SHOT_TRANSLATION_TRANSLATIONSERVICE_H
#define SNOW_SHOT_TRANSLATION_TRANSLATIONSERVICE_H

#include "snow_shot/app/edition.h"

#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
#include "snow_shot/network/snowshotapiclient.h"
#include "snow_shot/translation/translationlanguagedetector.h"

#include <QLocale>
#include <QJsonValue>
#include <QMap>
#include <QStringList>
#include <optional>
#endif

#include <QString>

namespace snow_shot::storage {
class ConfigurationStore;
}

namespace snow_shot::translation {
struct TranslationPreferences {
    QString sourceLanguage;
    QString targetLanguage;
    QString modelId;
    QString secondaryTargetLanguage = QStringLiteral("en");
    int languageDetectionConfidenceThreshold = 60;
    friend bool operator==(const TranslationPreferences&, const TranslationPreferences&) = default;
};

class TranslationService;
class TranslationJob;

#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
struct TranslationPreferenceChanges {
    std::optional<QString> sourceLanguage;
    std::optional<QString> targetLanguage;
    std::optional<QString> modelId;
    std::optional<QString> secondaryTargetLanguage;
    std::optional<int> languageDetectionConfidenceThreshold;
};

// One catalog and settings binding per client/store pair. The application owns the client;
// standalone consumers may supply an isolated client and store through the same boundary.
class TranslationService final : public QObject {
    Q_OBJECT
  public:
    enum class ChangeReason { UserPreferences, Catalog, ModelInvalidated, RemotePreferences };
    static TranslationService& forClient(SnowShotApiClient& client,
                                         storage::ConfigurationStore& settings,
                                         const QLocale& locale,
                                         TranslationLanguageDetector languageDetector = {});
    ~TranslationService() override;
    const QVector<SnowShotChatModel>& models() const {
        return m_models;
    }
    const TranslationPreferences& preferences() const {
        return m_preferences;
    }
    bool loadingModels() const {
        return m_modelsToken != 0 || m_fastCatalogToken != 0;
    }
    QString errorText() const;
    static QString modelConfigurationChangedText();
    bool savePreferences(const TranslationPreferences& preferences);
    bool savePreferenceChanges(const TranslationPreferenceChanges& changes);
    void refreshModels(bool force = false);
    void setLocale(const QLocale& locale);
    TranslationJob* createJob(const QStringList& texts, QObject* owner);
    TranslationJob* createJob(const QStringList& texts, const TranslationPreferences& preferences,
                              QObject* owner);

  signals:
    void catalogChanged();
    void preferencesChanged(snow_shot::translation::TranslationService::ChangeReason reason);
    void modelInvalidated(const QString& id);
    void unavailable();

  private:
    friend class TranslationJob;
    TranslationService(SnowShotApiClient& client, storage::ConfigurationStore& settings,
                       QLocale locale, TranslationLanguageDetector languageDetector);
    // No outcome means a nested preference write or destruction retired this transaction.
    std::optional<bool> writePreferences(const QMap<QString, QJsonValue>& values,
                                         ChangeReason reason);
    void syncPreferences(ChangeReason reason);
    bool refreshFastCatalog(bool force);
    void publishModels(bool resolveSelection);
    QPointer<SnowShotApiClient> m_client;
    QPointer<storage::ConfigurationStore> m_settings;
    QLocale m_locale;
    QString m_defaultTarget;
    QVector<SnowShotChatModel> m_models;
    TranslationPreferences m_preferences;
    TranslationLanguageDetector m_languageDetector;
    SnowShotApiClient::RequestToken m_modelsToken = 0;
    SnowShotApiClient::RequestToken m_fastCatalogToken = 0;
    bool m_fastCatalogAttempted = false;
    bool m_fastCatalogConfirmed = false;
    bool m_fastAvailable = false;
    QString m_catalogError;
    bool m_catalogAttempted = false;
    bool m_storageError = false;
    bool m_modelInvalidationPending = false;
    bool m_saving = false;
    quint64 m_preferencesGeneration = 0;
};

class TranslationJob final : public QObject {
    Q_OBJECT
  public:
    enum class State {
        Idle,
        WaitingForModels,
        Streaming,
        Completed,
        Failed,
        Cancelled,
        Invalidated
    };
    struct Unit {
        QString sourceText;
        QString text;
        State state = State::Idle;
    };
    ~TranslationJob() override;
    void start();
    void retry();
    void cancel();
    State state() const {
        return m_state;
    }
    bool busy() const {
        return m_state == State::WaitingForModels || m_state == State::Streaming;
    }
    const QVector<Unit>& units() const {
        return m_units;
    }
    const TranslationPreferences& preferences() const {
        return m_preferences;
    }
    const SnowShotTranslationResult& result() const {
        return m_result;
    }
    QString errorText() const;

  signals:
    void stateChanged();
    void unitChanged(int index);
    void finished();
    void invalidated();

  private:
    friend class TranslationService;
    TranslationJob(TranslationService& service, const QStringList& texts, QObject* owner);
    void prepare();
    void pump();
    void prepareFastChunks();
    void pumpFast();
    void publishState();
    void fail(const QString& error);
    void invalidateModel(const QString& id);
    QPointer<TranslationService> m_service;
    QPointer<SnowShotApiClient> m_client;
    QVector<Unit> m_units;
    // Unit positions remain public; only exact duplicate input shares a provider request.
    QVector<QVector<int>> m_unitGroups;
    struct FastChunk {
        QString source;
        QString separator;
        QString translated;
        qsizetype group;
    };
    QVector<FastChunk> m_fastChunks;
    QVector<qsizetype> m_fastGroupOffsets;
    qsizetype m_fastNextChunk = 0;
    TranslationPreferences m_preferences;
    std::optional<DetectedTranslationLanguage> m_detectedLanguage;
    QString m_effectiveTargetLanguage;
    QString m_translationMode;
    QHash<int, SnowShotApiClient::RequestToken> m_requests;
    std::shared_ptr<SnowShotApiClient::FreeTranslationJob> m_freeTranslationJob;
    SnowShotTranslationResult m_result;
    State m_state = State::Idle;
    quint64 m_generation = 0;
    bool m_dispatchBlocked = false;
    bool m_fixedPreferences = false;
    bool m_languageDetectionAttempted = false;
};
#endif
} // namespace snow_shot::translation
#endif
