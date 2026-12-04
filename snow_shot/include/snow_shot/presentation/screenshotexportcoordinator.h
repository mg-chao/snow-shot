#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTEXPORTCOORDINATOR_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTEXPORTCOORDINATOR_H

#include "snow_shot/presentation/screenshotclipboardservice.h"

#include <QImage>
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QQueue>
#include <QString>

#include <atomic>
#include <functional>
#include <memory>

class QFile;

enum class ScreenshotExportFailureStage {
    None,
    Queue,
    Cancelled,
    Source,
    Render,
    File,
    Clipboard,
    Internal,
};

struct ScreenshotExportTaskResult final {
    ScreenshotExportFailureStage failureStage = ScreenshotExportFailureStage::None;
    QString error;
    QImage image;
    QString savedPath;
    std::shared_ptr<ScreenshotClipboardPayload> clipboardPayload;
    QByteArray encodedSha256;
    qint64 encodedByteCount = -1;
    std::shared_ptr<QFile> reader{};
    quint64 nextFilenameSuffix = 0;

    [[nodiscard]] bool succeeded() const {
        return failureStage == ScreenshotExportFailureStage::None && error.isEmpty();
    }

    [[nodiscard]] static ScreenshotExportTaskResult failure(ScreenshotExportFailureStage stage,
                                                            QString errorMessage);
};

class ScreenshotExportCancellation final {
  public:
    [[nodiscard]] bool isCancellationRequested() const;
    // For work whose size is discovered during loading. On false, return before publishing
    // output. If bytes were unavailable, the coordinator retries from the beginning with that
    // admission. Work using this check must keep its inputs intact across attempts.
    [[nodiscard]] bool reserveWorkingBytes(qint64 bytes) const;

  private:
    friend class ScreenshotExportCoordinator;
    ScreenshotExportCancellation(std::shared_ptr<std::atomic_bool> cancelled,
                                 std::function<bool(qint64)> reserve);
    std::shared_ptr<std::atomic_bool> m_cancelled;
    std::function<bool(qint64)> m_reserve;
};

class ScreenshotExportJobHandle final {
  public:
    ScreenshotExportJobHandle() = default;

    // Handles may be copied, observed, cancelled and promoted from any thread. Cancellation
    // retires queued work; active work keeps its admission and captured resource owners until
    // it returns. It never joins the worker.
    void cancel() const;
    // Raise queued work without submitting a second job or interrupting a running worker.
    void promoteToForeground() const;
    [[nodiscard]] bool isValid() const;
    [[nodiscard]] bool isCancellationRequested() const;

  private:
    friend class ScreenshotExportCoordinator;
    ScreenshotExportJobHandle(std::shared_ptr<std::atomic_bool> cancelled,
                              std::function<void()> cancelQueued,
                              std::function<void()> promoteQueued);
    std::shared_ptr<std::atomic_bool> m_cancelled;
    std::function<void()> m_cancelQueued;
    std::function<void()> m_promoteQueued;
};

class ScreenshotExportQueue;

// GUI-thread owner: construct, submit, register queues, shut down and destroy here. Worker
// execution and handle cancellation are synchronized separately; that does not make the
// GUI-owned queue registry available to arbitrary threads. Do not move QObject affinity.
class ScreenshotExportCoordinator final : public QObject {
  public:
    enum class Priority { Background, Foreground };
    using Work = std::function<ScreenshotExportTaskResult(const ScreenshotExportCancellation&)>;
    using Completion = std::function<void(ScreenshotExportTaskResult)>;

    explicit ScreenshotExportCoordinator(QObject* parent = nullptr);
    // The deadline bounds how long shutdown() waits for workers that ignore
    // their cancellation tokens; tests shrink it to exercise abandonment.
    ScreenshotExportCoordinator(int shutdownTimeoutMilliseconds, QObject* parent = nullptr);
    ScreenshotExportCoordinator(int shutdownTimeoutMilliseconds, qint64 maximumWorkingBytes,
                                QObject* parent = nullptr);
    ~ScreenshotExportCoordinator() override;

    // First access constructs the shared owner on the GUI thread. Later worker-side access
    // is limited to the synchronized observations below, not submission or shutdown.
    [[nodiscard]] static ScreenshotExportCoordinator& shared();
    // Invalid handle: rejected, no callback. Accepted work runs off the GUI thread and its
    // completion is queued to this coordinator's GUI thread if the receiver is still alive.
    // Receiver is a lifetime guard, not the completion's dispatch thread. Freeze GUI inputs
    // before submission; cancellation/receiver destruction cannot release worker owners early.
    [[nodiscard]] ScreenshotExportJobHandle submit(QObject* receiver, Priority priority, Work work,
                                                   Completion completion,
                                                   qint64 estimatedWorkingBytes = 0);
    // Estimates bound concurrent scratch/output preparation, separately from cached or externally
    // owned results. A job larger than the budget runs alone so existing large exports still work.
    // These three observations are synchronized and may also be used by worker instrumentation.
    [[nodiscard]] qint64 activeWorkingBytes() const;
    [[nodiscard]] int pendingJobCount() const;
    [[nodiscard]] bool acceptingSubmissions() const;
    void shutdown();

  private:
    friend class ScreenshotExportQueue;
    void assertOwnerThread() const;
    void dispatchQueues();
    struct Impl;
    std::shared_ptr<Impl> m_impl;
};

// GUI-thread FIFO admission. Use one concurrent job when results must be delivered in order.
// The remaining work waits for capacity without decoding images.
// cancel(), destruction and coordinator shutdown discard pending work and completions.
class ScreenshotExportQueue final : public QObject {
  public:
    explicit ScreenshotExportQueue(ScreenshotExportCoordinator& coordinator,
                                   QObject* parent = nullptr, int maximumConcurrentJobs = 2);
    ~ScreenshotExportQueue() override;
    [[nodiscard]] bool enqueue(ScreenshotExportCoordinator::Priority priority,
                               ScreenshotExportCoordinator::Work work,
                               ScreenshotExportCoordinator::Completion completion,
                               qint64 estimatedWorkingBytes = 0);
    void cancel();
    [[nodiscard]] bool active() const;

  private:
    friend class ScreenshotExportCoordinator;
    void dispatch();
    struct Request {
        ScreenshotExportCoordinator::Priority priority;
        ScreenshotExportCoordinator::Work work;
        ScreenshotExportCoordinator::Completion completion;
        qint64 estimatedWorkingBytes = 0;
    };
    QPointer<ScreenshotExportCoordinator> m_coordinator;
    const int m_maximumConcurrentJobs;
    QQueue<Request> m_requests;
    QHash<quint64, ScreenshotExportJobHandle> m_jobs;
    quint64 m_generation = 0;
    quint64 m_nextId = 0;
};

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTEXPORTCOORDINATOR_H
