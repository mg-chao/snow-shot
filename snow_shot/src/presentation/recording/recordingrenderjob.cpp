#include "snow_shot/runtime/runtimeactivitytracker.h"
#include "snow_shot/diagnostics/diagnostics.h"
#include "recordingrenderjob.h"
#include "recordingrenderdialog.h"
#include "snow_shot/platform/applicationqos.h"
#include "snow_shot/presentation/components/modalwindow.h"
#include "widgets/modal.h"
#include <QCoreApplication>
#include <QEvent>
#include <QFutureWatcher>
#include <QPointer>
#include <QPromise>
#include <QScreen>
#include <QTimer>
#include <QUuid>
#include <algorithm>
#include <chrono>
#include <exception>
#include <future>
#include <optional>
#include <thread>
#include <type_traits>
#include <utility>

namespace {
QString renderText(const char* source) {
    return QCoreApplication::translate("RecordingRenderDialog", source);
}
QString nativeError() {
    const char* error = snow_recording_last_error_message();
    return QString::fromUtf8(error ? error : "");
}
template <typename Read> QString nativeString(Read read) {
    const size_t required = read(nullptr, 0);
    if (required == 0 || required > 1024 * 1024)
        return {};
    QByteArray bytes(static_cast<qsizetype>(required), '\0');
    read(bytes.data(), required);
    return QString::fromUtf8(bytes.constData());
}
struct StartResult {
    SnowRecordingRenderTask* task = nullptr;
    QString error;
    SnowRecordingSource* preparedSource = nullptr;
    bool ready = false;
};
struct CleanupResult {
    QString error;
    SnowRecordingSource* retainedSource = nullptr;
};

// Keep native ownership in std::future for detached shutdown, and notify the GUI
// only after that future is ready. Finishing a Qt promise inside std::async's
// callable would race with std::async making its result ready on return.
template <typename Work> auto runNotifying(QFutureWatcher<void>& watcher, Work work) {
    using Result = std::invoke_result_t<Work>;
    std::promise<Result> result;
    auto future = result.get_future();
    QPromise<void> completion;
    completion.start();
    watcher.setFuture(completion.future());
    std::thread([work = std::move(work), result = std::move(result),
                 completion = std::move(completion)]() mutable {
        try {
            result.set_value(work());
        } catch (...) {
            result.set_exception(std::current_exception());
        }
        completion.finish();
    }).detach();
    return future;
}
} // namespace

struct RecordingRenderJob::Impl {
    explicit Impl(RecordingRenderJob& owner, SnowRecordingSource* source, bool visible,
                  QScreen* screen, const QRect& anchorGeometry, bool originalAvailable,
                  std::optional<Mp4Upgrade> upgrade = {})
        : owner(owner), source(source), visible(visible), originalAvailable(originalAvailable),
          screen(screen), anchorGeometry(anchorGeometry), upgrade(std::move(upgrade)) {
        path = this->upgrade ? this->upgrade->path
                             : nativeString([source](char* buffer, size_t capacity) {
                                   return snow_recording_source_path(source, buffer, capacity);
                               });
        timer.setInterval(100);
        timer.setParent(&owner);
        timer.setObjectName(QStringLiteral("recordingRenderProgressPollTimer"));
        QObject::connect(&timer, &QTimer::timeout, &owner, [this] { poll(); });
        QObject::connect(&startCompletion, &QFutureWatcher<void>::finished, &owner,
                         [this] { poll(); });
        QObject::connect(&cleanupCompletion, &QFutureWatcher<void>::finished, &owner,
                         [this] { poll(); });
    }
    void shutdown() {
        completionEnabled = false;
        timer.stop();
        if (modal) {
            modal->close();
            delete dialog;
        }
        if (!startFuture.valid() && !cleanupFuture.valid() && !cancelFuture.valid() && !task &&
            !source)
            return;
        // A controller can disappear while creation, rendering, or cleanup is
        // pending. Keep source ownership behind the last native operation.
        std::thread(snow_shot::runtime::trackRuntimeWork(
                        [start = std::move(startFuture), cleanup = std::move(cleanupFuture),
                         cancellation = std::move(cancelFuture), task = task, source = source,
                         lease = std::move(owner.destinationLease)]() mutable {
                            snow_shot::platform::applyApplicationQoSToCurrentThread();
                            if (start.valid()) {
                                const auto result = start.get();
                                if (result.task)
                                    task = result.task;
                                if (result.preparedSource)
                                    source = result.preparedSource;
                            }
                            if (cleanup.valid()) {
                                const auto result = cleanup.get();
                                if (result.retainedSource)
                                    snow_recording_source_destroy(result.retainedSource);
                            }
                            if (cancellation.valid())
                                cancellation.get();
                            if (task)
                                snow_recording_render_task_destroy(task);
                            if (source)
                                snow_recording_source_destroy(source);
                        }))
            .detach();
    }
    void notify() {
        refresh();
        if (owner.changed)
            owner.changed();
    }
    void setError(QString error, const char* fallback = nullptr) {
        errorTranslation = (originalAvailable || error.isEmpty()) ? fallback : nullptr;
        lastError = errorTranslation ? renderText(errorTranslation) : error;
        if (!lastError.isEmpty())
            snow_shot::diagnostics::DiagnosticsService::instance().record(
                QtWarningMsg, QStringLiteral("snow_shot.recording"),
                QStringLiteral("recording.render_failed"), error.isEmpty() ? lastError : error,
                {{QStringLiteral("operation"), operation},
                 {QStringLiteral("stage"), static_cast<int>(stage)},
                 {QStringLiteral("duration_ms"), static_cast<qint64>(durationMs)}});
    }
    void ensureModal() {
        if (!visible || modal)
            return;
        dialog = new RecordingRenderDialog(&owner, screen, anchorGeometry);
        modal = dialog->modal;
        modal->contentWidget()->installEventFilter(&owner);
        dialog->cancel = [this] { static_cast<void>(owner.cancel()); };
        dialog->retry = [this] { static_cast<void>(owner.retry()); };
        dialog->keep = [this] { static_cast<void>(owner.release(false)); };
        dialog->originalAvailable = originalAvailable;
        dialog->useOriginal = [this] { static_cast<void>(owner.useOriginalRecording()); };
        dialog->discard = [this] { static_cast<void>(owner.release(true)); };
        refresh();
    }
    void refresh() {
        if (!dialog)
            return;
        dialog->originalAvailable = originalAvailable && source;
        dialog->discardAvailable = !originalAvailable;
        dialog->retained = retained;
        dialog->terminalSucceeded = terminalSucceeded;
        dialog->cancelRequested = cancelRequested;
        dialog->busy = cleanupFuture.valid();
        dialog->percent = percent;
        dialog->stage = stage;
        dialog->path = path;
        dialog->lastError = lastError;
        dialog->errorTranslation = errorTranslation;
        dialog->refresh();
    }
    void start() {
        renderActivity = snow_shot::runtime::RuntimeActivityTracker::shared().acquire();
        retained = false;
        cancelRequested = false;
        percent = 0;
        stage = SNOW_RECORDING_RENDER_STAGE_PREPARE;
        lastError.clear();
        errorTranslation = nullptr;
        startFuture = runNotifying(
            startCompletion,
            snow_shot::runtime::trackRuntimeWork([source = source, upgrade = upgrade]() mutable {
                snow_shot::platform::applyApplicationQoSToCurrentThread();
                StartResult result;
                if (!source && upgrade) {
                    if (snow_recording_prepare_mp4_upgrade(
                            upgrade->path.toUtf8().constData(), &upgrade->capture, upgrade->preset,
                            &result.preparedSource) != SNOW_RECORDING_RESULT_OK) {
                        result.error = nativeError();
                        return result;
                    }
                    source = result.preparedSource;
                    if (!source) {
                        result.ready = true;
                        return result;
                    }
                }
                if (snow_recording_source_render_start(source, &result.task) !=
                    SNOW_RECORDING_RESULT_OK)
                    result.error = nativeError();
                return result;
            }));
        timer.start();
        ensureModal();
        const QPointer<RecordingRenderJob> guard(&owner);
        notify();
        if (guard && modal) {
            modal->open();
            if (owner.windowOpened)
                owner.windowOpened(modal->contentWidget()->window());
        }
    }
    void retain(QString error) {
        renderActivity = {};
        retained = true;
        if (error != lastError)
            setError(std::move(error));
        timer.stop();
        if (failurePolicy == FailurePolicy::KeepSource && owner.release(false))
            return;
        const QPointer<RecordingRenderJob> guard(&owner);
        notify();
        // Reconcile the natural window height after adding error/source details
        // and switching footer actions. Percentage-only updates do not resize it.
        if (guard && retained && !releasing && modal) {
            modal->open();
            modal->present();
        }
    }
    void disposeTask() {
        if (!task)
            return;
        auto* retiring = task;
        task = nullptr;
        cleanupFuture = runNotifying(
            cleanupCompletion, snow_shot::runtime::trackRuntimeWork(
                                   [retiring, cancellation = std::move(cancelFuture)]() mutable {
                                       snow_shot::platform::applyApplicationQoSToCurrentThread();
                                       if (cancellation.valid())
                                           cancellation.get();
                                       snow_recording_render_task_destroy(retiring);
                                       return CleanupResult{};
                                   }));
    }
    void requestCancellation() {
        if (!task || cancelFuture.valid())
            return;
        // Native cancellation synchronizes with publication. Its commit may be
        // waiting on filesystem work, so keep that wait away from the GUI and
        // preserve the borrowed task until this operation completes.
        cancelFuture =
            std::async(std::launch::async, snow_shot::runtime::trackRuntimeWork([canceling = task] {
                           snow_shot::platform::applyApplicationQoSToCurrentThread();
                           static_cast<void>(snow_recording_render_task_cancel(canceling));
                       }));
    }
    void release(Outcome outcome, bool discard) {
        releasing = outcome;
        auto* retiring = source;
        source = nullptr;
        cleanupFuture = runNotifying(
            cleanupCompletion, snow_shot::runtime::trackRuntimeWork([retiring, discard, outcome] {
                snow_shot::platform::applyApplicationQoSToCurrentThread();
                CleanupResult result;
                if (outcome == Outcome::UsedOriginal &&
                    snow_recording_source_verify_original(retiring) != SNOW_RECORDING_RESULT_OK)
                    return CleanupResult{nativeError(), retiring};
                if (discard &&
                    snow_recording_source_discard(retiring) != SNOW_RECORDING_RESULT_OK) {
                    result.error = nativeError();
                    if (outcome == Outcome::Discarded) {
                        result.retainedSource = retiring;
                        return result;
                    }
                }
                if (retiring)
                    snow_recording_source_destroy(retiring);
                return result;
            }));
        timer.start();
        notify();
    }
    void poll() {
        if (!completionEnabled)
            return;
        if (cleanupFuture.valid()) {
            if (cleanupFuture.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready)
                return;
            const auto cleanup = cleanupFuture.get();
            if (releasing) {
                renderActivity = {};
                timer.stop();
                if (cleanup.retainedSource) {
                    source = cleanup.retainedSource;
                    releasing.reset();
                    setError(cleanup.error, originalAvailable
                                                ? RecordingRenderDialog::sourceChangedMessage()
                                                : nullptr);
                    retain(lastError);
                    return;
                }
                if (!cleanup.error.isEmpty())
                    setError(cleanup.error);
                if (modal)
                    modal->close();
                if (owner.finished)
                    owner.finished(*releasing);
                return;
            }
            if (terminalSucceeded) {
                // Successful publication owns source cleanup in the backend.
                release(Outcome::Succeeded, false);
                return;
            }
            retain(lastError);
            return;
        }
        if (startFuture.valid()) {
            if (startFuture.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready)
                return;
            auto result = startFuture.get();
            task = result.task;
            if (result.preparedSource)
                source = result.preparedSource;
            if (result.ready) {
                terminalSucceeded = !cancelRequested;
                release(cancelRequested ? Outcome::Canceled : Outcome::Succeeded, false);
                return;
            }
            if (!task) {
                setError(result.error,
                         QT_TRANSLATE_NOOP("RecordingRenderDialog", "Unable to start rendering"));
                retain(lastError);
                return;
            }
            if (cancelRequested)
                requestCancellation();
        }
        if (!task)
            return;
        SnowRecordingRenderProgress snapshot{};
        snapshot.version = SNOW_RECORDING_RENDER_PROGRESS_VERSION;
        snapshot.struct_size = sizeof(snapshot);
        if (snow_recording_render_task_poll(task, &snapshot) != SNOW_RECORDING_RESULT_OK) {
            setError(nativeError(), QT_TRANSLATE_NOOP("RecordingRenderDialog",
                                                      "Unable to read rendering progress"));
            requestCancellation();
            disposeTask();
            notify();
            return;
        }
        const double next = std::isfinite(snapshot.percent)
                                ? std::clamp(static_cast<double>(snapshot.percent), 0.0, 100.0)
                                : percent;
        const double updated = std::max(percent, next);
        const bool progressChanged =
            updated != percent || stage != snapshot.stage || durationMs != snapshot.duration_ms;
        percent = updated;
        stage = snapshot.stage;
        durationMs = snapshot.duration_ms;
        if (snapshot.state == SNOW_RECORDING_RENDER_STATE_RUNNING) {
            if (progressChanged)
                notify();
            return;
        }
        terminalSucceeded = snapshot.state == SNOW_RECORDING_RENDER_STATE_SUCCEEDED;
        if (terminalSucceeded) {
            percent = 100;
        } else if (snapshot.state == SNOW_RECORDING_RENDER_STATE_FAILED) {
            const char* message =
                snow_recording_render_task_source_changed(task)
                    ? RecordingRenderDialog::sourceChangedMessage()
                : originalAvailable
                    ? RecordingRenderDialog::presetExportFailedMessage()
                    : QT_TRANSLATE_NOOP("RecordingRenderDialog", "Rendering failed");
            setError(nativeString([this](char* buffer, size_t capacity) {
                         return snow_recording_render_task_error(task, buffer, capacity);
                     }),
                     message);
        }
        disposeTask();
        notify();
    }
    RecordingRenderJob& owner;
    SnowRecordingSource* source = nullptr;
    SnowRecordingRenderTask* task = nullptr;
    snow_shot::runtime::RuntimeActivityLease renderActivity;
    const bool visible;
    const bool originalAvailable;
    QPointer<QScreen> screen;
    const QRect anchorGeometry;
    const std::optional<Mp4Upgrade> upgrade;
    QTimer timer;
    QFutureWatcher<void> startCompletion;
    QFutureWatcher<void> cleanupCompletion;
    bool completionEnabled = true;
    std::future<StartResult> startFuture;
    std::future<CleanupResult> cleanupFuture;
    std::future<void> cancelFuture;
    std::optional<Outcome> releasing;
    bool retained = false;
    FailurePolicy failurePolicy = FailurePolicy::AwaitDecision;
    bool terminalSucceeded = false;
    bool cancelRequested = false;
    double percent = 0;
    uint32_t stage = SNOW_RECORDING_RENDER_STAGE_PREPARE;
    uint64_t durationMs = 0;
    QString path;
    const QString operation = QUuid::createUuid().toString(QUuid::Id128);
    QString lastError;
    const char* errorTranslation = nullptr;
    QPointer<adqt::widgets::AdModal> modal;
    RecordingRenderDialog* dialog = nullptr;
};

RecordingRenderJob::RecordingRenderJob(SnowRecordingSource* source, bool showDialog,
                                       QScreen* screen, QObject* parent,
                                       const QRect& anchorGeometry, bool originalAvailable)
    : RecordingExportTask(parent),
      m_impl(std::make_unique<Impl>(*this, source, showDialog, screen, anchorGeometry,
                                    originalAvailable)) {}
RecordingRenderJob::RecordingRenderJob(Mp4Upgrade upgrade, bool showDialog, QScreen* screen,
                                       QObject* parent, const QRect& anchorGeometry)
    : RecordingExportTask(parent),
      m_impl(std::make_unique<Impl>(*this, nullptr, showDialog, screen, anchorGeometry, true,
                                    std::move(upgrade))) {}
RecordingRenderJob::~RecordingRenderJob() {
    // Closing the modal can notify observers that inspect this job's final state.
    m_impl->shutdown();
}
void RecordingRenderJob::start() {
    m_impl->start();
}
void RecordingRenderJob::prepareForSessionEnd() {
    m_impl->completionEnabled = false;
    m_impl->timer.stop();
    changed = {};
    finished = {};
    if (m_impl->dialog) {
        m_impl->dialog->cancel = {};
        m_impl->dialog->retry = {};
        m_impl->dialog->keep = {};
        m_impl->dialog->useOriginal = {};
        m_impl->dialog->discard = {};
    }
    // This process is ending. Native render destruction cancels and joins, so the complete
    // owner is deliberately retained rather than entering ordinary cancellation/cleanup.
    setParent(nullptr);
}
void RecordingRenderJob::setFailurePolicy(FailurePolicy policy) {
    m_impl->failurePolicy = policy;
    if (policy == FailurePolicy::KeepSource)
        static_cast<void>(release(false));
}
bool RecordingRenderJob::cancel() {
    auto& s = *m_impl;
    if (s.retained || s.releasing || s.cancelRequested || s.cleanupFuture.valid())
        return false;
    s.cancelRequested = true;
    s.requestCancellation();
    s.notify();
    return true;
}
bool RecordingRenderJob::retry() {
    if (!m_impl->retained || m_impl->releasing || m_impl->cleanupFuture.valid())
        return false;
    m_impl->terminalSucceeded = false;
    m_impl->start();
    return true;
}
bool RecordingRenderJob::release(bool discard) {
    if (discard && m_impl->originalAvailable)
        return false;
    if (!m_impl->retained || m_impl->releasing || m_impl->cleanupFuture.valid())
        return false;
    m_impl->release(discard ? Outcome::Discarded : Outcome::Kept, discard);
    return true;
}
bool RecordingRenderJob::useOriginalRecording() {
    if (!m_impl->originalAvailable || !m_impl->retained || m_impl->releasing || !m_impl->source ||
        m_impl->cleanupFuture.valid())
        return false;
    m_impl->setError({});
    m_impl->release(Outcome::UsedOriginal, false);
    return true;
}
QJsonObject RecordingRenderJob::state() const {
    const auto& s = *m_impl;
    const QStringList stages{QStringLiteral("preparing"), QStringLiteral("rendering"),
                             QStringLiteral("finalizing")};
    QJsonArray actions;
    if (s.retained && !s.releasing && !s.cleanupFuture.valid()) {
        actions = {QStringLiteral("retry"), QStringLiteral("keep_source")};
        if (s.originalAvailable && s.source)
            actions.append(QStringLiteral("use_original_recording"));
        if (!s.originalAvailable)
            actions.append(QStringLiteral("discard"));
    } else if (!s.retained && !s.releasing && !s.cleanupFuture.valid() && !s.cancelRequested) {
        actions.append(QStringLiteral("cancel_render"));
    }
    return {{QStringLiteral("render_phase"), s.retained ? QStringLiteral("retained")
                                             : s.cancelRequested
                                                 ? QStringLiteral("cancelling")
                                                 : stages.value(static_cast<int>(s.stage))},
            {QStringLiteral("render_progress"), s.percent},
            {QStringLiteral("available_actions"), actions},
            {QStringLiteral("source_retained"), s.retained},
            {QStringLiteral("source_path"), s.path},
            {QStringLiteral("render_duration_ms"), static_cast<qint64>(s.durationMs)}};
}
QString RecordingRenderJob::sourcePath() const {
    return m_impl->path;
}
QString RecordingRenderJob::error() const {
    return m_impl->lastError;
}
bool RecordingRenderJob::eventFilter(QObject* watched, QEvent* event) {
    if (event->type() == QEvent::LanguageChange) {
        if (m_impl->errorTranslation) {
            m_impl->lastError = renderText(m_impl->errorTranslation);
            m_impl->notify();
        } else {
            m_impl->refresh();
        }
    }
    return QObject::eventFilter(watched, event);
}
