#include "snow_shot/app/mcp/mcpedition.h"
#include "snow_shot/app/mcp/mcpmediaservice.h"
#include "snow_shot/presentation/screenshotcontroller.h"
#include "snow_shot/presentation/screenrecordingcontroller.h"
#include "snow_shot/presentation/screenrecordingfolder.h"
#include "snow_shot/presentation/screenshotpinnedwindow.h"
#include "snow_shot/presentation/pinnedwindowgroupmanager.h"
#include "snow_shot/presentation/screenshotclipboardcontent.h"
#include "snow_shot/presentation/screenshotclipboardservice.h"
#include "snow_shot/presentation/screenshotexportartifact.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/pinnedwindowrepository.h"
#include "mcppinnedstate_p.h"
#include "mcppinnedworkflowowners_p.h"
#include "mcpreplayregistry_p.h"
#include <QApplication>
#include <QClipboard>
#include <QCryptographicHash>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QDir>
#include "snow_shot/presentation/automationrevision.h"
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMimeData>
#include <QPointer>
#include <QScreen>
#include <QSet>
#include <QTimer>
#include <QUuid>
#include <QUrl>
#include <algorithm>
#include <cmath>

namespace snow_shot::app::mcp {
namespace {
const QStringList methods{
    QStringLiteral("snow_shot_recording_state"),   QStringLiteral("snow_shot_recording_start"),
    QStringLiteral("snow_shot_recording_control"), QStringLiteral("snow_shot_pinned_list"),
    QStringLiteral("snow_shot_pinned_get"),        QStringLiteral("snow_shot_pinned_create"),
    QStringLiteral("snow_shot_pinned_replace"),    QStringLiteral("snow_shot_pinned_update"),
    QStringLiteral("snow_shot_pinned_action"),     QStringLiteral("snow_shot_pinned_export"),
    QStringLiteral("snow_shot_pinned_edit"),       QStringLiteral("snow_shot_group_list"),
    QStringLiteral("snow_shot_group_update")};
QString uuid() {
    return QUuid::createUuid().toString(QUuid::WithoutBraces);
}
bool parseRect(const QJsonValue& value, QRect* rect) {
    const auto a = value.toArray();
    if (a.size() != 4)
        return false;
    for (int i = 0; i < 4; ++i) {
        const double n = a[i].toDouble(1e12);
        if (!a[i].isDouble() || !std::isfinite(n) || std::floor(n) != n ||
            n < (i < 2 ? -1000000 : 1) || n > (i < 2 ? 1000000 : 32768))
            return false;
    }
    *rect = QRect(a[0].toInt(), a[1].toInt(), a[2].toInt(), a[3].toInt());
    return true;
}
} // namespace

class McpMediaService::Impl {
  public:
    Impl(McpMediaService& owner, ScreenshotController& controller,
         presentation::PinnedWindowGroupManager& groups)
        : q(owner), controller(controller), groups(groups),
          requests(owner, {8 * 1024 * 1024, false, 0}) {
        exportExpiry.setInterval(30000);
        QObject::connect(&exportExpiry, &QTimer::timeout, &owner, [this] { pruneExportTasks(); });
    }
    McpMediaService& q;
    ScreenshotController& controller;
    presentation::PinnedWindowGroupManager& groups;
    QPointer<ScreenRecordingController> recording;
    QString recordingId;
    quint64 recordingOwner = 0;
    bool stopped = false;
    ArtifactWriter artifactWriter;
    FileArtifactWriter fileArtifactWriter;
    struct ExportTask {
        quint64 owner = 0;
        QJsonObject state;
        qint64 expires = 0;
    };
    QHash<QString, ExportTask> exportTasks;
    QTimer exportExpiry;
    struct Version {
        QByteArray fingerprint;
        quint64 revision = 0;
    };
    QHash<QString, Version> versions;
    quint64 nextRevision = 0;
    struct Pending {
        quint64 owner = 0;
        ScreenshotExportJobHandle job;
        QString pinId;
    };
    QHash<QString, Pending> pending;
    McpPinnedWorkflowOwners recognitionOwners;
    QHash<quint64, QList<std::shared_ptr<ScreenshotExportArtifact>>> exports;
    QHash<quint64, std::shared_ptr<ScreenshotClipboardCommitScope>> clipboardScopes;
    QHash<QString, std::function<void()>> cancellations;
    McpReplayRegistry requests;

    void releaseExport(quint64 owner, const std::shared_ptr<ScreenshotExportArtifact>& artifact) {
        auto found = exports.find(owner);
        if (found == exports.end())
            return;
        found->removeAll(artifact);
        if (found->isEmpty())
            exports.erase(found);
    }

    QList<std::function<void()>> retire(std::optional<quint64> owner) {
        // Detach all owned work before invoking cancellation or controller callbacks.
        QList<std::function<void()>> cleanup;
        const QPointer<McpMediaService> guard(&q);
        const QPointer<ScreenshotController> capture(&controller);
        const auto prefix = owner ? QString::number(*owner) + u':' : QString();
        for (auto it = cancellations.begin(); it != cancellations.end();) {
            if (owner && !it.key().startsWith(prefix)) {
                ++it;
                continue;
            }
            cleanup.append([guard, cancel = std::move(*it)] {
                if (guard)
                    cancel();
            });
            it = cancellations.erase(it);
        }
        for (auto it = pending.begin(); it != pending.end();) {
            if (owner && it->owner != *owner) {
                ++it;
                continue;
            }
            cleanup.append([capture, task = std::move(*it)] {
                task.job.cancel();
                if (capture && !task.pinId.isEmpty())
                    capture->destroyPinnedRecords({task.pinId});
            });
            it = pending.erase(it);
        }
        for (const auto& window :
             owner ? recognitionOwners.take(*owner) : recognitionOwners.takeAll())
            cleanup.append([window] {
                if (window)
                    window->cancelAutomationRecognition();
            });
        for (auto it = exports.begin(); it != exports.end();) {
            if (owner && it.key() != *owner) {
                ++it;
                continue;
            }
            for (const auto& artifact : *it)
                cleanup.append([artifact] { artifact->cancel(); });
            it = exports.erase(it);
        }
        for (auto it = clipboardScopes.begin(); it != clipboardScopes.end();) {
            if (owner && it.key() != *owner) {
                ++it;
                continue;
            }
            cleanup.append([scope = std::move(*it)] { scope->cancelAll(); });
            it = clipboardScopes.erase(it);
        }
        QSet<QString> recordings;
        if ((!owner || recordingOwner == *owner) && recordingOwner) {
            recordings.insert(recordingId);
            recordingOwner = 0;
        }
        for (auto it = exportTasks.begin(); it != exportTasks.end();) {
            if (!owner || it->owner == *owner) {
                recordings.insert(it->state.value(QStringLiteral("recording_id")).toString());
                it = exportTasks.erase(it);
            } else
                ++it;
        }
        for (const auto& id : recordings)
            cleanup.append([recorder = recording, id] {
                if (recorder)
                    recorder->detachAutomation(id);
            });
        return cleanup;
    }

    ScreenshotClipboardCommitScope& clipboardScope(quint64 connection) {
        auto& scope = clipboardScopes[connection];
        if (!scope) {
            scope = std::make_shared<ScreenshotClipboardCommitScope>();
        }
        return *scope;
    }

    quint64 observe(const QString& key, QJsonObject state) {
        state.remove(QStringLiteral("duration_ms"));
        const auto fingerprint = QCryptographicHash::hash(
            QJsonDocument(state).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256);
        if (!versions.contains(key) && versions.size() >= 512)
            versions.erase(versions.begin());
        auto& v = versions[key];
        if (v.revision == 0 || v.fingerprint != fingerprint) {
            v.fingerprint = fingerprint;
            v.revision = ++nextRevision;
        }
        return v.revision;
    }
    QJsonObject versioned(const QString& key, QJsonObject state) {
        QJsonObject identity{{QStringLiteral("revision"), state.value(QStringLiteral("revision"))},
                             {QStringLiteral("repository_revision"),
                              state.value(QStringLiteral("repository_revision"))},
                             {QStringLiteral("artifact_revision"),
                              state.value(QStringLiteral("artifact_revision"))}};
        state.insert(QStringLiteral("revision"), static_cast<qint64>(observe(key, identity)));
        return state;
    }
    void ensureRecording() {
        if (recording)
            return;
        recording = controller.automationRecordingController();
        if (recording)
            QObject::connect(recording, &ScreenRecordingController::exportTaskChanged, &q,
                             [this](const auto& state) { observeExportTask(state); });
    }

    void pruneExportTasks() {
        const auto now = QDateTime::currentMSecsSinceEpoch();
        exportTasks.removeIf([now](const auto& entry) {
            return entry.value().expires && entry.value().expires <= now;
        });
        if (std::none_of(exportTasks.cbegin(), exportTasks.cend(),
                         [](const auto& task) { return task.expires != 0; }))
            exportExpiry.stop();
    }

    void observeExportTask(const QJsonObject& state) {
        const auto id = state.value(QStringLiteral("task_id")).toString();
        auto found = exportTasks.find(id);
        if (stopped || (found == exportTasks.end() &&
                        (!recordingOwner ||
                         state.value(QStringLiteral("recording_id")).toString() != recordingId)))
            return;
        if (found == exportTasks.end())
            found = exportTasks.insert(id, {recordingOwner, {}, 0});
        found->state = state;
        const auto phase = state.value(QStringLiteral("render_phase")).toString();
        if (phase != u"succeeded" && phase != u"failed" && phase != u"kept" &&
            phase != u"discarded" && phase != u"canceled")
            return;
        found->expires = QDateTime::currentMSecsSinceEpoch() + 15 * 60 * 1000;
        if (!exportExpiry.isActive())
            exportExpiry.start();
        if (!state.value(QStringLiteral("finalized")).toBool())
            return;
        found->state.insert(QStringLiteral("artifact_status"), fileArtifactWriter
                                                                   ? QStringLiteral("pending")
                                                                   : QStringLiteral("unavailable"));
        if (!fileArtifactWriter) {
            found->state.insert(QStringLiteral("artifact_error"), QStringLiteral("unavailable"));
            return;
        }
        const auto format = state.value(QStringLiteral("format")).toString();
        const auto mime = format == u"mp4"   ? QStringLiteral("video/mp4")
                          : format == u"m4a" ? QStringLiteral("audio/mp4")
                                             : QStringLiteral("image/") + format;
        const QPointer<McpMediaService> guard(&q);
        // The snapshot can still be reading the published path on volumes without
        // hard links. Keep conflicting in-app Saves in their destination picker.
        const auto path = state.value(QStringLiteral("path")).toString();
        const auto readLease = presentation::recording::reserveRecordingPath(path, true);
        fileArtifactWriter(
            found->owner, path, mime,
            [guard, id, readLease](QJsonObject descriptor, QString error) {
                if (!guard || guard->m_impl->stopped)
                    return;
                auto& tasks = guard->m_impl->exportTasks;
                auto task = tasks.find(id);
                if (task == tasks.end())
                    return;
                auto& result = task->state;
                result.insert(QStringLiteral("revision"),
                              static_cast<qint64>(presentation::nextAutomationRevision()));
                if (descriptor.isEmpty()) {
                    result.insert(QStringLiteral("artifact_status"), QStringLiteral("unavailable"));
                    result.insert(QStringLiteral("artifact_error"), std::move(error));
                } else {
                    result.insert(QStringLiteral("artifact_status"), QStringLiteral("ready"));
                    result.insert(QStringLiteral("artifact"), std::move(descriptor));
                }
            });
    }

    QJsonObject taskState(quint64 owner, const QString& id) {
        pruneExportTasks();
        const auto it = exportTasks.constFind(id);
        return it != exportTasks.cend() && it->owner == owner ? it->state : QJsonObject{};
    }

    QJsonObject recordingState(quint64 client) {
        ensureRecording();
        pruneExportTasks();
        QJsonObject state = recording
                                ? recording->automationState()
                                : QJsonObject{{QStringLiteral("state"), QStringLiteral("idle")},
                                              {QStringLiteral("open"), false}};
        const auto active = state.value(QStringLiteral("recording_id")).toString();
        if (!state.value(QStringLiteral("automated")).toBool() ||
            (!active.isEmpty() && active != recordingId))
            recordingOwner = 0;
        if (!active.isEmpty())
            recordingId = active;
        else if (state.value(QStringLiteral("open")).toBool() && recordingId.isEmpty())
            recordingId = uuid();
        state.insert(QStringLiteral("recording_id"), recordingId);
        QJsonArray list;
        for (const auto& task : std::as_const(exportTasks)) {
            if (task.owner != client)
                continue;
            const auto& value = task.state;
            list.append(QJsonObject{
                {QStringLiteral("task_id"), value.value(QStringLiteral("task_id"))},
                {QStringLiteral("recording_id"), value.value(QStringLiteral("recording_id"))},
                {QStringLiteral("render_phase"), value.value(QStringLiteral("render_phase"))}});
            if (value.value(QStringLiteral("task_id")) == state.value(QStringLiteral("task_id"))) {
                for (const auto& field :
                     {QStringLiteral("artifact_status"), QStringLiteral("artifact"),
                      QStringLiteral("artifact_error")})
                    if (value.contains(field))
                        state.insert(field, value.value(field));
                state.insert(QStringLiteral("artifact_revision"),
                             value.value(QStringLiteral("revision")));
            }
        }
        const auto currentTaskId = state.value(QStringLiteral("task_id")).toString();
        const auto currentTask = exportTasks.constFind(currentTaskId);
        if (currentTask == exportTasks.cend() || currentTask->owner != client) {
            state.remove(QStringLiteral("task_id"));
            if (!currentTaskId.isEmpty()) {
                for (const auto& field :
                     {QStringLiteral("path"), QStringLiteral("source_path"),
                      QStringLiteral("source_retained"), QStringLiteral("render_phase"),
                      QStringLiteral("render_progress"), QStringLiteral("render_duration_ms"),
                      QStringLiteral("error")})
                    state.remove(field);
            }
        }
        if (state.value(QStringLiteral("automated")).toBool() && recordingOwner != client) {
            auto options = state.value(QStringLiteral("options")).toObject();
            options.remove(QStringLiteral("path"));
            state.insert(QStringLiteral("options"), options);
        }
        state.insert(QStringLiteral("export_tasks"), list);
        return versioned(QStringLiteral("recording/%1").arg(client), state);
    }
    QJsonObject groupState() {
        QJsonArray list;
        for (const auto& group : groups.groups()) {
            const auto counts = groups.windowCounts(group.id);
            list.append(QJsonObject{{QStringLiteral("id"), group.id},
                                    {QStringLiteral("name"), group.name},
                                    {QStringLiteral("built_in"), group.builtIn},
                                    {QStringLiteral("count"), counts.total},
                                    {QStringLiteral("open_count"), counts.nonIgnored}});
        }
        return versioned(
            QStringLiteral("groups"),
            {{QStringLiteral("revision"), static_cast<qint64>(groups.automationRevision())},
             {QStringLiteral("repository_revision"),
              static_cast<qint64>(
                  storage::ApplicationStorage::instance().pinnedWindows().revision())},
             {QStringLiteral("groups"), list},
             {QStringLiteral("active_group_id"), groups.activeGroupId()}});
    }
    QJsonObject pinState(const QString& id) {
        auto state =
            pinnedWindowState(storage::ApplicationStorage::instance().pinnedWindows(), groups, id);
        return state.isEmpty() ? state : versioned(QStringLiteral("pin:") + id, state);
    }
    using Reply = std::function<void(QJsonObject, QString)>;
    void decode(const ScreenshotMcpRequest& r, Reply reply) {
        if (pending.size() >= 8) {
            reply({}, QStringLiteral("queue_full"));
            return;
        }
        const auto source = r.params.value(QStringLiteral("source")).toObject();
        const auto kind = source.value(QStringLiteral("kind")).toString();
        if (!QStringList{QStringLiteral("file"), QStringLiteral("clipboard"),
                         QStringLiteral("text"), QStringLiteral("html")}
                 .contains(kind)) {
            reply({}, QStringLiteral("invalid_parameters"));
            return;
        }
        const auto path = source.value(QStringLiteral("path")).toString();
        if (kind == QStringLiteral("file") &&
            (!QFileInfo(path).isAbsolute() || !QFileInfo(path).isFile())) {
            reply({}, QStringLiteral("invalid_path"));
            return;
        }
        const qreal dpr = QGuiApplication::primaryScreen()
                              ? QGuiApplication::primaryScreen()->devicePixelRatio()
                              : 1;
        std::optional<ScreenshotClipboardContentSnapshot> snapshot;
        if (kind == QStringLiteral("clipboard"))
            snapshot = ScreenshotClipboardContentReader::snapshot(QApplication::clipboard(), dpr);
        else if (kind == QStringLiteral("text") || kind == QStringLiteral("html")) {
            QMimeData mime;
            if (kind == QStringLiteral("html"))
                mime.setHtml(source.value(QStringLiteral("html")).toString());
            mime.setText(source.value(QStringLiteral("text")).toString());
            snapshot = ScreenshotClipboardContentReader::snapshotMimeData(&mime, dpr, Qt::white);
        }
        if (kind != QStringLiteral("file") && !snapshot) {
            reply({}, QStringLiteral("empty_source"));
            return;
        }
        const auto textStyle = ScreenshotClipboardContentReader::capturePinnedTextStyle();
        const auto colorSwatchStyle = capturePinnedColorSwatchStyle();
        if (snapshot) {
            snapshot->textStyle = textStyle;
            snapshot->colorSwatchStyle = colorSwatchStyle;
        }
        auto content = std::make_shared<std::optional<ScreenshotClipboardContent>>();
        const QString token = uuid();
        const auto id = r.params.value(QStringLiteral("id")).toString();
        const bool replace = r.method == QStringLiteral("snow_shot_pinned_replace");
        const QPointer<ScreenshotPinnedWindow> replacementWindow =
            replace ? groups.liveWindow(id) : nullptr;
        if (replace && !replacementWindow) {
            reply({}, QStringLiteral("window_closed"));
            return;
        }
        if (replacementWindow && replacementWindow->animationTransformPending()) {
            reply(pinState(id), QStringLiteral("busy"));
            return;
        }
        const QTransform replacementTransform =
            replacementWindow ? replacementWindow->contentReplacementTransform() : QTransform();
        const auto group = r.params.value(QStringLiteral("group_id")).toString();
        if (!group.isEmpty() && !groups.contains(group)) {
            reply({}, QStringLiteral("group_not_found"));
            return;
        }
        const QPointer<McpMediaService> guard(&q);
        auto job = ScreenshotExportCoordinator::shared().submit(
            &q, ScreenshotExportCoordinator::Priority::Foreground,
            [snapshot = std::move(snapshot), path, kind, content, dpr, replace,
             replacementTransform, textStyle,
             colorSwatchStyle](const ScreenshotExportCancellation& cancel) mutable {
                if (kind == QStringLiteral("file")) {
                    const auto files = ScreenshotClipboardContentReader::snapshotLocalFiles({path});
                    if (files.size() != 1)
                        return ScreenshotExportTaskResult::failure(
                            ScreenshotExportFailureStage::Source,
                            QStringLiteral("unsupported_source"));
                    ScreenshotClipboardContentSnapshot file;
                    file.localImage = files.front();
                    file.textStyle = textStyle;
                    file.colorSwatchStyle = colorSwatchStyle;
                    file.devicePixelRatio = dpr;
                    snapshot = std::move(file);
                }
                *content = ScreenshotClipboardContentReader::decode(
                    std::move(*snapshot), [&cancel] { return cancel.isCancellationRequested(); });
                if (!*content)
                    return ScreenshotExportTaskResult::failure(ScreenshotExportFailureStage::Source,
                                                               QStringLiteral("decode_failed"));
                if (replace && !ScreenshotClipboardContentReader::prepareAnimationDisplay(
                                   **content, replacementTransform,
                                   [&cancel] { return cancel.isCancellationRequested(); }))
                    return ScreenshotExportTaskResult::failure(ScreenshotExportFailureStage::Source,
                                                               QStringLiteral("decode_failed"));
                return ScreenshotExportTaskResult{};
            },
            [this, guard, content, token, id, replace, replacementWindow, replacementTransform,
             group, expected = r.expectedRevision,
             reply](const ScreenshotExportTaskResult& result) {
                if (!guard || !pending.contains(token))
                    return;
                if (!result.succeeded() || !*content) {
                    pending.remove(token);
                    reply({}, result.error);
                    return;
                }
                if (replace) {
                    pending.remove(token);
                    const auto state = pinState(id);
                    if (!expected ||
                        static_cast<quint64>(state.value(QStringLiteral("revision")).toInteger()) !=
                            *expected) {
                        reply(state, QStringLiteral("stale_revision"));
                        return;
                    }
                    auto* window = groups.liveWindow(id);
                    if (!window || window != replacementWindow) {
                        reply(state, QStringLiteral("window_closed"));
                        return;
                    }
                    if (window->animationTransformPending() ||
                        window->contentReplacementTransform() != replacementTransform) {
                        reply(state, QStringLiteral("stale_revision"));
                        return;
                    }
                    if (!window->automationReplaceContent(std::move(**content)))
                        reply({}, QStringLiteral("replacement_failed"));
                    else
                        reply(pinState(id), {});
                    return;
                }
                QSet<QString> before;
                for (auto* window : groups.liveWindows())
                    before.insert(window->persistenceId());
                const auto created = std::make_shared<QString>();
                if (!controller.mcpPinContent(
                        std::move(**content), [this, guard, created, group, reply, token](bool ok) {
                            if (!guard)
                                return;
                            QTimer::singleShot(0, &q, [this, created, group, reply, ok, token] {
                                if (!pending.contains(token))
                                    return;
                                pending.remove(token);
                                if (!ok || created->isEmpty()) {
                                    reply({}, QStringLiteral("pin_failed"));
                                    return;
                                }
                                if (!group.isEmpty()) {
                                    if (auto* window = groups.liveWindow(*created))
                                        static_cast<void>(groups.moveWindow(window, group));
                                }
                                reply(pinState(*created), {});
                            });
                        })) {
                    pending.remove(token);
                    reply({}, QStringLiteral("pin_failed"));
                    return;
                }
                for (auto* window : groups.liveWindows())
                    if (!before.contains(window->persistenceId())) {
                        *created = window->persistenceId();
                        pending[token].pinId = *created;
                        break;
                    }
            });
        if (!job.isValid()) {
            reply({}, QStringLiteral("queue_full"));
            return;
        }
        pending.insert(token, {r.connectionId, std::move(job), {}});
        cancellations.insert(QString::number(r.connectionId) + u':' + r.requestId,
                             [this, guard, token, reply] {
                                 if (!guard || !pending.contains(token))
                                     return;
                                 const auto task = pending.take(token);
                                 task.job.cancel();
                                 if (!task.pinId.isEmpty())
                                     controller.destroyPinnedRecords({task.pinId});
                                 reply({}, QStringLiteral("cancelled"));
                             });
    }
};

McpMediaService::McpMediaService(ScreenshotController& controller,
                                 presentation::PinnedWindowGroupManager& groups, QObject* parent)
    : QObject(parent), m_impl(std::make_unique<Impl>(*this, controller, groups)) {}
McpMediaService::~McpMediaService() {
    shutdown();
}
bool McpMediaService::handles(const QString& method) const {
    return methods.contains(method);
}

void McpMediaService::setArtifactWriter(ArtifactWriter writer) {
    m_impl->artifactWriter = std::move(writer);
}
void McpMediaService::setFileArtifactWriter(FileArtifactWriter writer) {
    m_impl->fileArtifactWriter = std::move(writer);
}

void McpMediaService::request(const ScreenshotMcpRequest& r,
                              ScreenshotMcpServer::Completion completion) {
    auto& s = *m_impl;
    auto operation = s.requests.begin(r, std::move(completion));
    if (!operation)
        return;
    const auto currentRequest = operation.current;
    const QPointer<McpMediaService> guard(this);
    const auto finished = std::make_shared<bool>(false);
    const auto reply = [guard, r, finished, operation = std::move(operation)](QJsonObject value,
                                                                              QString error) {
        if (!operation.current() || *finished)
            return;
        *finished = true;
        guard->m_impl->cancellations.remove(QString::number(r.connectionId) + u':' + r.requestId);
        ScreenshotMcpResponse response;
        response.requestId = r.requestId;
        response.ok = error.isEmpty();
        response.result = std::move(value);
        response.errorCode = std::move(error);
        response.errorMessage = response.errorCode;
        if (response.result.contains(QStringLiteral("revision")))
            response.revision =
                static_cast<quint64>(response.result.value(QStringLiteral("revision")).toInteger());
        auto serialized = QJsonDocument(response.result).toJson(QJsonDocument::Compact);
        if (serialized.size() > 1024 * 1024) {
            const auto writer = guard->m_impl->artifactWriter;
            const auto artifact = writer ? writer(r.connectionId, std::move(serialized),
                                                  QStringLiteral("application/json"))
                                         : QJsonObject{};
            if (!guard)
                return;
            response.result = {{QStringLiteral("artifact"), artifact}};
            if (response.revision)
                response.result.insert(QStringLiteral("revision"),
                                       static_cast<qint64>(*response.revision));
            if (artifact.isEmpty()) {
                response.ok = false;
                response.errorCode = QStringLiteral("resource_limit");
            }
        }
        operation.complete(std::move(response));
    };
    if (!editionRequestEnabled(r.method, r.params)) {
        reply({}, QStringLiteral("unsupported"));
        return;
    }
    if (s.stopped) {
        reply({}, QStringLiteral("unavailable"));
        return;
    }
    const auto current = [expected = r.expectedRevision, reply](const QJsonObject& state) {
        if (!expected) {
            reply(state, QStringLiteral("revision_required"));
            return false;
        }
        if (*expected !=
            static_cast<quint64>(state.value(QStringLiteral("revision")).toInteger())) {
            reply(state, QStringLiteral("stale_revision"));
            return false;
        }
        return true;
    };
    const auto& p = r.params;
    if (r.method == QStringLiteral("snow_shot_recording_state")) {
        if (p.contains(QStringLiteral("task_id"))) {
            const auto task =
                s.taskState(r.connectionId, p.value(QStringLiteral("task_id")).toString());
            reply(task, task.isEmpty() ? QStringLiteral("task_not_found") : QString());
        } else
            reply(s.recordingState(r.connectionId), {});
        return;
    }
    if (r.method == QStringLiteral("snow_shot_recording_start")) {
        QRect region;
        if (p.contains(QStringLiteral("region")) &&
            !parseRect(p.value(QStringLiteral("region")), &region)) {
            reply({}, QStringLiteral("invalid_region"));
            return;
        }
        s.ensureRecording();
        QString error;
        if (!s.recording || !s.recording->startAutomation(
                                region, p.value(QStringLiteral("options")).toObject(), &error)) {
            reply(s.recordingState(r.connectionId),
                  error.isEmpty() ? QStringLiteral("unavailable") : error);
            return;
        }
        s.recordingId =
            s.recording->automationState().value(QStringLiteral("recording_id")).toString();
        s.recordingOwner = r.connectionId;
        reply(s.recordingState(r.connectionId), {});
        return;
    }
    if (r.method == QStringLiteral("snow_shot_recording_control")) {
        if (p.contains(QStringLiteral("task_id"))) {
            const auto id = p.value(QStringLiteral("task_id")).toString();
            const auto task = s.taskState(r.connectionId, id);
            if (task.isEmpty() || task.value(QStringLiteral("recording_id")) !=
                                      p.value(QStringLiteral("recording_id"))) {
                reply({}, QStringLiteral("task_not_found"));
                return;
            }
            if (!current(task))
                return;
            const bool ok = s.recording && s.recording->controlExportTask(
                                               id, p.value(QStringLiteral("action")).toString());
            reply(s.taskState(r.connectionId, id),
                  ok ? QString() : QStringLiteral("invalid_state"));
            return;
        }
        const auto state = s.recordingState(r.connectionId);
        if (!s.recording || p.value(QStringLiteral("recording_id")).toString() != s.recordingId) {
            reply({}, QStringLiteral("recording_not_found"));
            return;
        }
        if (s.recordingOwner && s.recordingOwner != r.connectionId) {
            reply({}, QStringLiteral("not_owner"));
            return;
        }
        const auto action = p.value(QStringLiteral("action")).toString();
        if ((action == u"cancel_render" || action == u"retry" || action == u"keep_source" ||
             action == u"use_original_recording" || action == u"discard") &&
            s.recordingOwner != r.connectionId) {
            reply({}, QStringLiteral("not_owner"));
            return;
        }
        if (!current(state))
            return;
        QString error;
        const bool ok =
            s.recording->controlAutomation(p.value(QStringLiteral("action")).toString(),
                                           p.value(QStringLiteral("payload")).toObject(), &error);
        reply(s.recordingState(r.connectionId), ok ? QString() : error);
        return;
    }
    if (r.method == QStringLiteral("snow_shot_group_list")) {
        reply(s.groupState(), {});
        return;
    }
    if (r.method == QStringLiteral("snow_shot_group_update")) {
        if (!current(s.groupState()))
            return;
        const auto action = p.value(QStringLiteral("action")).toString();
        const auto id = p.value(QStringLiteral("group_id")).toString();
        bool ok = false;
        QString created;
        if (action == QStringLiteral("create")) {
            const auto group = s.groups.createGroup(p.value(QStringLiteral("name")).toString());
            ok = group.has_value();
            if (group)
                created = *group;
        } else if (action == QStringLiteral("activate"))
            ok = s.groups.setActiveGroup(id);
        else if (action == QStringLiteral("move")) {
            const auto pin = p.value(QStringLiteral("id")).toString();
            if (auto* window = s.groups.liveWindow(pin))
                ok = s.groups.moveWindow(window, id);
            else
                ok = storage::ApplicationStorage::instance()
                         .pinnedWindows()
                         .setRecordGroup(pin, id)
                         .success;
        } else if (action == QStringLiteral("delete"))
            ok = s.groups.deleteSpecifiedGroup(id);
        else if (action == QStringLiteral("delete_empty"))
            ok = s.groups.deleteEmptyGroups();
        auto state = s.groupState();
        if (!created.isEmpty())
            state.insert(QStringLiteral("created_id"), created);
        reply(state, ok ? QString() : QStringLiteral("action_unavailable"));
        return;
    }
    if (r.method == QStringLiteral("snow_shot_pinned_list")) {
        const int offset = p.value(QStringLiteral("offset")).toInt(0);
        const int limit = p.value(QStringLiteral("limit")).toInt(50);
        if (offset < 0 || limit < 1 || limit > 200) {
            reply({}, QStringLiteral("invalid_parameters"));
            return;
        }
        const auto list =
            pinnedWindowList(storage::ApplicationStorage::instance().pinnedWindows(), s.groups);
        const auto revision = s.observe(
            QStringLiteral("pins"),
            {{QStringLiteral("revision"), static_cast<qint64>(s.groups.automationRevision())},
             {QStringLiteral("repository_revision"),
              static_cast<qint64>(
                  storage::ApplicationStorage::instance().pinnedWindows().revision())}});
        QJsonArray page;
        for (qsizetype index = offset; index < list.size() && page.size() < limit; ++index)
            page.append(list[index]);
        reply({{QStringLiteral("windows"), page},
               {QStringLiteral("total"), static_cast<qint64>(list.size())},
               {QStringLiteral("revision"), static_cast<qint64>(revision)},
               {QStringLiteral("next_offset"),
                offset + page.size() < list.size()
                    ? QJsonValue(static_cast<qint64>(offset + page.size()))
                    : QJsonValue{}}},
              {});
        return;
    }
    if (r.method == QStringLiteral("snow_shot_pinned_create")) {
        s.decode(r, reply);
        return;
    }
    const auto id = p.value(QStringLiteral("id")).toString();
    auto state = s.pinState(id);
    const auto action = p.value(QStringLiteral("action")).toString();
    if (r.method == QStringLiteral("snow_shot_pinned_action") &&
        action == QStringLiteral("restore_last")) {
        if (!current(s.groupState()))
            return;
        s.controller.restoreLastClosedPinnedWindow();
        reply({{QStringLiteral("accepted"), true}}, {});
        return;
    }
    if (state.isEmpty()) {
        reply({}, QStringLiteral("pinned_not_found"));
        return;
    }
    if (r.method == QStringLiteral("snow_shot_pinned_get")) {
        reply(state, {});
        return;
    }
    if (!current(state))
        return;
    if (r.method == QStringLiteral("snow_shot_pinned_action") &&
        (action == QStringLiteral("show") || action == QStringLiteral("destroy"))) {
        if (action == QStringLiteral("show"))
            s.controller.showPinnedRecord(id);
        else
            s.controller.destroyPinnedRecords({id});
        reply({{QStringLiteral("accepted"), true}, {QStringLiteral("id"), id}}, {});
        return;
    }
    auto* window = s.groups.liveWindow(id);
    if (!window) {
        reply(state, QStringLiteral("window_closed"));
        return;
    }
    if (r.method == QStringLiteral("snow_shot_pinned_replace")) {
        s.decode(r, reply);
        return;
    }
    if (r.method == QStringLiteral("snow_shot_pinned_update")) {
        const auto properties = p.value(QStringLiteral("properties")).toObject();
        const QString key = QString::number(r.connectionId) + u':' + r.requestId;
        s.cancellations.insert(key, [reply] { reply({}, QStringLiteral("cancelled")); });
        const auto finishUpdate = [guard, window = QPointer(window), currentRequest, current, reply,
                                   id, properties](QImage frame, QString error) {
            if (!guard || !currentRequest())
                return;
            auto& service = *guard->m_impl;
            const auto state = service.pinState(id);
            if (!window || service.groups.liveWindow(id) != window) {
                reply(state, QStringLiteral("window_closed"));
                return;
            }
            if (!current(state))
                return;
            if (error.isEmpty())
                static_cast<void>(window->automationUpdate(properties, &error, frame));
            if (guard && currentRequest())
                reply(guard->m_impl->pinState(id), error);
        };
        window->prepareAutomationUpdate(properties, finishUpdate);
        return;
    }
    if (r.method == QStringLiteral("snow_shot_pinned_action")) {
        const bool ok = window->automationAction(action);
        reply({{QStringLiteral("accepted"), ok}, {QStringLiteral("id"), id}},
              ok ? QString() : QStringLiteral("invalid_parameters"));
        return;
    }
    if (r.method == QStringLiteral("snow_shot_pinned_edit")) {
        const bool startsJob = action == QStringLiteral("recognize") ||
                               action == QStringLiteral("translate") ||
                               action == QStringLiteral("auto_filter");
        if (startsJob && (state.value(QStringLiteral("recognition"))
                              .toObject()
                              .value(QStringLiteral("busy"))
                              .toBool() ||
                          state.value(QStringLiteral("auto_filter"))
                              .toObject()
                              .value(QStringLiteral("busy"))
                              .toBool())) {
            reply(state, QStringLiteral("busy"));
            return;
        }
        QString error;
        auto result =
            window->automationEdit(action, p.value(QStringLiteral("payload")).toObject(), &error);
        if (error.isEmpty() && startsJob) {
            s.recognitionOwners.track(r.connectionId, window);
        }
        auto updatedState = s.pinState(id);
        updatedState.insert(QStringLiteral("result"), result);
        reply(updatedState, error);
        return;
    }
    if (r.method == QStringLiteral("snow_shot_pinned_export")) {
        if (s.cancellations.size() >= 8) {
            reply({}, QStringLiteral("queue_full"));
            return;
        }
        const auto output = p.value(QStringLiteral("output")).toString();
        if (output != QStringLiteral("copy") && output != QStringLiteral("save")) {
            reply({}, QStringLiteral("invalid_parameters"));
            return;
        }
        const bool original = p.value(QStringLiteral("original")).toBool();
        const auto publication =
            output == QStringLiteral("copy")
                ? ScreenshotClipboardService::reservePublication(QApplication::clipboard())
                : 0;
        if (publication) {
            const QPointer<QObject> request(new QObject(this));
            const QString key = QString::number(r.connectionId) + u':' + r.requestId;
            const auto finishCopy = [request, reply](bool published) {
                if (request)
                    request->deleteLater();
                reply({{QStringLiteral("copied"), published}},
                      published ? QString{} : QStringLiteral("clipboard_failed"));
            };
            s.cancellations.insert(key, [request, publication, reply] {
                ScreenshotClipboardService::cancelPublication(publication);
                if (request)
                    request->deleteLater();
                reply({}, QStringLiteral("cancelled"));
            });
            const auto publish = [guard, request, currentRequest, finishCopy, publication,
                                  connection = r.connectionId](auto mime) {
                if (!request || !currentRequest())
                    return;
                if (!mime || !ScreenshotClipboardService::publicationCurrent(publication)) {
                    finishCopy(false);
                    return;
                }
                auto handle =
                    guard->m_impl->clipboardScope(connection)
                        .commitMimeData(
                            QApplication::clipboard(), request, mime.release(),
                            [finishCopy](const auto& result) { finishCopy(result.published()); },
                            publication);
                if (!handle.isValid())
                    finishCopy(false);
            };
            if (window->prepareAutomationClipboard(original, publication, request, publish))
                return;
            delete request.data();
            if (!currentRequest())
                return;
            s.cancellations.remove(key);
        }
#if SNOW_SHOT_ENABLE_IMAGE_CONVERSION || SNOW_SHOT_ENABLE_LATEX_RECOGNITION ||                     \
    SNOW_SHOT_ENABLE_QR_RECOGNITION || SNOW_SHOT_ENABLE_TABLE_RECOGNITION
        else if (!original) {
            const QPointer<ScreenshotPinnedWindow> snapshotLifetime(window);
            const auto snapshot = window->automationFileSnapshot();
            if (!snapshotLifetime) {
                reply({}, QStringLiteral("pinned_not_found"));
                return;
            }
            if (snapshot) {
                const auto path = p.value(QStringLiteral("path")).toString();
                if (!QFileInfo(path).isAbsolute() ||
                    !QFileInfo(QFileInfo(path).absolutePath()).isDir()) {
                    reply({}, QStringLiteral("invalid_path"));
                    return;
                }
                const auto job = ScreenshotExportCoordinator::shared().submit(
                    this, ScreenshotExportCoordinator::Priority::Foreground,
                    [snapshot = *snapshot, path](const ScreenshotExportCancellation& cancellation) {
                        if (cancellation.isCancellationRequested())
                            return ScreenshotExportTaskResult::failure(
                                ScreenshotExportFailureStage::Cancelled,
                                QStringLiteral("cancelled"));
                        const auto saved =
                            ScreenshotRecognitionFileExport::saveToPath(snapshot, path);
                        ScreenshotExportTaskResult result;
                        result.savedPath = saved.path;
                        if (!saved.succeeded())
                            return ScreenshotExportTaskResult::failure(
                                ScreenshotExportFailureStage::File, saved.error);
                        return result;
                    },
                    [reply](ScreenshotExportTaskResult result) {
                        reply({{QStringLiteral("path"), result.savedPath}},
                              result.succeeded() ? QString() : QStringLiteral("export_failed"));
                    });
                if (!job.isValid()) {
                    reply({}, QStringLiteral("queue_full"));
                    return;
                }
                s.cancellations.insert(QString::number(r.connectionId) + u':' + r.requestId,
                                       [job, reply] {
                                           job.cancel();
                                           reply({}, QStringLiteral("cancelled"));
                                       });
                return;
            }
        }
#endif
        auto artifact = window->automationArtifact(original, output == QStringLiteral("copy"));
        if (!artifact) {
            reply({}, QStringLiteral("not_ready"));
            return;
        }
        s.exports[r.connectionId].append(artifact);
        s.cancellations.insert(QString::number(r.connectionId) + u':' + r.requestId,
                               [guard, artifact, connection = r.connectionId, reply] {
                                   artifact->cancel();
                                   if (guard)
                                       guard->m_impl->releaseExport(connection, artifact);
                                   reply({}, QStringLiteral("cancelled"));
                               });
        const auto complete = [guard, artifact, connection = r.connectionId,
                               reply](QJsonObject result, QString error) {
            if (!guard)
                return;
            guard->m_impl->releaseExport(connection, artifact);
            reply(std::move(result), std::move(error));
        };
        if (output == QStringLiteral("copy")) {
            if (!artifact->requestClipboard(
                    this, [guard, currentRequest, complete, artifact, reply,
                           requestId = r.requestId, connection = r.connectionId,
                           publication](ScreenshotExportClipboardResult result) {
                        if (!currentRequest())
                            return;
                        if (!result.succeeded()) {
                            complete({}, QStringLiteral("export_failed"));
                            return;
                        }
                        auto commit =
                            guard->m_impl->clipboardScope(connection)
                                .commit(
                                    QApplication::clipboard(), guard, std::move(result.payload),
                                    [complete](ScreenshotClipboardCommitResult committed) {
                                        const bool copied = committed.published();
                                        complete({{QStringLiteral("copied"), copied}},
                                                 copied ? QString{}
                                                        : QStringLiteral("clipboard_failed"));
                                    },
                                    publication);
                        if (!commit.isValid())
                            complete({}, QStringLiteral("clipboard_failed"));
                        else {
                            guard->m_impl->cancellations.insert(
                                QString::number(connection) + u':' + requestId,
                                [guard, artifact, commit, connection, reply] {
                                    artifact->cancel();
                                    commit.cancel();
                                    if (guard)
                                        guard->m_impl->releaseExport(connection, artifact);
                                    reply({}, QStringLiteral("cancelled"));
                                });
                        }
                    }))
                complete({}, QStringLiteral("queue_full"));
        } else {
            const auto path = p.value(QStringLiteral("path")).toString();
            const auto format = ScreenshotImageFileService::formatForPath(path);
            if (!QFileInfo(path).isAbsolute() || QFileInfo::exists(path) || !format) {
                complete({}, QStringLiteral("invalid_path"));
                return;
            }
            // QTemporaryFile retains a native handle even after close(), which
            // prevents the encoder's QSaveFile from atomically replacing it on
            // Windows. A private staging directory needs no open file handle.
            auto staged = std::make_shared<QTemporaryDir>(
                QDir(QFileInfo(path).absolutePath()).filePath(QStringLiteral(".snow-mcp-XXXXXX")));
            if (!staged->isValid()) {
                complete({}, QStringLiteral("invalid_path"));
                return;
            }
            const auto stagingPath = staged->filePath(
                QStringLiteral("image.") + ScreenshotImageFileService::extension(*format));
            if (!artifact->requestSaveToPath(
                    this, stagingPath, *format, {},
                    [currentRequest, complete, staged, stagingPath,
                     path](ScreenshotExportTaskResult result) {
                        if (!currentRequest())
                            return;
                        // QFile::rename never overwrites an existing destination,
                        // including one created while the encoder was running.
                        const bool published =
                            result.succeeded() && QFile::rename(stagingPath, path);
                        complete({{QStringLiteral("path"), published ? path : QString()}},
                                 published ? QString() : QStringLiteral("export_failed"));
                    }))
                complete({}, QStringLiteral("queue_full"));
        }
        return;
    }
    reply({}, QStringLiteral("method_not_found"));
}

bool McpMediaService::cancelRequest(quint64 connection, const QString& requestId) {
    if (m_impl->requests.cancelAlias(connection, requestId))
        return true;
    auto cancel = m_impl->cancellations.take(QString::number(connection) + u':' + requestId);
    if (!cancel)
        return false;
    cancel();
    return true;
}

void McpMediaService::disconnected(quint64 connection) {
    m_impl->requests.disconnected(connection);
    const auto cleanup = m_impl->retire(connection);
    for (const auto& cancel : cleanup)
        cancel();
}
void McpMediaService::shutdown() {
    if (!m_impl || m_impl->stopped)
        return;
    auto& s = *m_impl;
    s.stopped = true;
    s.requests.shutdown();
    const auto cleanup = s.retire({});
    for (const auto& cancel : cleanup)
        cancel();
}
} // namespace snow_shot::app::mcp
