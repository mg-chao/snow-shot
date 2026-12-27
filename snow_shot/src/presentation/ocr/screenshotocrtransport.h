#pragma once

#include "snow_draw_qt/snow_canvas_image.h"
#include "screenshotocrprotocol.h"
#include "screenshotocrtransferbuffer.h"
#include "snow_shot/presentation/screenshotocrassets.h"
#include "snow_shot/diagnostics/diagnostics.h"
#include "snow_shot/diagnostics/processdiagnostics.h"
#include "snow_shot/runtime/runtimeactivitytracker.h"
#include <QElapsedTimer>
#include <QFileInfo>
#include <QImage>
#include <QJsonDocument>
#include <QObject>
#include <QMetaObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryFile>
#include <QTimer>
#include <atomic>
#include <functional>
#include <limits>
#include <memory>

namespace snow_shot::ocr {
using namespace protocol;

namespace transport_detail {
// Populate the private slot without publishing Ready. The process notification
// and release fence remain in submit(), after every pixel and header field fits.
inline bool copyImageToTransferSlot(const QImage& image, uchar* header, qsizetype capacity,
                                    quint64 sequence) {
    if (header == nullptr || capacity < kSlotHeaderBytes)
        return false;
    writeU32(header + kSlotStateOffset, kSlotFree);
    if (image.isNull())
        return false;
    const quint64 stride = static_cast<quint64>(image.width()) * 4;
    const quint64 bytes = stride * static_cast<quint64>(image.height());
    if (stride > std::numeric_limits<quint32>::max() ||
        bytes > std::numeric_limits<quint32>::max() ||
        bytes > static_cast<quint64>(capacity - kSlotHeaderBytes))
        return false;
    if (!snowCanvasCopyRgba8888Rows(image, 0, image.height(), header + kSlotHeaderBytes,
                                    capacity - kSlotHeaderBytes, static_cast<qsizetype>(stride)))
        return false;
    writeU64(header + kSlotSequenceOffset, sequence);
    writeU32(header + kSlotWidthOffset, static_cast<quint32>(image.width()));
    writeU32(header + kSlotHeightOffset, static_cast<quint32>(image.height()));
    writeU32(header + kSlotStrideOffset, static_cast<quint32>(stride));
    writeU32(header + kSlotBytesOffset, static_cast<quint32>(bytes));
    writeU32(header + kSlotMagicOffset, kSlotMagic);
    return true;
}
} // namespace transport_detail

// Private transport: every method and all Qt/file objects belong to its I/O thread.
// The service retains scheduling and receiver ownership on the application thread.
class ScreenshotOcrTransport final : public QObject {
  public:
    enum class StopReason { None, Cancelled, Shutdown, Failure };

    struct Exit {
        int code;
        diagnostics::ChildExit reason;
    };

    struct Callbacks {
        std::function<void(qint64)> started;
        std::function<void(QByteArray)> output;
        std::function<void(Exit)> finished;
        std::function<void(QString, QString, QJsonObject)> failed;
    };

    ScreenshotOcrTransport(QObject* receiver, Callbacks callbacks)
        : m_receiver(receiver), m_callbacks(std::move(callbacks)) {}

    ~ScreenshotOcrTransport() override {
        const auto activity = snow_shot::runtime::RuntimeActivityTracker::shared().acquire();
        if (m_process != nullptr) {
            m_process->disconnect(this);
            if (m_process->state() != QProcess::NotRunning) {
                killProcess();
                const bool finished =
                    m_process->waitForFinished(1000) || m_process->state() == QProcess::NotRunning;
                relayStderr(true);
                if (finished && m_childPid > 0) {
                    recordExit(m_process->exitCode(), m_process->exitStatus());
                } else if (!finished) {
                    auto fields = processFields();
                    fields.insert(QStringLiteral("stage"), QStringLiteral("shutdown_timeout"));
                    snow_shot::diagnostics::logEvent(QStringLiteral("snow_shot.ocr"),
                                                     QStringLiteral("ocr.process_failed"), fields,
                                                     QtWarningMsg);
                }
            }
        }
        releaseBuffer();
    }

    void start(const ScreenshotOcrResolvedAssets& assets, QProcessEnvironment environment) {
        m_process = std::make_unique<QProcess>();
        m_runtimeVersion = assets.runtimeVersion;
        m_elapsed.start();
        connect(m_process.get(), &QProcess::started, this, [this]() {
            m_childPid = m_process->processId();
            auto fields = processFields();
            fields.insert(QStringLiteral("slot_count"), 0);
            fields.insert(QStringLiteral("shared_memory_bytes"), 0);
            snow_shot::diagnostics::logEvent(QStringLiteral("snow_shot.ocr"),
                                             QStringLiteral("ocr.process_started"), fields);
            post(m_callbacks.started, m_childPid);
            send(makeFrame(kHello, 0, {}));
        });
        connect(m_process.get(), &QProcess::readyReadStandardOutput, this,
                [this]() { post(m_callbacks.output, m_process->readAllStandardOutput()); });
        connect(m_process.get(), &QProcess::readyReadStandardError, this,
                [this]() { relayStderr(); });
        connect(
            m_process.get(), &QProcess::errorOccurred, this,
            [this, program = assets.processPath,
             directory = assets.runtimeDirectory](QProcess::ProcessError error) {
                if (error == QProcess::FailedToStart) {
                    reportFailure(QStringLiteral("start_failed"), m_process->errorString(),
                                  {{QStringLiteral("program"), program},
                                   {QStringLiteral("working_directory"), directory},
                                   {QStringLiteral("program_exists"), QFileInfo(program).isFile()},
                                   {QStringLiteral("working_directory_exists"),
                                    QFileInfo(directory).isDir()}});
                } else if (m_process->state() == QProcess::Running &&
                           (error == QProcess::ReadError || error == QProcess::WriteError)) {
                    reportPipeFailure(error == QProcess::ReadError ? QStringLiteral("read_error")
                                                                   : QStringLiteral("write_error"),
                                      m_process->errorString());
                }
            });
        connect(m_process.get(), qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
                [this](int code, QProcess::ExitStatus status) {
                    relayStderr(true);
                    const auto exit = recordExit(code, status);
                    post(m_callbacks.output, m_process->readAllStandardOutput());
                    post(m_callbacks.finished, exit);
                });
        m_process->setWorkingDirectory(assets.runtimeDirectory);
#ifdef Q_OS_MACOS
        // libmalloc reads this setting before main(). Scope it to the OCR child so a
        // resident worker returns freed large inference buffers after releasing its session.
        const auto largeCache = QStringLiteral("MallocLargeCache");
        if (!environment.contains(largeCache))
            environment.insert(largeCache, QStringLiteral("0"));
#endif
        m_process->setProcessEnvironment(environment);
        m_process->start(assets.processPath);
    }

    void allocateBuffer(qsizetype bytes, quint64 generation) {
        if (!m_buffer.allocate(bytes, generation)) {
            reportFailure(QStringLiteral("shared_memory"));
            return;
        }
        QByteArray payload;
        appendString(payload, m_buffer.path());
        appendU64(payload, static_cast<quint64>(bytes));
        send(makeFrame(kAttachBuffer, generation, payload));
    }

    void releaseBuffer() {
        m_buffer.release();
    }

    void submit(QImage image, quint64 sequence, quint64 token) {
        if (m_process == nullptr || m_process->state() != QProcess::Running)
            return;
        uchar* header = m_buffer.data();
        if (!transport_detail::copyImageToTransferSlot(image, header, m_buffer.capacity(),
                                                       sequence)) {
            reportFailure(QStringLiteral("image_transfer"));
            return;
        }
        const quint32 stride = static_cast<quint32>(image.width()) * 4;
        QByteArray payload;
        appendU64(payload, m_buffer.generation());
        appendU32(payload, static_cast<quint32>(image.width()));
        appendU32(payload, static_cast<quint32>(image.height()));
        appendU32(payload, stride);
        appendU64(payload, sequence);
        std::atomic_thread_fence(std::memory_order_release);
        writeU32(header + kSlotStateOffset, kSlotReady);
        send(makeFrame(kSubmit, token, payload));
    }

    void send(const QByteArray& frame) {
        if (m_process != nullptr && m_process->state() == QProcess::Running &&
            m_process->write(frame) != frame.size()) {
            reportPipeFailure(QStringLiteral("write_error"), m_process->errorString());
        }
    }

    // The owner can request retirement before the I/O thread processes its final callbacks.
    void requestStop(StopReason reason) {
        auto previous = StopReason::None;
        m_stopReason.compare_exchange_strong(previous, reason);
    }

    void stop(bool force) {
        if (m_process == nullptr || m_process->state() == QProcess::NotRunning)
            return;
        if (force) {
            killProcess();
        } else {
            send(makeFrame(kShutdown, 0));
            m_process->closeWriteChannel();
            QTimer::singleShot(1000, this, [this]() { stop(true); });
        }
    }

  private:
    void killProcess() {
        m_killRequested = true;
        m_process->kill();
    }

    QJsonObject processFields() const {
        return {{QStringLiteral("child_pid"), m_childPid},
                {QStringLiteral("version"), m_runtimeVersion},
                {QStringLiteral("duration_ms"), m_elapsed.elapsed()}};
    }

    void reportFailure(const QString& stage, const QString& error = {}, QJsonObject fields = {}) {
        post(m_callbacks.failed, stage, error, fields);
    }

    void reportPipeFailure(const QString& stage, const QString& error) {
        if (m_pipeFailurePending)
            return;
        m_pipeFailurePending = true;
        // A dying child can close its pipes just before QProcess observes the exit.
        QTimer::singleShot(100, this, [this, stage, error] {
            if (m_process->state() == QProcess::Running && m_fatalReason.isEmpty())
                reportFailure(stage, error);
        });
    }

    Exit recordExit(int code, QProcess::ExitStatus status) {
        const auto exit =
            diagnostics::classifyChildExit(code, status, m_fatalReason, {.kill = m_killRequested});
        const auto reason = m_stopReason.load();
        QString reasonName;
        switch (reason) {
        case StopReason::None:
            break;
        case StopReason::Cancelled:
            reasonName = QStringLiteral("cancelled");
            break;
        case StopReason::Shutdown:
            reasonName = QStringLiteral("shutdown");
            break;
        case StopReason::Failure:
            reasonName = QStringLiteral("failure_cleanup");
            break;
        }
        auto fields = diagnostics::childExitFields(code, status, processFields());
        if (!reasonName.isEmpty())
            fields.insert(QStringLiteral("reason"), reasonName);
        if (!m_fatalReason.isEmpty())
            fields.insert(QStringLiteral("reason"), m_fatalReason);

        QtMsgType level = QtWarningMsg;
        QString outcome = code == 0 ? QStringLiteral("unexpected_exit") : QStringLiteral("failed");
        if (exit == diagnostics::ChildExit::Crash || exit == diagnostics::ChildExit::Terminated) {
            outcome = exit == diagnostics::ChildExit::Terminated ? QStringLiteral("terminated")
                                                                 : QStringLiteral("crashed");
            level = QtCriticalMsg;
        } else if ((reason == StopReason::Cancelled || reason == StopReason::Shutdown) &&
                   (exit == diagnostics::ChildExit::StoppedByParent ||
                    exit == diagnostics::ChildExit::Clean)) {
            outcome = reasonName;
            level = QtInfoMsg;
        } else if (reason == StopReason::Failure) {
            outcome = QStringLiteral("failed");
        }
        fields.insert(QStringLiteral("outcome"), outcome);
        snow_shot::diagnostics::logEvent(QStringLiteral("snow_shot.ocr"),
                                         QStringLiteral("ocr.process_exit"), fields, level);
        if (level != QtInfoMsg)
            snow_shot::diagnostics::DiagnosticsService::instance().requestMaintenance();
        return {code, exit};
    }

    void relayStderr(bool flush = false) {
        m_stderrLines.consume(m_process->readAllStandardError(), flush,
                              [this](const QByteArray& line, bool oversized) {
                                  if (oversized)
                                      diagnostics::logEvent(QStringLiteral("snow_shot.ocr"),
                                                            QStringLiteral("ocr.stderr_oversized"),
                                                            processFields(), QtWarningMsg);
                                  else
                                      recordStderr(line);
                              });
    }

    void recordStderr(const QByteArray& line) {
        const QString message = QString::fromUtf8(line).trimmed();
        if (message.isEmpty())
            return;
        QJsonObject fields{{QStringLiteral("child_pid"), m_childPid}};
        const auto category = QStringLiteral("snow_shot.ocr");
        auto& logger = diagnostics::DiagnosticsService::instance();
        if (const auto status = diagnostics::childCrashRegistrationStatus(message);
            !status.isEmpty()) {
            fields.insert(QStringLiteral("status"), status.toString());
            logger.record(status == u"registered" ? QtInfoMsg : QtWarningMsg, category,
                          QStringLiteral("ocr.crash_capture"), {}, fields);
            return;
        }
        if (const auto reason = diagnostics::childFatalReason(message); !reason.isEmpty()) {
            m_fatalReason = reason.toString();
            fields.insert(QStringLiteral("reason"), m_fatalReason);
            logger.record(QtCriticalMsg, category, QStringLiteral("ocr.process_fatal"), {}, fields);
            return;
        }
        const auto structured = QJsonDocument::fromJson(line).object();
        const auto event = structured.value(QStringLiteral("event")).toString();
        // The published Windows 1.5.9 worker also logs ocr.paragraph_started.
        // These events describe the worker for diagnostics only.
        const bool workerEvent = event == u"ocr.worker_finished" || event == u"ocr.engine_ready" ||
                                 event == u"ocr.gpu_initialization" ||
                                 event == u"ocr.gpu_fallback" || event == u"ocr.paragraph_started";
        if (workerEvent) {
            fields = structured.value(QStringLiteral("fields")).toObject();
            fields.insert(QStringLiteral("child_pid"), m_childPid);
        }
        const auto outcome = fields.value(QStringLiteral("outcome")).toString();
        const bool info = workerEvent && (outcome == u"succeeded" || outcome == u"started" ||
                                          outcome == u"cancelled");
        logger.record(
            info ? QtInfoMsg : QtWarningMsg, category,
            workerEvent ? event : QStringLiteral("ocr.stderr"),
            workerEvent ? structured.value(QStringLiteral("message")).toString() : message, fields);
    }

    template <typename Callback, typename... Args> void post(Callback callback, Args... args) {
        QMetaObject::invokeMethod(m_receiver,
                                  snow_shot::runtime::trackRuntimeWork(
                                      [callback, args...]() mutable { callback(args...); }),
                                  Qt::QueuedConnection);
    }
    QObject* m_receiver;
    Callbacks m_callbacks;
    std::unique_ptr<QProcess> m_process;
    QElapsedTimer m_elapsed;
    QString m_runtimeVersion;
    qint64 m_childPid = 0;
    diagnostics::ChildDiagnosticLines m_stderrLines;
    std::atomic<StopReason> m_stopReason = StopReason::None;
    QString m_fatalReason;
    bool m_killRequested = false;
    bool m_pipeFailurePending = false;
    ScreenshotOcrTransferBuffer m_buffer;
};

} // namespace snow_shot::ocr
