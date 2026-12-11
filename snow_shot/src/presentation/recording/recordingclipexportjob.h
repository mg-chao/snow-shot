#pragma once

#include "recordingexporttask.h"
#include "snow_recording.h"
#include "snow_shot/runtime/runtimeactivitytracker.h"
#include <QDateTime>
#include <QElapsedTimer>
#include <QPointer>
#include <QRect>
#include <QTimer>
#include <atomic>
#include <future>

class QScreen;
class RecordingRenderDialog;

struct RecordingClipSelection {
    quint64 first = 0;
    quint64 end = 0;
    quint32 speedPercent = 100;
    quint32 volumePercent = 100;
    QString suffix;
    std::shared_ptr<SnowRecordingClipExportPlan> plan;
};

// Shared only by the editor and tasks for this source. Accessed on the GUI thread.
struct RecordingClipExportCache {
    struct File {
        std::shared_ptr<SnowRecordingClipExportResult> result;
        QString path;
        qint64 bytes;
        QDateTime modified;
        bool copy;
    };
    QList<File> files;
    QList<std::shared_ptr<SnowRecordingClipExportPlan>> originalPlans;
};

class RecordingClipExportJob final : public RecordingExportTask {
  public:
    using PathLease = snow_shot::presentation::recording::RecordingPathLease;
    RecordingClipExportJob(RecordingClipSelection selection,
                           std::shared_ptr<RecordingClipExportCache> cache, PathLease source,
                           bool copy, QJsonObject diagnostics, bool visible, QScreen* screen,
                           QRect anchor);
    ~RecordingClipExportJob() override;
    // Resolve reuse and acquire every borrowed path before handing this job to the coordinator.
    bool prepare(const QString& savePath, const std::function<PathLease()>& generate);
    void prepareForSessionEnd() override;
    void setFailurePolicy(FailurePolicy policy) override;
    bool cancel() override;
    bool retry() override;
    bool useOriginalRecording() override;
    bool release(bool discard) override;
    [[nodiscard]] RecordingExportState state() const override;

  private:
    enum class Delivery { Encode, PublishFile, VerifyOriginal };
    void resetAttempt();
    bool resolveDelivery(const QString& requestedPath);
    [[nodiscard]] bool completesInline() const override;
    void showQueued() override;
    void begin(bool wasQueued) override;
    struct PublishResult {
        bool ok = false;
        QString error;
    };
    struct Publication {
        enum State { Copying, Canceled, Committing };
        std::atomic<int> state{Copying};
        std::atomic<int> percent{0};
        PublishResult write(const QString& from, const QString& to, bool copy);
    };
    void poll();
    void startOriginal();
    void publishExisting();
    void succeed();
    void fail(QString error, bool canceled = false, bool sourceChanged = false);
    void close(Outcome outcome);
    void showProgress();
    void update();
    void refreshDialog();
    void report(const QString& event, const QString& message = {}, QtMsgType level = QtInfoMsg);

    const RecordingClipSelection m_selection;
    const std::shared_ptr<RecordingClipExportCache> m_cache;
    const PathLease m_source;
    const bool m_copy;
    QJsonObject m_diagnostics;
    const bool m_visible;
    QPointer<QScreen> m_screen;
    QRect m_anchor;
    Delivery m_delivery = Delivery::Encode;
    PathLease m_reuseFile;
    std::shared_ptr<SnowRecordingClipExportResult> m_result;
    const bool m_upgrade;
    bool m_retained = false;
    bool m_cancelRequested = false;
    bool m_closed = false;
    FailurePolicy m_failurePolicy = FailurePolicy::AwaitDecision;
    QString m_error;
    const char* m_errorTranslation = nullptr;
    double m_percent = 0;
    SnowRecordingClipExport* m_export = nullptr;
    std::shared_ptr<Publication> m_publication;
    std::future<PublishResult> m_publishFuture;
    std::future<void> m_cancelFuture;
    snow_shot::runtime::RuntimeActivityLease m_activity;
    QElapsedTimer m_elapsed;
    QTimer m_timer;
    QPointer<RecordingRenderDialog> m_dialog;
};
