#pragma once

#include "snow_shot/presentation/screenrecordingfolder.h"
#include <QJsonObject>
#include <QObject>
#include <functional>
#include <optional>

class QWidget;

struct RecordingExportState {
    enum class Phase {
        PreparingSource,
        Queued,
        Preparing,
        Rendering,
        Finalizing,
        Cancelling,
        Retained,
        Succeeded,
        Kept,
        Discarded,
        Canceled,
        Failed
    };
    enum class Action { None = 0, Cancel = 1, Retry = 2, Keep = 4, Original = 8, Discard = 16 };
    Q_DECLARE_FLAGS(Actions, Action)

    Phase phase = Phase::PreparingSource;
    Actions actions;
    double percent = 0;
    std::optional<qint64> durationMs;
    QString sourcePath;
    QString error;

    bool operator==(const RecordingExportState&) const = default;
    [[nodiscard]] bool terminal() const;
    [[nodiscard]] bool sourceRetained() const {
        return phase == Phase::Retained || phase == Phase::Kept;
    }
    [[nodiscard]] static Action parseAction(QStringView name);
    void writeProgress(QJsonObject& object) const;
    [[nodiscard]] QJsonArray availableActions() const;
};
Q_DECLARE_OPERATORS_FOR_FLAGS(RecordingExportState::Actions)

class RecordingExportTask : public QObject {
  public:
    using QObject::QObject;
    using Phase = RecordingExportState::Phase;
    using Action = RecordingExportState::Action;
    enum class Outcome { Succeeded, UsedOriginal, Kept, Discarded, Canceled, Failed };
    enum class FailurePolicy { AwaitDecision, KeepSource };

    // Every attempt, including a retry from the progress window, goes through the same admission.
    void start() {
        if (schedule)
            schedule();
        else
            begin(false);
    }
    virtual void prepareForSessionEnd() = 0;
    virtual void setFailurePolicy(FailurePolicy policy) = 0;
    bool control(Action action);
    virtual bool cancel() = 0;
    virtual bool retry() = 0;
    virtual bool useOriginalRecording() = 0;
    virtual bool release(bool discard) = 0;
    [[nodiscard]] virtual RecordingExportState state() const = 0;

    QString destination;
    snow_shot::presentation::recording::RecordingPathLease destinationLease;
    std::function<void(QWidget*)> windowOpened;
    std::function<void()> changed;
    std::function<void(Outcome)> finished;

  protected:
    bool queued = false;

  private:
    friend class RecordingExportCoordinator;
    std::function<void()> schedule;
    [[nodiscard]] virtual bool completesInline() const {
        return false;
    }
    virtual void showQueued() = 0;
    virtual void begin(bool wasQueued) = 0;
};
