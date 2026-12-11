#pragma once

#include "recordingexporttask.h"
#include "recordingrecovery.h"
#include "snow_shot/presentation/windowshortcutmanager.h"
#include <QHash>
#include <QSet>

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
    struct Snapshot : RecordingExportState {
        qint64 revision = 0;
        [[nodiscard]] QJsonObject toJson(const Submission& request) const;
    };
    void announce(const Submission& submission, RecordingExportTask* worker = nullptr);
    void attach(const QString& id, RecordingExportTask* worker);
    void finish(const QString& id, RecordingExportTask::Outcome outcome, const QString& error = {});
    bool control(const QString& id, RecordingExportState::Action action);
    void keepSources(const QString& recordingId);
    [[nodiscard]] const Snapshot* state(const QString& id) const;
    [[nodiscard]] QStringList eligible(const QString& recordingId,
                                       RecordingExportState::Action action) const;
    [[nodiscard]] bool active() const {
        return !m_entries.isEmpty();
    }
    using Recoveries = QHash<QString, snow_shot::presentation::recording::RecoveryRecord>;
    Recoveries prepareForSessionEnd();
    void shutdown();

    std::function<bool()> startRecording;
    std::function<void(const Submission&, const Snapshot&)> changed;
    std::function<void(const Submission&, const Snapshot&)> completed;

  private:
    struct Entry {
        Submission request;
        RecordingExportTask* worker = nullptr;
        Snapshot snapshot;
    };
    void refresh(const QString& id);
    void schedule(const QString& id);
    void releaseSlot(const QString& id);
    void startWaiting();
    void watchWindow(QWidget* window);
    snow_shot::presentation::WindowShortcutManager* m_shortcuts = nullptr;
    QHash<QString, Entry> m_entries;
    // Native encoders already run their own workers. Bound concurrent media work
    // (including file copies) while leaving synchronous path reuse available.
    static constexpr int maxConcurrentExports = 2;
    QSet<QString> m_running;
    QStringList m_waiting;
};
