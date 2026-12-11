#include "recordingexporttask.h"
#include <QJsonArray>

namespace {
using Phase = RecordingExportState::Phase;
using Action = RecordingExportState::Action;
struct ActionName {
    Action action;
    QString name;
};
const ActionName actionNames[] = {{Action::Cancel, QStringLiteral("cancel_render")},
                                  {Action::Retry, QStringLiteral("retry")},
                                  {Action::Keep, QStringLiteral("keep_source")},
                                  {Action::Original, QStringLiteral("use_original_recording")},
                                  {Action::Discard, QStringLiteral("discard")}};

QString phaseName(Phase phase) {
    switch (phase) {
    case Phase::PreparingSource:
        return QStringLiteral("preparing_source");
    case Phase::Queued:
        return QStringLiteral("queued");
    case Phase::Preparing:
        return QStringLiteral("preparing");
    case Phase::Rendering:
        return QStringLiteral("rendering");
    case Phase::Finalizing:
        return QStringLiteral("finalizing");
    case Phase::Cancelling:
        return QStringLiteral("cancelling");
    case Phase::Retained:
        return QStringLiteral("retained");
    case Phase::Succeeded:
        return QStringLiteral("succeeded");
    case Phase::Kept:
        return QStringLiteral("kept");
    case Phase::Discarded:
        return QStringLiteral("discarded");
    case Phase::Canceled:
        return QStringLiteral("canceled");
    case Phase::Failed:
        return QStringLiteral("failed");
    }
    Q_UNREACHABLE();
}
} // namespace

bool RecordingExportState::terminal() const {
    return phase == Phase::Succeeded || phase == Phase::Failed || phase == Phase::Canceled ||
           phase == Phase::Kept || phase == Phase::Discarded;
}

RecordingExportState::Action RecordingExportState::parseAction(QStringView name) {
    for (const auto& entry : actionNames)
        if (name == entry.name)
            return entry.action;
    return Action::None;
}

QJsonArray RecordingExportState::availableActions() const {
    QJsonArray result;
    for (const auto& entry : actionNames)
        if (actions.testFlag(entry.action))
            result.append(entry.name);
    return result;
}

void RecordingExportState::writeProgress(QJsonObject& object) const {
    object.insert(QStringLiteral("render_phase"), phaseName(phase));
    object.insert(QStringLiteral("render_progress"), percent);
    object.insert(QStringLiteral("source_retained"), sourceRetained());
    object.insert(QStringLiteral("source_path"), sourcePath);
    if (durationMs)
        object.insert(QStringLiteral("render_duration_ms"), *durationMs);
}

bool RecordingExportTask::control(Action action) {
    switch (action) {
    case Action::Cancel:
        return cancel();
    case Action::Retry:
        return retry();
    case Action::Original:
        return useOriginalRecording();
    case Action::Keep:
        return release(false);
    case Action::Discard:
        return release(true);
    case Action::None:
        return false;
    }
    Q_UNREACHABLE();
}
