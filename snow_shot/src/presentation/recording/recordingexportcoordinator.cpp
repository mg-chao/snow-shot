#include "recordingexportcoordinator.h"
#include "snow_shot/presentation/automationrevision.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/configurationstore.h"
#include "snow_shot/storage/settingsadapters.h"
#include <QJsonArray>
#include <QPointer>
#include <QWidget>
#include <utility>

namespace {
using Phase = RecordingExportState::Phase;
using Action = RecordingExportState::Action;
using Outcome = RecordingExportTask::Outcome;

Phase finalPhase(Outcome outcome) {
    switch (outcome) {
    case Outcome::Succeeded:
    case Outcome::UsedOriginal:
        return Phase::Succeeded;
    case Outcome::Kept:
        return Phase::Kept;
    case Outcome::Discarded:
        return Phase::Discarded;
    case Outcome::Canceled:
        return Phase::Canceled;
    case Outcome::Failed:
        return Phase::Failed;
    }
    Q_UNREACHABLE();
}
} // namespace

QJsonObject RecordingExportCoordinator::Snapshot::toJson(const Submission& request) const {
    QJsonObject object{
        {QStringLiteral("task_id"), request.id},
        {QStringLiteral("recording_id"), request.recordingId},
        {QStringLiteral("destination"), request.destination},
        {QStringLiteral("format"), request.format},
        {QStringLiteral("action"), request.copy ? QStringLiteral("copy") : QStringLiteral("save")},
        {QStringLiteral("error"), error},
        {QStringLiteral("available_actions"), availableActions()},
        {QStringLiteral("finalized"), phase == Phase::Succeeded},
        {QStringLiteral("revision"), revision}};
    writeProgress(object);
    if (terminal())
        object.insert(QStringLiteral("path"),
                      phase == Phase::Succeeded ? request.destination : QString());
    return object;
}

void RecordingExportCoordinator::announce(const Submission& submission,
                                          RecordingExportTask* worker) {
    m_entries.insert(submission.id, {submission, nullptr, {}});
    if (worker)
        attach(submission.id, worker);
    else
        refresh(submission.id);
}

void RecordingExportCoordinator::attach(const QString& id, RecordingExportTask* worker) {
    const auto entry = m_entries.find(id);
    Q_ASSERT(entry != m_entries.end());
    worker->setParent(this);
    entry->worker = worker;
    worker->windowOpened = [this](QWidget* window) { watchWindow(window); };
    worker->schedule = [this, id] { schedule(id); };
    worker->changed = [this, id] { refresh(id); };
    worker->finished = [this, id](auto outcome) { finish(id, outcome); };
}

void RecordingExportCoordinator::schedule(const QString& id) {
    const auto entry = m_entries.constFind(id);
    if (entry == m_entries.cend() || m_running.contains(id) || m_waiting.contains(id))
        return;
    auto* worker = entry->worker;
    if (worker->completesInline()) {
        worker->begin(false);
    } else if (m_waiting.isEmpty() && m_running.size() < maxConcurrentExports) {
        m_running.insert(id);
        worker->begin(false);
    } else {
        m_waiting.append(id);
        worker->queued = true;
        worker->showQueued();
    }
}

void RecordingExportCoordinator::releaseSlot(const QString& id) {
    m_waiting.removeOne(id);
    if (m_running.remove(id) && !m_waiting.isEmpty())
        QMetaObject::invokeMethod(this, [this] { startWaiting(); }, Qt::QueuedConnection);
}

void RecordingExportCoordinator::startWaiting() {
    const QPointer<RecordingExportCoordinator> guard(this);
    while (guard && !m_waiting.isEmpty() && m_running.size() < maxConcurrentExports) {
        const auto id = m_waiting.takeFirst();
        auto* worker = m_entries.constFind(id)->worker;
        worker->queued = false;
        m_running.insert(id);
        worker->begin(true);
    }
}

void RecordingExportCoordinator::refresh(const QString& id) {
    const auto entry = m_entries.find(id);
    if (entry == m_entries.end())
        return;
    const auto progress = entry->worker ? entry->worker->state() : RecordingExportState{};
    if (entry->snapshot.revision && entry->snapshot == progress)
        return;
    if (progress.phase == Phase::Retained)
        releaseSlot(id);
    const Snapshot snapshot{progress,
                            static_cast<qint64>(snow_shot::presentation::nextAutomationRevision())};
    entry->snapshot = snapshot;
    if (changed) {
        const auto request = entry->request;
        changed(request, snapshot);
    }
}

void RecordingExportCoordinator::finish(const QString& id, Outcome outcome, const QString& error) {
    auto entry = m_entries.take(id);
    if (entry.request.recordingId.isEmpty())
        return;
    releaseSlot(id);
    auto progress = entry.worker ? entry.worker->state() : RecordingExportState{};
    if (entry.worker) {
        entry.request.destination = entry.worker->destination;
        entry.worker->destinationLease.reset();
        entry.worker->deleteLater();
    }
    progress.phase = finalPhase(outcome);
    progress.actions = {};
    if (progress.phase == Phase::Succeeded)
        progress.percent = 100;
    if (!error.isEmpty())
        progress.error = error;
    if (completed)
        completed(
            entry.request,
            {progress, static_cast<qint64>(snow_shot::presentation::nextAutomationRevision())});
}

const RecordingExportCoordinator::Snapshot*
RecordingExportCoordinator::state(const QString& id) const {
    const auto entry = m_entries.constFind(id);
    return entry != m_entries.cend() ? &entry->snapshot : nullptr;
}

QStringList RecordingExportCoordinator::eligible(const QString& recordingId, Action action) const {
    QStringList ids;
    for (const auto& entry : m_entries)
        if (entry.request.recordingId == recordingId && entry.snapshot.actions.testFlag(action))
            ids.append(entry.request.id);
    return ids;
}

bool RecordingExportCoordinator::control(const QString& id, Action action) {
    const auto entry = m_entries.constFind(id);
    if (entry == m_entries.cend() || !entry->worker || !entry->snapshot.actions.testFlag(action))
        return false;
    return entry->worker->control(action);
}

void RecordingExportCoordinator::keepSources(const QString& recordingId) {
    for (const auto& id : m_entries.keys()) {
        const auto entry = m_entries.value(id);
        if (entry.request.recordingId == recordingId && entry.worker)
            entry.worker->setFailurePolicy(RecordingExportTask::FailurePolicy::KeepSource);
    }
}

RecordingExportCoordinator::Recoveries RecordingExportCoordinator::prepareForSessionEnd() {
    Recoveries records;
    for (auto& entry : m_entries) {
        if (entry.worker) {
            records.insert(entry.request.recordingId,
                           {entry.worker->state().sourcePath, entry.request.recoveryOutput, {}});
            entry.worker->prepareForSessionEnd();
        }
    }
    m_waiting.clear();
    m_running.clear();
    m_entries.clear();
    startRecording = {};
    changed = {};
    completed = {};
    setParent(nullptr);
    return records;
}

void RecordingExportCoordinator::watchWindow(QWidget* window) {
    using Manager = snow_shot::presentation::WindowShortcutManager;
    if (!m_shortcuts) {
        m_shortcuts = new Manager(this);
        Manager::Binding binding;
        binding.id = QStringLiteral("recording.render.start");
        binding.priority = Manager::StandardPriority::WindowCommand;
        binding.activate = [this](const auto&) { return startRecording && startRecording(); };
        const auto press = m_shortcuts->addBinding(this, binding);
        binding.id += QStringLiteral(".tap");
        binding.activationTrigger = Manager::Binding::ActivationTrigger::Tap;
        const auto tap = m_shortcuts->addBinding(this, std::move(binding));
        const auto reload = [this, press, tap] {
            snow_shot::shortcuts::ShortcutBindingList presses, taps;
            for (const auto& shortcut :
                 snow_shot::storage::ScreenRecordingShortcutSettings().shortcuts(
                     QStringLiteral("toggle_recording")))
                (shortcut.portableText == u"Shift" ? taps : presses).append(shortcut);
            static_cast<void>(m_shortcuts->setShortcuts(press, presses));
            static_cast<void>(m_shortcuts->setShortcuts(tap, taps));
        };
        reload();
        connect(&snow_shot::storage::ApplicationStorage::instance().configuration(),
                &snow_shot::storage::ConfigurationStore::valueChanged, m_shortcuts,
                [reload](const QString& key) {
                    if (key == u"screen_recording_shortcuts/toggle_recording")
                        reload();
                });
    }
    m_shortcuts->addScopeWindow(window);
}

void RecordingExportCoordinator::shutdown() {
    changed = {};
    completed = {};
    m_waiting.clear();
    m_running.clear();
    m_entries.clear();
    // Pending deleteLater jobs also own callbacks and native handles.
    const auto jobs = children();
    for (auto* job : jobs)
        delete job;
}
