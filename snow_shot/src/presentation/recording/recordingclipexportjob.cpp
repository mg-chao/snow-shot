#include "recordingclipexportjob.h"
#include "recordingrenderdialog.h"
#include "snow_shot/diagnostics/diagnostics.h"
#include "snow_shot/platform/applicationqos.h"
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QSaveFile>
#include <QScreen>
#include <QTemporaryFile>
#include <QTimeZone>
#include <algorithm>
#include <cmath>
#include <thread>
#include <utility>

using namespace snow_shot::presentation::recording;
namespace {
QString nativeError() {
    return QString::fromUtf8(snow_recording_last_error_message());
}
QString taskError(SnowRecordingClipExport* task) {
    const auto size = snow_recording_clip_export_error(task, nullptr, 0);
    if (size == 0 || size > 1024 * 1024)
        return {};
    QByteArray data(static_cast<qsizetype>(size), '\0');
    snow_recording_clip_export_error(task, data.data(), size);
    return QString::fromUtf8(data.constData());
}
} // namespace
RecordingClipExportJob::RecordingClipExportJob(RecordingClipSelection selection,
                                               std::shared_ptr<RecordingClipExportCache> cache,
                                               PathLease source, bool copy, QJsonObject diagnostics,
                                               bool visible, QScreen* screen, QRect anchor)
    : m_selection(std::move(selection)), m_cache(std::move(cache)), m_source(std::move(source)),
      m_copy(copy), m_diagnostics(std::move(diagnostics)), m_visible(visible), m_screen(screen),
      m_anchor(anchor) {
    m_upgrade = snow_recording_clip_export_plan_is_preset_upgrade(m_selection.plan.get());
    m_timer.setInterval(100);
    connect(&m_timer, &QTimer::timeout, this, [this] { poll(); });
}

bool RecordingClipExportJob::prepare(const QString& savePath,
                                     const std::function<PathLease()>& generate) {
    const auto* plan = m_selection.plan.get();
    bool copyUsesPath = false;
    if (snow_recording_clip_export_plan_reuses_source(plan) && QFileInfo::exists(*m_source)) {
        m_reuseFile = m_source;
        copyUsesPath = true;
    } else {
        for (const auto& file : m_cache->files) {
            if (!snow_recording_clip_export_result_matches(file.result.get(), plan))
                continue;
            auto read = reserveRecordingPath(file.path, true);
            const QFileInfo info(file.path);
            if (!read || !info.isFile() || info.size() != file.bytes ||
                info.lastModified(QTimeZone::UTC) != file.modified)
                continue;
            const bool preferred = m_copy ? file.copy : info == QFileInfo(savePath);
            if (!m_reuseFile || preferred) {
                m_reuseFile = std::move(read);
                m_result = file.result;
                copyUsesPath = file.copy;
            }
            if (preferred)
                break;
        }
    }
    if (!m_reuseFile && m_upgrade)
        m_useOriginal = std::ranges::any_of(m_cache->originalPlans, [plan](const auto& previous) {
            return snow_recording_clip_export_plan_matches(previous.get(), plan);
        });
    if (m_copy && m_useOriginal)
        destinationLease = m_source;
    else if (m_reuseFile &&
             (m_copy ? copyUsesPath : QFileInfo(savePath) == QFileInfo(*m_reuseFile)))
        destinationLease = m_reuseFile;
    else
        destinationLease = m_copy ? generate() : reserveRecordingPath(savePath);
    if (!destinationLease)
        return false;
    destination = *destinationLease;
    m_diagnostics.insert(QStringLiteral("cache_hit"), bool(m_reuseFile) || m_useOriginal);
    return true;
}

RecordingClipExportJob::~RecordingClipExportJob() {
    if (!m_export && !m_publishFuture.valid() && !m_cancelFuture.valid())
        return;
    std::thread(snow_shot::runtime::trackRuntimeWork([task = m_export,
                                                      publish = std::move(m_publishFuture),
                                                      cancel = std::move(m_cancelFuture),
                                                      source = m_source, input = m_reuseFile,
                                                      output =
                                                          std::move(destinationLease)]() mutable {
        snow_shot::platform::applyApplicationQoSToCurrentThread();
        if (publish.valid())
            publish.wait();
        if (cancel.valid())
            cancel.wait();
        if (task)
            snow_recording_clip_export_destroy(task);
    })).detach();
}

void RecordingClipExportJob::start() {
    m_activity = snow_shot::runtime::RuntimeActivityTracker::shared().acquire();
    m_elapsed.start();
    m_retained = false;
    m_cancelRequested = false;
    m_error.clear();
    m_errorTranslation = nullptr;
    m_percent = 0;
    report(QStringLiteral("recording.trim_export_started"));
    const QPointer<RecordingClipExportJob> guard(this);
    if (m_reuseFile) {
        publishExisting();
    } else if (m_useOriginal) {
        startOriginal();
    } else {
        m_export = snow_recording_clip_export_plan_deliver(
            m_selection.plan.get(), destination.toUtf8().constData(), !m_copy);
        if (!m_export) {
            fail(nativeError());
            return;
        }
    }
    if (!guard || m_closed || m_retained)
        return;
    m_timer.start();
    update();
    if (!guard)
        return;
    if (m_upgrade || m_dialog)
        showProgress();
    else
        QTimer::singleShot(300, this, [this] {
            if (m_timer.isActive())
                showProgress();
        });
}

void RecordingClipExportJob::publishExisting() {
    if (m_reuseFile == destinationLease) {
        succeed();
        return;
    }
    m_publication = std::make_shared<Publication>();
    m_publishFuture =
        std::async(std::launch::async,
                   snow_shot::runtime::trackRuntimeWork([from = m_reuseFile, to = destinationLease,
                                                         copy = m_copy, state = m_publication] {
                       snow_shot::platform::applyApplicationQoSToCurrentThread();
                       return state->write(*from, *to, copy);
                   }));
}

RecordingClipExportJob::PublishResult
RecordingClipExportJob::Publication::write(const QString& from, const QString& to, bool copy) {
    QFile source(from);
    if (!source.open(QIODevice::ReadOnly))
        return {false, source.errorString()};
    const auto writeAndCommit = [&](QFileDevice& output, auto commit) -> PublishResult {
        QByteArray buffer(256 * 1024, Qt::Uninitialized);
        const qint64 total = qMax<qint64>(1, source.size());
        qint64 copied = 0;
        while (state.load() != Canceled) {
            const qint64 size = source.read(buffer.data(), buffer.size());
            if (size < 0)
                return {false, source.errorString()};
            if (size == 0)
                break;
            if (output.write(buffer.constData(), size) != size)
                return {false, output.errorString()};
            copied += size;
            percent.store(
                static_cast<int>(100.0 * static_cast<double>(copied) / static_cast<double>(total)));
        }
        int copying = Copying;
        if (!state.compare_exchange_strong(copying, Committing))
            return {};
        const bool ok = commit();
        return {ok, ok ? QString() : output.errorString()};
    };
    if (copy) {
        QTemporaryFile output(
            QFileInfo(to).absoluteDir().filePath(QStringLiteral(".snow-shot-trim-copy-XXXXXX")));
        if (!output.open())
            return {false, output.errorString()};
        auto result = writeAndCommit(output, [&] { return output.rename(to); });
        if (result.ok)
            output.setAutoRemove(false);
        return result;
    }
    QSaveFile output(to);
    if (!output.open(QIODevice::WriteOnly))
        return {false, output.errorString()};
    return writeAndCommit(output, [&] { return output.commit(); });
}

void RecordingClipExportJob::startOriginal() {
    const auto path = destination.toUtf8();
    m_export = snow_recording_clip_export_plan_deliver_original(
        m_selection.plan.get(), m_copy ? nullptr : path.constData());
    if (!m_export)
        fail(nativeError());
}

void RecordingClipExportJob::poll() {
    const double previousPercent = m_percent;
    if (m_publication) {
        m_percent = m_publication->percent.load();
        if (m_publishFuture.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
            auto result = m_publishFuture.get();
            const bool canceled = m_publication->state == Publication::Canceled;
            m_publication.reset();
            if (result.ok)
                succeed();
            else
                fail(result.error, canceled);
            return;
        }
    } else if (m_export) {
        float percent = 0;
        const auto status = snow_recording_clip_export_poll(m_export, &percent);
        if (std::isfinite(percent))
            m_percent = std::clamp(static_cast<double>(percent), m_percent, 100.0);
        if (status != SNOW_RECORDING_RENDER_STATE_RUNNING) {
            if (m_cancelFuture.valid()) {
                if (m_cancelFuture.wait_for(std::chrono::milliseconds(0)) !=
                    std::future_status::ready)
                    return;
                m_cancelFuture.get();
            }
            const auto message = taskError(m_export);
            const bool changedSource = status == SNOW_RECORDING_RENDER_STATE_FAILED &&
                                       snow_recording_clip_export_source_changed(m_export);
            std::shared_ptr<SnowRecordingClipExportResult> result(
                status == SNOW_RECORDING_RENDER_STATE_SUCCEEDED
                    ? snow_recording_clip_export_result(m_export)
                    : nullptr,
                snow_recording_clip_export_result_destroy);
            std::thread(snow_shot::runtime::trackRuntimeWork([task = std::exchange(m_export,
                                                                                   nullptr)] {
                snow_shot::platform::applyApplicationQoSToCurrentThread();
                snow_recording_clip_export_destroy(task);
            })).detach();
            if (!result) {
                fail(message, status == SNOW_RECORDING_RENDER_STATE_CANCELED, changedSource);
            } else if (m_useOriginal) {
                if (m_copy)
                    destination = *m_source;
                succeed();
            } else if (snow_recording_clip_export_result_reuses_source(result.get())) {
                if (m_upgrade) {
                    m_cache->originalPlans.append(m_selection.plan);
                    m_useOriginal = true;
                    startOriginal();
                } else {
                    m_reuseFile = m_source;
                    if (m_copy) {
                        destination = *m_source;
                        succeed();
                    } else
                        publishExisting();
                }
            } else {
                m_result = std::move(result);
                succeed();
            }
            return;
        }
    }
    if (m_percent != previousPercent)
        update();
}

void RecordingClipExportJob::succeed() {
    const QFileInfo file(destination);
    m_cache->files.removeIf([&](const auto& entry) { return entry.path == destination; });
    if (m_result && file.isFile())
        m_cache->files.prepend(
            {m_result, destination, file.size(), file.lastModified(QTimeZone::UTC), m_copy});
    report(QStringLiteral("recording.trim_export_succeeded"));
    close(m_useOriginal ? Outcome::UsedOriginal : Outcome::Succeeded);
}

void RecordingClipExportJob::fail(QString message, bool canceled, bool sourceChanged) {
    m_timer.stop();
    m_activity = {};
    report(canceled ? QStringLiteral("recording.trim_export_canceled")
                    : QStringLiteral("recording.trim_export_failed"),
           !canceled && message.isEmpty()
               ? QStringLiteral("Recording export failed without a native error message")
               : message,
           canceled ? QtInfoMsg : QtWarningMsg);
    if (canceled && !m_upgrade) {
        close(Outcome::Canceled);
        return;
    }
    m_retained = true;
    m_error = std::move(message);
    m_errorTranslation = sourceChanged ? RecordingRenderDialog::sourceChangedMessage()
                         : canceled    ? nullptr
                         : m_upgrade   ? RecordingRenderDialog::presetExportFailedMessage()
                         : m_error.isEmpty()
                             ? QT_TRANSLATE_NOOP("RecordingRenderDialog", "Rendering failed")
                             : nullptr;
    if (m_failurePolicy == FailurePolicy::KeepSource) {
        close(Outcome::Kept);
        return;
    }
    const QPointer<RecordingClipExportJob> guard(this);
    update();
    if (!guard || m_closed || !m_retained)
        return;
    if (m_dialog)
        m_dialog->modal->open();
    else
        showProgress();
    if (guard && m_dialog)
        m_dialog->modal->present();
}

void RecordingClipExportJob::close(Outcome outcome) {
    m_closed = true;
    m_timer.stop();
    m_activity = {};
    if (m_dialog)
        m_dialog->modal->close();
    if (finished)
        finished(outcome);
}

void RecordingClipExportJob::showProgress() {
    if (!m_visible || m_dialog || m_closed)
        return;
    m_dialog = new RecordingRenderDialog(this, m_screen, m_anchor);
    m_dialog->cancel = [this] { cancel(); };
    m_dialog->retry = [this] { retry(); };
    m_dialog->keep = [this] { release(false); };
    m_dialog->useOriginal = [this] { useOriginalRecording(); };
    m_dialog->discardAvailable = false;
    refreshDialog();
    m_dialog->modal->open();
    if (windowOpened)
        windowOpened(m_dialog->modal->contentWidget()->window());
}

void RecordingClipExportJob::refreshDialog() {
    if (m_dialog) {
        m_dialog->percent = m_percent;
        m_dialog->stage = m_publication ? SNOW_RECORDING_RENDER_STAGE_FINALIZE
                                        : SNOW_RECORDING_RENDER_STAGE_RENDER;
        m_dialog->cancelRequested = m_cancelRequested;
        m_dialog->retained = m_retained;
        m_dialog->originalAvailable = m_upgrade;
        m_dialog->lastError = m_error;
        m_dialog->errorTranslation = m_errorTranslation;
        m_dialog->path = *m_source;
        m_dialog->refresh();
    }
}

void RecordingClipExportJob::update() {
    refreshDialog();
    if (changed)
        changed();
}

bool RecordingClipExportJob::cancel() {
    if (m_closed || m_retained || m_cancelRequested)
        return false;
    m_cancelRequested = true;
    if (m_publication) {
        int expected = Publication::Copying;
        m_publication->state.compare_exchange_strong(expected, Publication::Canceled);
    } else if (m_export) {
        m_cancelFuture =
            std::async(std::launch::async, snow_shot::runtime::trackRuntimeWork([task = m_export] {
                           snow_recording_clip_export_cancel(task);
                       }));
    }
    update();
    return true;
}
bool RecordingClipExportJob::retry() {
    if (!m_retained || m_closed)
        return false;
    m_useOriginal = false;
    start();
    return true;
}
bool RecordingClipExportJob::useOriginalRecording() {
    if (!m_retained || !m_upgrade || m_closed)
        return false;
    m_useOriginal = true;
    start();
    return true;
}
bool RecordingClipExportJob::release(bool discard) {
    if (discard || !m_retained || m_closed)
        return false;
    close(Outcome::Kept);
    return true;
}
void RecordingClipExportJob::setFailurePolicy(FailurePolicy policy) {
    m_failurePolicy = policy;
    if (policy == FailurePolicy::KeepSource)
        release(false);
}
void RecordingClipExportJob::prepareForSessionEnd() {
    m_timer.stop();
    m_closed = true;
    windowOpened = {};
    changed = {};
    finished = {};
    if (m_dialog)
        m_dialog->modal->close();
    setParent(nullptr);
}
QString RecordingClipExportJob::error() const {
    return m_errorTranslation
               ? QCoreApplication::translate("RecordingRenderDialog", m_errorTranslation)
               : m_error;
}
QJsonObject RecordingClipExportJob::state() const {
    QJsonArray actions;
    if (m_retained) {
        actions = {QStringLiteral("retry"), QStringLiteral("keep_source")};
        if (m_upgrade)
            actions.append(QStringLiteral("use_original_recording"));
    } else if (!m_cancelRequested && !m_closed)
        actions.append(QStringLiteral("cancel_render"));
    return {{QStringLiteral("render_phase"), m_retained          ? QStringLiteral("retained")
                                             : m_cancelRequested ? QStringLiteral("cancelling")
                                             : m_publication     ? QStringLiteral("finalizing")
                                                                 : QStringLiteral("rendering")},
            {QStringLiteral("render_progress"), m_percent},
            {QStringLiteral("available_actions"), actions},
            {QStringLiteral("source_path"), *m_source},
            {QStringLiteral("source_retained"), m_retained}};
}
void RecordingClipExportJob::report(const QString& event, const QString& message, QtMsgType level) {
    auto fields = m_diagnostics;
    fields.insert(QStringLiteral("worker_ms"), m_elapsed.elapsed());
    fields.insert(QStringLiteral("stage"),
                  m_publication ? QStringLiteral("publish") : QStringLiteral("exporting"));
    snow_shot::diagnostics::DiagnosticsService::instance().record(
        level, QStringLiteral("snow_shot.recording"), event, message, fields);
}
