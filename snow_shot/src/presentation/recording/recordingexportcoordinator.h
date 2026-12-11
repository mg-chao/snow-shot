#pragma once

#include "recordingexporttask.h"
#include "recordingrecovery.h"
#include "snow_shot/presentation/windowshortcutmanager.h"
#include <QHash>

// GUI-thread owner of exports. An entry may be announced while its capture is
// stopping, then handed a worker when the source is durable.
class RecordingExportCoordinator final : public QObject {
  public:
    using QObject::QObject;
    struct Submission {
        QString id;
        QString recordingId;
        QString destination;
        QString format;
        QString recoveryOutput;
        qint64 durationMs = 0;
        bool copy = false;
        bool notify = false;
        bool automated = false;
        bool showProgress = true;
        bool autoExit = false;
        std::function<void()> recovered;
    };
    void announce(const Submission& submission, RecordingExportTask* worker = nullptr);
    void attach(const QString& id, RecordingExportTask* worker);
    void finish(const QString& id, RecordingExportTask::Outcome outcome, const QString& error = {});
    bool control(const QString& id, const QString& action);
    void keepSources(const QString& recordingId);
    [[nodiscard]] QJsonObject state(const QString& id) const;
    [[nodiscard]] QStringList eligible(const QString& recordingId, const QString& action) const;
    [[nodiscard]] bool active() const {
        return !m_entries.isEmpty();
    }
    using Recoveries = QHash<QString, snow_shot::presentation::recording::RecoveryRecord>;
    Recoveries prepareForSessionEnd();
    void shutdown();

    std::function<bool()> startRecording;
    std::function<void(const Submission&, const QJsonObject&)> changed;
    std::function<void(const Submission&, const QJsonObject&)> completed;

  private:
    struct Entry {
        Submission request;
        RecordingExportTask* worker = nullptr;
        QJsonObject snapshot;
    };
    void refresh(const QString& id);
    void watchWindow(QWidget* window);
    snow_shot::presentation::WindowShortcutManager* m_shortcuts = nullptr;
    QHash<QString, Entry> m_entries;
};
