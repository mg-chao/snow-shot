#include "recordingexportcoordinator.h"
#include "snow_shot/presentation/automationrevision.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/configurationstore.h"
#include "snow_shot/storage/settingsadapters.h"
#include <QWidget>
#include <utility>

void RecordingExportCoordinator::announce(const Submission& submission,
                                          RecordingExportTask* worker) {
    m_entries.insert(submission.id, {submission, nullptr, {}});
    if (worker)
        attach(submission.id, worker);
    refresh(submission.id);
}

void RecordingExportCoordinator::attach(const QString& id, RecordingExportTask* worker) {
    const auto entry = m_entries.find(id);
    Q_ASSERT(entry != m_entries.end());
    worker->setParent(this);
    entry->worker = worker;
    worker->windowOpened = [this](QWidget* window) { watchWindow(window); };
    worker->changed = [this, id] { refresh(id); };
    worker->finished = [this, id](auto outcome) { finish(id, outcome); };
}

void RecordingExportCoordinator::refresh(const QString& id) {
    const auto found = m_entries.find(id);
    if (found == m_entries.end())
        return;
    auto& entry = found.value();
    const auto request = entry.request;
    auto state =
        entry.worker
            ? entry.worker->state()
            : QJsonObject{{QStringLiteral("render_phase"), QStringLiteral("preparing_source")},
                          {QStringLiteral("available_actions"), QJsonArray{}},
                          {QStringLiteral("render_progress"), 0}};
    state.insert(QStringLiteral("task_id"), id);
    state.insert(QStringLiteral("recording_id"), request.recordingId);
    state.insert(QStringLiteral("destination"), request.destination);
    state.insert(QStringLiteral("format"), request.format);
    state.insert(QStringLiteral("action"),
                 request.copy ? QStringLiteral("copy") : QStringLiteral("save"));
    state.insert(QStringLiteral("error"), entry.worker ? entry.worker->error() : QString());
    state.insert(QStringLiteral("finalized"), false);
    state.insert(QStringLiteral("revision"), entry.snapshot.value(QStringLiteral("revision")));
    if (state == entry.snapshot)
        return;
    state.insert(QStringLiteral("revision"),
                 static_cast<qint64>(snow_shot::presentation::nextAutomationRevision()));
    entry.snapshot = state;
    if (changed)
        changed(request, state);
}

void RecordingExportCoordinator::finish(const QString& id, RecordingExportTask::Outcome outcome,
                                        const QString& error) {
    using Outcome = RecordingExportTask::Outcome;
    auto entry = m_entries.take(id);
    if (entry.request.recordingId.isEmpty())
        return;
    auto state = entry.snapshot;
    const bool success = outcome == Outcome::Succeeded || outcome == Outcome::UsedOriginal;
    if (entry.worker) {
        const auto final = entry.worker->state();
        for (auto it = final.begin(); it != final.end(); ++it)
            state.insert(it.key(), it.value());
        state.insert(QStringLiteral("error"), entry.worker->error());
        entry.request.destination = entry.worker->destination;
        entry.worker->destinationLease.reset();
        entry.worker->deleteLater();
    }
    if (!error.isEmpty())
        state.insert(QStringLiteral("error"), error);
    const auto phase = success                         ? QStringLiteral("succeeded")
                       : outcome == Outcome::Failed    ? QStringLiteral("failed")
                       : outcome == Outcome::Kept      ? QStringLiteral("kept")
                       : outcome == Outcome::Discarded ? QStringLiteral("discarded")
                                                       : QStringLiteral("canceled");
    state.insert(QStringLiteral("render_phase"), phase);
    state.insert(QStringLiteral("available_actions"), QJsonArray{});
    state.insert(QStringLiteral("path"), success ? entry.request.destination : QString());
    state.insert(QStringLiteral("finalized"), success);
    state.insert(QStringLiteral("source_retained"), outcome == Outcome::Kept);
    if (success)
        state.insert(QStringLiteral("render_progress"), 100);
    state.insert(QStringLiteral("revision"),
                 static_cast<qint64>(snow_shot::presentation::nextAutomationRevision()));
    if (completed)
        completed(entry.request, state);
}

QJsonObject RecordingExportCoordinator::state(const QString& id) const {
    const auto entry = m_entries.constFind(id);
    return entry != m_entries.cend() ? entry->snapshot : QJsonObject{};
}

QStringList RecordingExportCoordinator::eligible(const QString& recordingId,
                                                 const QString& action) const {
    QStringList ids;
    for (const auto& entry : m_entries)
        if (entry.request.recordingId == recordingId &&
            entry.snapshot.value(QStringLiteral("available_actions")).toArray().contains(action))
            ids.append(entry.request.id);
    return ids;
}

bool RecordingExportCoordinator::control(const QString& id, const QString& action) {
    auto* worker = m_entries.value(id).worker;
    if (!worker)
        return false;
    if (action == u"cancel_render")
        return worker->cancel();
    if (action == u"retry")
        return worker->retry();
    if (action == u"use_original_recording")
        return worker->useOriginalRecording();
    if (action == u"keep_source" || action == u"discard")
        return worker->release(action == u"discard");
    return false;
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
                           {entry.worker->sourcePath(), entry.request.recoveryOutput, {}});
            entry.worker->prepareForSessionEnd();
        }
    }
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
    m_entries.clear();
    // Pending deleteLater jobs also own callbacks and native handles.
    const auto jobs = children();
    for (auto* job : jobs)
        delete job;
}
