#include "snow_shot/runtime/runtimeactivitytracker.h"
#include "snow_shot/diagnostics/diagnostics.h"
#include "recordingrenderjob.h"
#include "recordingrenderdialog.h"
#include "snow_shot/platform/applicationqos.h"
#include "snow_shot/presentation/components/modalwindow.h"
#include "widgets/modal.h"
#include <QCoreApplication>
#include <QDir>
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

using snow_shot::presentation::recording::reserveRecordingPath;

RecordingRenderJob::PlaybackSource::PlaybackSource(
    SnowRecordingSource* source, snow_shot::presentation::recording::RecordingPathLease reservation)
    : handle(source, snow_recording_source_destroy),
      path(QDir::fromNativeSeparators(nativeString([source](char* buffer, size_t capacity) {
          return snow_recording_source_path(source, buffer, capacity);
      }))) {
    lease =
        reservation && *reservation == path ? std::move(reservation) : reserveRecordingPath(path);
}

RecordingRenderJob::PlaybackSource::PlaybackSource(
    snow_shot::presentation::recording::RecordingPathLease reservation, Prepare retry)
    : lease(std::move(reservation)), handle(nullptr, snow_recording_source_destroy), path(*lease),
      retryPreparation(std::move(retry)) {}

struct RecordingRenderJob::Impl {
    explicit Impl(RecordingRenderJob& owner, bool visible, QScreen* screen,
                  const QRect& anchorGeometry, std::optional<PlaybackSource> playback,
                  std::optional<Mp4Upgrade> upgrade)
        : owner(owner), visible(visible), screen(screen), anchorGeometry(anchorGeometry),
          upgrade(std::move(upgrade)) {
        if (playback) {
            path = std::move(playback->path);
            sourceLease = std::move(playback->lease);
            source = playback->handle.release();
            retryPreparation = std::move(playback->retryPreparation);
        } else {
            path = this->upgrade->path;
        }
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
                         input = std::move(sourceLease),
                         output = std::move(owner.destinationLease)]() mutable {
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
        // Keep native details for diagnostics and unattended automation. The
        // dialog resolves its translated message again on LanguageChange.
        errorTranslation = (visible || upgrade || error.isEmpty()) ? fallback : nullptr;
        lastError = std::move(error);
        if (errorTranslation || !lastError.isEmpty())
            snow_shot::diagnostics::DiagnosticsService::instance().record(
                QtWarningMsg, QStringLiteral("snow_shot.recording"),
                QStringLiteral("recording.render_failed"),
                lastError.isEmpty() ? renderText(errorTranslation) : lastError,
                {{QStringLiteral("operation"), operation},
                 {QStringLiteral("stage"), static_cast<int>(stage)},
                 {QStringLiteral("duration_ms"), static_cast<qint64>(durationMs)}});
    }
    void ensureModal() {
        if (!visible || modal)
            return;
        dialog = new RecordingRenderDialog(owner, screen, anchorGeometry);
        modal = dialog->modal;
        refresh();
    }
    void refresh() {
        if (!dialog)
            return;
        dialog->refresh();
    }
    void resetAttempt() {
        retained = false;
        durationMs = 0;
        cancelRequested = false;
        terminalSucceeded = false;
        percent = 0;
        stage = SNOW_RECORDING_RENDER_STAGE_PREPARE;
        lastError.clear();
        errorTranslation = nullptr;
    }
    void openProgress() {
        ensureModal();
        const QPointer<RecordingRenderJob> guard(&owner);
        notify();
        if (guard && modal && !retained && !releasing) {
            modal->open();
            if (guard && owner.windowOpened)
                owner.windowOpened(modal->contentWidget()->window());
        }
    }
    void start() {
        resetAttempt();
        if (!upgrade && !sourceLease) {
            // Without exclusive ownership at handoff the name may already refer to
            // another export. Never render or discard through that unverified path.
            setError({}, QT_TRANSLATE_NOOP("RecordingRenderDialog",
                                           "This file is in use by another export"));
            ensureModal();
            retain();
            return;
        }
        renderActivity = snow_shot::runtime::RuntimeActivityTracker::shared().acquire();
        startFuture = runNotifying(
            startCompletion,
            snow_shot::runtime::trackRuntimeWork(
                [source = source, upgrade = upgrade, prepare = retryPreparation]() mutable {
                    snow_shot::platform::applyApplicationQoSToCurrentThread();
                    StartResult result;
                    if (!source && prepare) {
                        if (prepare(&result.preparedSource) != SNOW_RECORDING_RESULT_OK ||
                            !result.preparedSource) {
                            result.error = nativeError();
                            return result;
                        }
                        source = result.preparedSource;
                    }
                    if (!source && upgrade) {
                        if (snow_recording_capture_prepare_mp4_upgrade(
                                upgrade->published.get(), &upgrade->capture, upgrade->preset,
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
        openProgress();
    }
    void retain() {
        renderActivity = {};
        retained = true;
        timer.stop();
        if (failurePolicy == FailurePolicy::KeepSource && owner.release(false))
            return;
        const QPointer<RecordingRenderJob> guard(&owner);
        notify();
        // Reconcile the natural window height after adding error/source details
        // and switching footer actions. Percentage-only updates do not resize it.
        if (guard && retained && !releasing && modal) {
            modal->open();
            if (guard && modal)
                modal->present();
            if (guard && modal && owner.windowOpened)
                owner.windowOpened(modal->contentWidget()->window());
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
    void release(Outcome outcome) {
        releasing = outcome;
        auto* retiring = source;
        source = nullptr;
        cleanupFuture = runNotifying(
            cleanupCompletion,
            snow_shot::runtime::trackRuntimeWork([retiring, outcome, intermediate = !upgrade] {
                snow_shot::platform::applyApplicationQoSToCurrentThread();
                if (outcome == Outcome::UsedOriginal &&
                    snow_recording_source_verify_original(retiring) != SNOW_RECORDING_RESULT_OK)
                    return CleanupResult{nativeError(), retiring};
                if (outcome == Outcome::Discarded &&
                    snow_recording_source_discard(retiring) != SNOW_RECORDING_RESULT_OK)
                    return CleanupResult{nativeError(), retiring};
                // A published export remains successful if an external process has
                // changed or locked the intermediate. Never remove a replacement.
                if (intermediate && outcome == Outcome::Succeeded)
                    static_cast<void>(snow_recording_source_discard(retiring));
                if (retiring)
                    snow_recording_source_destroy(retiring);
                return CleanupResult{};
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
                    setError(cleanup.error,
                             upgrade ? RecordingRenderDialog::sourceChangedMessage()
                                     : QT_TRANSLATE_NOOP("RecordingRenderDialog",
                                                         "Unable to discard the source recording"));
                    retain();
                    return;
                }
                sourceLease.reset();
                const QPointer<RecordingRenderJob> guard(&owner);
                if (modal)
                    modal->close();
                if (guard && owner.finished)
                    owner.finished(*releasing);
                return;
            }
            if (terminalSucceeded) {
                release(Outcome::Succeeded);
                return;
            }
            retain();
            return;
        }
        if (startFuture.valid()) {
            if (startFuture.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready)
                return;
            auto result = startFuture.get();
            task = result.task;
            if (result.preparedSource) {
                source = result.preparedSource;
                // All further attempts must verify this same file identity.
                retryPreparation = {};
            }
            if (result.ready) {
                terminalSucceeded = !cancelRequested;
                release(cancelRequested ? Outcome::Canceled : Outcome::Succeeded);
                return;
            }
            if (!task) {
                setError(result.error,
                         QT_TRANSLATE_NOOP("RecordingRenderDialog", "Unable to start rendering"));
                retain();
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
                : upgrade ? RecordingRenderDialog::presetExportFailedMessage()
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
    PlaybackSource::Prepare retryPreparation;
    SnowRecordingRenderTask* task = nullptr;
    snow_shot::runtime::RuntimeActivityLease renderActivity;
    const bool visible;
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
    snow_shot::presentation::recording::RecordingPathLease sourceLease;
    const QString operation = QUuid::createUuid().toString(QUuid::Id128);
    QString lastError;
    const char* errorTranslation = nullptr;
    QPointer<adqt::widgets::AdModal> modal;
    RecordingRenderDialog* dialog = nullptr;
};

RecordingRenderJob::RecordingRenderJob(PlaybackSource source, bool showDialog, QScreen* screen,
                                       QObject* parent, const QRect& anchorGeometry)
    : RecordingExportTask(parent),
      m_impl(std::make_unique<Impl>(*this, showDialog, screen, anchorGeometry, std::move(source),
                                    std::nullopt)) {}
RecordingRenderJob::RecordingRenderJob(Mp4Upgrade upgrade, bool showDialog, QScreen* screen,
                                       QObject* parent, const QRect& anchorGeometry)
    : RecordingExportTask(parent),
      m_impl(std::make_unique<Impl>(*this, showDialog, screen, anchorGeometry, std::nullopt,
                                    std::move(upgrade))) {}
RecordingRenderJob::~RecordingRenderJob() {
    // Closing the modal can notify observers that inspect this job's final state.
    m_impl->shutdown();
}
void RecordingRenderJob::showQueued() {
    m_impl->resetAttempt();
    m_impl->openProgress();
}
void RecordingRenderJob::begin(bool) {
    m_impl->start();
}
void RecordingRenderJob::prepareForSessionEnd() {
    m_impl->completionEnabled = false;
    m_impl->timer.stop();
    windowOpened = {};
    changed = {};
    finished = {};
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
    if (!state().actions.testFlag(Action::Cancel))
        return false;
    if (queued) {
        queued = false;
        s.retain();
        return true;
    }
    s.cancelRequested = true;
    s.requestCancellation();
    s.notify();
    return true;
}
bool RecordingRenderJob::retry() {
    if (!state().actions.testFlag(Action::Retry))
        return false;
    start();
    return true;
}
bool RecordingRenderJob::release(bool discard) {
    if (!state().actions.testFlag(discard ? Action::Discard : Action::Keep))
        return false;
    m_impl->release(discard ? Outcome::Discarded : Outcome::Kept);
    return true;
}
bool RecordingRenderJob::useOriginalRecording() {
    if (!state().actions.testFlag(Action::Original))
        return false;
    m_impl->setError({});
    m_impl->release(Outcome::UsedOriginal);
    return true;
}
RecordingExportState RecordingRenderJob::state() const {
    const auto& s = *m_impl;
    RecordingExportState result;
    result.sourcePath = s.path;
    result.percent = s.percent;
    result.durationMs = static_cast<qint64>(s.durationMs);
    result.error = s.errorTranslation ? renderText(s.errorTranslation) : s.lastError;
    if (s.retained) {
        result.phase = Phase::Retained;
        if (!s.releasing && !s.cleanupFuture.valid()) {
            result.actions = Action::Keep;
            if (s.upgrade || s.sourceLease)
                result.actions |= Action::Retry;
            if (s.upgrade && s.source)
                result.actions |= Action::Original;
            if (!s.upgrade && s.sourceLease && s.source)
                result.actions |= Action::Discard;
        }
    } else {
        result.phase = queued              ? Phase::Queued
                       : s.cancelRequested ? Phase::Cancelling
                       : s.terminalSucceeded || s.stage == SNOW_RECORDING_RENDER_STAGE_FINALIZE
                           ? Phase::Finalizing
                       : s.stage == SNOW_RECORDING_RENDER_STAGE_RENDER ? Phase::Rendering
                                                                       : Phase::Preparing;
        if (!s.releasing && !s.cleanupFuture.valid() && !s.cancelRequested)
            result.actions = Action::Cancel;
    }
    if (!s.completionEnabled)
        result.actions = {};
    return result;
}
