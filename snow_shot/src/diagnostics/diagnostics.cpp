#include "snow_shot/app/edition.h"
#include "snow_shot/platform/applicationqos.h"
#include "snow_shot/diagnostics/diagnostics.h"
#include "snow_shot/runtime/runtimeactivitytracker.h"
#include "diagnosticsbridge.h"
#include "diagnosticqueue.h"
#include "diagnosticrecord.h"
#include "diagnosticstorage.h"
#include "snow_shot/platform/minizippath.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLockFile>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScopedValueRollback>
#include <QSet>
#include <QSysInfo>
#include <QTimeZone>
#include <QUuid>
#include <QScopeGuard>

#include <mz.h>
#include <mz_strm.h>
#include <mz_zip.h>
#include <mz_zip_rw.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#ifdef Q_OS_WIN
#include <Windows.h>
#include "windowssession.h"
#include "windowsevents.h"
#include <QJsonArray>
#endif

namespace snow_shot::diagnostics {
namespace {
using detail::Artifact;
using detail::CrashReportScan;
using detail::kRecordLimit;
using detail::linked;
using detail::prepareDirectory;
using detail::safePath;
using detail::SteadyClock;
using detail::StorageUsage;
using detail::TaskOrigin;
using Task = detail::DiagnosticTask;
std::mutex handlerMutex;
DiagnosticsService* installedService = nullptr;
QtMessageHandler previousHandler = nullptr;
bool consoleOutput = true;
thread_local bool insideHandler = false;
thread_local bool insideRecord = false;
QDateTime recordTime(const QJsonObject& record) {
    if (const qint64 seconds = record.value(QStringLiteral("time_unix")).toInteger();
        seconds > 0 && seconds <= std::numeric_limits<qint64>::max() / 1000 &&
        record.value(QStringLiteral("event")).toString().startsWith(u"posix.signal."))
        return QDateTime::fromSecsSinceEpoch(seconds, QTimeZone::UTC);
    return QDateTime::fromString(record.value(QStringLiteral("time")).toString(), Qt::ISODate);
}

bool validRecoveryEvent(const QString& event) {
    static const QRegularExpression eventId(QStringLiteral("\\A[a-zA-Z0-9_.-]{1,128}\\z"));
    return eventId.match(event).hasMatch();
}

QJsonObject lastCompleteEvent(const QString& path, const QString& session, bool fatalOnly = false) {
    if (linked(path))
        return {};
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    // A hard stop can leave one partial record after the last complete JSON line.
    const qint64 readLimit = fatalOnly ? 96 * 1024 : 2 * kRecordLimit;
    const qint64 start = std::max<qint64>(0, file.size() - readLimit);
    if (!file.seek(start))
        return {};
    const auto lines = file.read(readLimit).split('\n');
    for (qsizetype i = lines.size() - 2; i >= (start ? 1 : 0); --i) {
        const auto record = QJsonDocument::fromJson(lines[i]).object();
        const auto event = record.value(QStringLiteral("event")).toString();
        const bool signalRecord = fatalOnly && record.contains(QStringLiteral("time_unix")) &&
                                  event.startsWith(u"posix.signal.");
        if ((!signalRecord && record.value(QStringLiteral("session")).toString() != session) ||
            (fatalOnly && record.value(QStringLiteral("level")) != QStringLiteral("FATAL")))
            continue;
        const auto time = recordTime(record);
        const auto pid = record.value(QStringLiteral("pid")).toInteger();
        if (time.isValid() && pid > 0 && validRecoveryEvent(event)) {
            return {{QStringLiteral("previous_pid"), pid},
                    {QStringLiteral("last_event"), event},
                    {QStringLiteral("last_event_time"), time.toString(Qt::ISODateWithMs)}};
        }
    }
    return {};
}

QJsonObject readRecoveryMarker(const QString& path) {
    QFile marker(path);
    if (!marker.open(QIODevice::ReadOnly))
        return {};
    QJsonObject fields;
    const auto started =
        QDateTime::fromString(QString::fromUtf8(marker.readLine(64).trimmed()), Qt::ISODate);
    if (started.isValid())
        fields.insert(QStringLiteral("previous_started"), started.toString(Qt::ISODateWithMs));
    bool ok = false;
    const qint64 pid = marker.readLine(24).trimmed().toLongLong(&ok);
    if (ok && pid > 0)
        fields.insert(QStringLiteral("previous_pid"), pid);

    // Older markers contain just the start time and, optionally, the PID.
    const auto saved = QJsonDocument::fromJson(marker.readLine(1024)).object();
    const auto addEvent = [&](const QString& eventKey, const QString& timeKey) {
        const auto event = saved.value(eventKey).toString();
        const auto time = QDateTime::fromString(saved.value(timeKey).toString(), Qt::ISODate);
        if (validRecoveryEvent(event) && time.isValid()) {
            fields.insert(eventKey, event);
            fields.insert(timeKey, time.toString(Qt::ISODateWithMs));
        }
    };
    addEvent(QStringLiteral("last_event"), QStringLiteral("last_event_time"));
    addEvent(QStringLiteral("last_fatal_event"), QStringLiteral("last_fatal_time"));
    return fields;
}

bool saveRecoveryMarker(const QString& path, const QJsonObject& fields, QJsonObject events) {
    if (!safePath(path))
        return false;
    events.remove(QStringLiteral("previous_pid"));
    const QByteArray contents =
        fields.value(QStringLiteral("previous_started")).toString().toUtf8() + '\n' +
        QByteArray::number(fields.value(QStringLiteral("previous_pid")).toInteger()) + '\n' +
        QJsonDocument(events).toJson(QJsonDocument::Compact) + '\n';
    QSaveFile marker(path);
    return marker.open(QIODevice::WriteOnly) && marker.write(contents) == contents.size() &&
           marker.commit();
}

struct RecoveryEvidence {
    QMap<quint64, QString> segments;
    QJsonObject fatal;
    QDateTime fatalTime;
    QString fatalPath;

    QJsonObject context(const QString& session, QStringList& sources) const {
        QJsonObject fields;
        // Parts increase throughout a session, including across midnight and clock changes.
        for (auto it = segments.cend(); it != segments.cbegin();) {
            const QString& path = (--it).value();
            fields = lastCompleteEvent(path, session);
            if (!fields.isEmpty()) {
                sources.append(path);
                break;
            }
        }
        if (!fatal.isEmpty()) {
            fields.insert(QStringLiteral("previous_pid"),
                          fatal.value(QStringLiteral("previous_pid")));
            fields.insert(QStringLiteral("last_fatal_event"),
                          fatal.value(QStringLiteral("last_event")));
            fields.insert(QStringLiteral("last_fatal_time"),
                          fatal.value(QStringLiteral("last_event_time")));
            sources.append(fatalPath);
        }
        return fields;
    }
};

// Enumerate each day once, regardless of how many stale markers a launch discovers.
void findRecoveryEvidence(const QDir& root, QHash<QString, RecoveryEvidence>& sessions) {
    static const QRegularExpression segmentName(
        QStringLiteral("^snow-shot-([a-f0-9]{32})-([0-9]{6,})\\.log$"));
    static const QRegularExpression emergencyName(
        QStringLiteral("^emergency-([a-f0-9]{32})\\.log$"));
    for (const auto& day : root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden)) {
        if (QDate::fromString(day.fileName(), Qt::ISODate).toString(Qt::ISODate) !=
                day.fileName() ||
            linked(day.absoluteFilePath()))
            continue;
        for (const auto& file :
             QDir(day.absoluteFilePath())
                 .entryInfoList({QStringLiteral("*.log")}, QDir::Files | QDir::Hidden)) {
            const auto segment = segmentName.match(file.fileName());
            if (segment.hasMatch()) {
                const auto entry = sessions.find(segment.captured(1));
                bool ok = false;
                const auto part = segment.captured(2).toULongLong(&ok);
                if (entry != sessions.end() && ok)
                    entry->segments.insert(part, file.absoluteFilePath());
                continue;
            }
            const auto emergency = emergencyName.match(file.fileName());
            if (!emergency.hasMatch())
                continue;
            const auto entry = sessions.find(emergency.captured(1));
            if (entry == sessions.end())
                continue;
            const auto fatal = lastCompleteEvent(file.absoluteFilePath(), entry.key(), true);
            const auto time = QDateTime::fromString(
                fatal.value(QStringLiteral("last_event_time")).toString(), Qt::ISODate);
            if (time.isValid() && (!entry->fatalTime.isValid() || time > entry->fatalTime)) {
                entry->fatal = fatal;
                entry->fatalTime = time;
                entry->fatalPath = file.absoluteFilePath();
            }
        }
    }
}

[[noreturn]] void qtFatal(const char* event, const QMessageLogContext& context) noexcept {
    // The Qt message may include user data. Preserve the call site without entering the logger.
    const char* basename = context.file;
    if (context.file) {
        for (auto* character = context.file; *character; ++character) {
            if (*character == '/' || *character == '\\')
                basename = character + 1;
        }
    }
    std::array<char, 512> location{};
    const int length = std::snprintf(location.data(), location.size(), "%s %.400s:%d", event,
                                     basename ? basename : "unknown", context.line);
    snow_diag_qt_fatal(event, location.data(), length > 0 ? static_cast<size_t>(length) : 0);
    std::_Exit(3);
}

#ifdef Q_OS_WIN
std::atomic<LPTOP_LEVEL_EXCEPTION_FILTER> previousExceptionFilter{nullptr};

LONG WINAPI recordUnhandledException(EXCEPTION_POINTERS* pointers) {
    static thread_local bool handling = false;
    if (handling)
        return EXCEPTION_CONTINUE_SEARCH;
    handling = true;
    if (pointers && pointers->ExceptionRecord) {
        const DWORD code = pointers->ExceptionRecord->ExceptionCode;
        // A worker thread may have no reserved stack for the emergency writer.
        if (code != EXCEPTION_STACK_OVERFLOW) {
            char event[32]{};
            std::snprintf(event, sizeof(event), "windows.exception.%08lx", code);
            snow_diag_fatal(event);
        }
    }
    const auto previous = previousExceptionFilter.load();
    const LONG result = previous ? previous(pointers) : EXCEPTION_CONTINUE_SEARCH;
    handling = false;
    return result;
}

void installExceptionFallback() {
    // Crashpad installs its filter when started. Record the exception before handing it off,
    // so a failed capture still leaves evidence. Reinitialization can find our own filter.
    const auto previous = SetUnhandledExceptionFilter(recordUnhandledException);
    if (previous != recordUnhandledException)
        previousExceptionFilter.store(previous);
}
#endif

void messageHandler(QtMsgType type, const QMessageLogContext& context, const QString& message) {
    if (type == QtFatalMsg)
        qtFatal("qt.fatal", context);
    if (insideHandler) {
        constexpr char failure[] = "{\"level\":\"ERROR\",\"event\":\"logger.reentrant\"}\n";
        snow_diag_emergency(failure, sizeof(failure) - 1);
        return;
    }
    if (insideRecord)
        return;
    const QScopedValueRollback guard(insideHandler, true);
    try {
        std::lock_guard<std::mutex> lock(handlerMutex);
        if (installedService &&
            installedService->record(type, QString::fromUtf8(context.category),
                                     QStringLiteral("qt.message"), message, {},
                                     context) == DiagnosticsService::ConsoleAction::Suppress)
            return;
        if (consoleOutput) {
            if (previousHandler != nullptr) {
                previousHandler(type, context, message);
            } else {
                const QByteArray output = qFormatLogMessage(type, context, message).toUtf8();
                std::fwrite(output.constData(), 1, static_cast<size_t>(output.size()), stderr);
                std::fputc('\n', stderr);
#ifdef Q_OS_WIN
                OutputDebugStringW(reinterpret_cast<LPCWSTR>((message + u'\n').utf16()));
#endif
            }
        }
    } catch (...) {
    }
}

} // namespace

struct DiagnosticsStartup::Data {
    DiagnosticsOptions options;
    DiagnosticsStatus state;
    QDateTime lastWallTime;
    SteadyClock::time_point lastClockSample;
    QStringList roots;
    QStringList crashDatabases;
    QString captureDatabase;
    QString pipe;
    QString collectorError;
    QString emergencyPath;
    QString markerPath;

    QDateTime currentTime() const {
        // A clock that logs must not enqueue another record on every writer wake-up.
        const QScopedValueRollback guard(insideRecord, true);
        return options.clock();
    }

#ifdef Q_OS_WIN
    QString checkpointPath;
    QJsonObject checkpoint;

    void persistCheckpoint() const {
        if (!checkpointPath.isEmpty() && safePath(checkpointPath))
            saveSessionCheckpoint(checkpointPath, checkpoint);
    }

    void completeCheckpoint() {
        if (checkpointPath.isEmpty())
            return;
        checkpoint.insert(QStringLiteral("shutdown_completed"), true);
        checkpoint.insert(QStringLiteral("session_ended"),
                          currentTime().toUTC().toString(Qt::ISODateWithMs));
        persistCheckpoint();
    }
#endif
    std::unique_ptr<QLockFile> sessionLock;
    std::unique_ptr<QLockFile> emergencyLock;
    QDate emergencyDate;
    std::shared_ptr<CrashCollector> collector;
    bool earlyHandler = false;

    void rotateEmergency(const QDate& date) {
        if (!options.installMessageHandler || emergencyDate == date)
            return;
        const QString directory = QDir(state.directory).filePath(date.toString(Qt::ISODate));
        if (!prepareDirectory(directory))
            return;
        const QString path =
            QDir(directory).filePath(QStringLiteral("emergency-%1.log").arg(state.sessionId));
        auto lock = std::make_unique<QLockFile>(path + QStringLiteral(".lock"));
        lock->setStaleLockTime(0);
        if (!safePath(path) || !lock->tryLock(0))
            return;
        snow_diag_open_emergency(path.toUtf8().constData());
        emergencyLock = std::move(lock);
        emergencyPath = path;
        emergencyDate = date;
    }
};

struct DiagnosticsService::Impl : DiagnosticsStartup::Data {
    explicit Impl(DiagnosticsService& service, Data setup = {})
        : Data(std::move(setup)), owner(service) {}
    // Only records originating from this session's own worker are terminal.
    static inline thread_local Impl* currentWriter = nullptr;
    struct ExportRequest {
        explicit ExportRequest(std::optional<QDate> day) : date(day) {}
        std::optional<QDate> date;
        std::promise<LogExportResult> completion;
        runtime::RuntimeActivityLease activity;
#ifdef Q_OS_WIN
        QDateTime from;
        QDateTime until;
        QJsonObject windowsEvents;
#endif
    };
    DiagnosticsService& owner;
    mutable std::mutex stateMutex;
    // A temporary segment error must not overwrite an outstanding collector or storage error.
    QString segmentError;
    std::unique_ptr<QLockFile> outputLock;
    std::unique_ptr<QLockFile> snapshotLock;
    QSet<QString> reportedCrashes;
    QFile output;
    detail::DiagnosticsStorage storage{
        options,
        {state.directory, state.sessionId, roots, crashDatabases, captureDatabase},
        collector,
        output};
    QDate outputDate;
    quint64 part = 0;
    std::mutex mutex;
#ifdef Q_OS_WIN
    std::shared_ptr<ExportRequest> collectingEvents;
#endif
    std::condition_variable wake;
    detail::DiagnosticQueue queue{options.queueBytes, options.queueRecords};
    detail::MessageBursts messageBursts;
    detail::DiagnosticRecordEncoder encoder{state.sessionId};
    quint64 pendingDrops = 0;
    bool stopping = false;
    bool running = false;
    bool deferDropReport = false;
    bool cleanupFailed = false;
    SteadyClock::time_point retryReservationAt{};
    qint64 segmentSize = 0;
    bool ownsHandler = false;
    bool maintenancePending = false;
    bool writeFailed = false;
    SteadyClock::time_point lastFlush;
    std::thread worker;
    SteadyClock::time_point nextMaintenance;
    StorageUsage usage;

    void notify() {
        emit owner.statusChanged();
    }
    void fail(const QString& error) {
        bool changed = false;
        {
            std::lock_guard<std::mutex> lock(stateMutex);
            changed = state.lastError != error;
            state.lastError = error;
        }
        if (changed)
            notify();
    }
    void recoverSessions() {
        static const QRegularExpression name(QStringLiteral("^session-([a-f0-9]{32})\\.open$"));
        struct Recovery {
            QString session;
            QString marker;
            std::unique_ptr<QLockFile> lock;
            QJsonObject fields;
            QStringList protectedSources;
        };
        std::vector<Recovery> pending;
        for (const QString& root : roots) {
            if (!safePath(root))
                continue;
            QHash<QString, RecoveryEvidence> evidence;
            const auto first = pending.size();
            for (const auto& file : QDir(root).entryInfoList({QStringLiteral("session-*.open")},
                                                             QDir::Files | QDir::Hidden)) {
                const auto match = name.match(file.fileName());
                if (!match.hasMatch() || !safePath(file.absoluteFilePath()))
                    continue;
                const QString previous = match.captured(1);
                const QString lockPath =
                    QDir(root).filePath(QStringLiteral("session-%1.lock").arg(previous));
                if (previous == state.sessionId || !safePath(lockPath))
                    continue;
                auto lock = std::make_unique<QLockFile>(lockPath);
                lock->setStaleLockTime(0);
                if (!lock->tryLock(0) || !QFileInfo::exists(file.absoluteFilePath()))
                    continue;
                auto fields = readRecoveryMarker(file.absoluteFilePath());
                fields.insert(QStringLiteral("previous_session"), previous);
#ifdef Q_OS_WIN
                const auto path =
                    QDir(root).filePath(QStringLiteral("session-%1.state").arg(previous));
                const auto savedCheckpoint =
                    safePath(path) ? readSessionCheckpoint(path) : QJsonObject{};
                fields.insert(QStringLiteral("shutdown_completed"),
                              savedCheckpoint.value(QStringLiteral("shutdown_completed")).toBool());
#endif
                if (!fields.contains(QStringLiteral("last_event")) &&
                    !fields.contains(QStringLiteral("last_fatal_event"))) {
                    evidence.insert(previous, {});
                }
                pending.push_back(
                    {previous, file.absoluteFilePath(), std::move(lock), std::move(fields), {}});
            }
            if (evidence.isEmpty())
                continue;
            findRecoveryEvidence(QDir(root), evidence);
            for (auto i = first; i < pending.size(); ++i) {
                auto& recovery = pending[i];
                const auto found = evidence.constFind(recovery.session);
                if (found == evidence.cend())
                    continue;
                QStringList sources;
                const auto events = found->context(recovery.session, sources);
                for (auto field = events.constBegin(); field != events.constEnd(); ++field) {
                    if (!recovery.fields.contains(field.key()))
                        recovery.fields.insert(field.key(), field.value());
                }
                if (!sources.isEmpty() &&
                    !saveRecoveryMarker(recovery.marker, recovery.fields, events)) {
                    // Keep the original evidence if the marker cannot be updated.
                    for (const auto& path : sources) {
                        auto lock = std::make_unique<QLockFile>(path + QStringLiteral(".lock"));
                        lock->setStaleLockTime(0);
                        static_cast<void>(lock->tryLock(0));
                        storage.recoverySourceLocks.emplace(path, std::move(lock));
                    }
                    recovery.protectedSources = std::move(sources);
                }
            }
        }
        // Opening or rotating an output segment may prune evidence for any stale session.
        // Checkpoint all tails before the first write and retire each marker only after a flush.
        for (const auto& recovery : pending) {
            const auto now = currentTime();
            const auto record = [&] {
                std::lock_guard lock(mutex);
                const bool completed =
                    recovery.fields.value(QStringLiteral("shutdown_completed")).toBool();
                return encoder.encode(completed ? QtInfoMsg : QtWarningMsg,
                                      QStringLiteral("snow_shot.diagnostics"),
                                      completed ? QStringLiteral("session.completed_shutdown")
                                                : QStringLiteral("session.unexpected_termination"),
                                      {}, recovery.fields, {}, now);
            }();
            if (write({record, now.date(), QtWarningMsg, TaskOrigin::Application}) &&
                flushOutput() && storage.remove(recovery.marker)) {
                for (const auto& path : recovery.protectedSources)
                    storage.recoverySourceLocks.erase(path);
            }
        }
    }
    // Called with the queue mutex held. Reports are never counted as lost evidence.
    void accountDrops(quint64 count) {
        if (!count)
            return;
        pendingDrops += count;
        std::lock_guard lock(stateMutex);
        state.droppedRecords += count;
    }

    ConsoleAction enqueue(QtMsgType level, const QString& category, const QString& event,
                          const QString& message, const QJsonObject& fields,
                          const QMessageLogContext& context, TaskOrigin origin) {
        const QScopedValueRollback guard(insideRecord, true);
        const auto stream = detail::messageStream(event, level);
        const auto console =
            options.mirrorToConsole ? ConsoleAction::Forward : ConsoleAction::Suppress;
        {
            std::lock_guard lock(mutex);
            if (!running || stopping)
                return ConsoleAction::Forward;
            if (level == QtDebugMsg && (!stream || !options.mirrorToConsole))
                return console;
            if (stream && messageBursts.rejectIfSaturated(*stream, SteadyClock::now()))
                return ConsoleAction::Suppress;
        }

        auto payload = detail::DiagnosticRecordEncoder::payload(level, category, event, message,
                                                                fields, context);
        const auto now = currentTime();
        std::unique_lock lock(mutex);
        if (stopping || !running)
            return ConsoleAction::Forward;
        detail::MessageBursts::Admission admission;
        if (stream) {
            auto decision = messageBursts.observe(*stream, payload, now.date(), SteadyClock::now());
            if (!decision)
                return ConsoleAction::Suppress;
            admission = std::move(*decision);
            if (admission.repeats > 0)
                payload.insert(QStringLiteral("suppressed_repeats"), admission.repeats);
        }
        if (level == QtDebugMsg)
            return console;
        auto bytes = encoder.encode(std::move(payload), now);
        snow_diag_breadcrumb(bytes.constData(), static_cast<size_t>(bytes.size()));
        accountDrops(
            queue.admit({std::move(bytes), now.date(), level, origin, std::move(admission)}));
        lock.unlock();
        wake.notify_one();
        return console;
    }

    void internal(QtMsgType level, const QString& event, const QJsonObject& fields = {}) {
        // Explicit discoveries, such as a new crash report, are independent of
        // callbacks from the current write. Their own callbacks remain disabled.
        enqueue(level, QStringLiteral("snow_shot.diagnostics"), event, {}, fields, {},
                TaskOrigin::Writer);
    }

    // Construct under the queue lock so sequence numbers and counts reflect
    // everything admitted before this report.
    Task writerReport(TaskOrigin origin) {
        const QScopedValueRollback guard(insideRecord, true);
        const auto now = currentTime();
        const auto level = origin == TaskOrigin::Shutdown ? QtInfoMsg : QtWarningMsg;
        QJsonObject record;
        if (origin == TaskOrigin::Shutdown) {
            record = detail::DiagnosticRecordEncoder::payload(
                level, QStringLiteral("snow_shot.app"), QStringLiteral("session.clean_shutdown"),
                {}, {}, {});
            if (messageBursts.totalSuppressed() > 0)
                record.insert(QStringLiteral("suppressed_repeats_total"),
                              messageBursts.totalSuppressed());
            if (messageBursts.totalRateLimited() > 0)
                record.insert(QStringLiteral("suppressed_by_rate_limit_total"),
                              messageBursts.totalRateLimited());
            if (pendingDrops)
                record.insert(QStringLiteral("unreported_drops"),
                              static_cast<qint64>(pendingDrops));
        } else {
            record = detail::DiagnosticRecordEncoder::payload(
                level, QStringLiteral("snow_shot.diagnostics"),
                QStringLiteral("logger.records_dropped"), {},
                {{QStringLiteral("count"), static_cast<qint64>(pendingDrops)}}, {});
        }
        auto bytes = encoder.encode(std::move(record), now);
        snow_diag_breadcrumb(bytes.constData(), static_cast<size_t>(bytes.size()));
        return {std::move(bytes), now.date(), level, origin};
    }

    void writeFailure() {
        writeFailed = true;
        {
            std::lock_guard lock(stateMutex);
            state.loggingAvailable = false;
        }
        fail(QString::fromUtf8(QT_TRANSLATE_NOOP(
            "DiagnosticsService", "Writing the log file failed. Check available disk space")));
    }

    bool flushOutput() {
        if (!output.isOpen())
            return true;
        lastFlush = SteadyClock::now();
        if (output.flush())
            return true;
        writeFailure();
        return false;
    }

    void segmentUnavailable(QString error) {
        {
            std::lock_guard lock(stateMutex);
            state.loggingAvailable = false;
            state.currentFile.clear();
            if (segmentError == error)
                return;
            segmentError = std::move(error);
        }
        notify();
    }

    bool openSegment(QDate date) {
        const QString directory = QDir(state.directory).filePath(date.toString(Qt::ISODate));
        if (!prepareDirectory(directory)) {
            segmentUnavailable(QString::fromUtf8(
                QT_TRANSLATE_NOOP("DiagnosticsService", "The log directory is not writable")));
            return false;
        }
        output.setFileName(QDir(directory).filePath(
            QStringLiteral("snow-shot-%1-%2.log").arg(state.sessionId).arg(++part, 6, 10, u'0')));
        auto fileLock = std::make_unique<QLockFile>(output.fileName() + QStringLiteral(".lock"));
        fileLock->setStaleLockTime(0);
        if (!safePath(output.fileName()) || !fileLock->tryLock(0) ||
            !output.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
            segmentUnavailable(QString::fromUtf8(
                QT_TRANSLATE_NOOP("DiagnosticsService", "The log file could not be opened")));
            return false;
        }
        outputLock = std::move(fileLock);
        outputDate = date;
        segmentSize = 0;
        std::lock_guard lock(stateMutex);
        segmentError.clear();
        state.currentFile = output.fileName();
        state.loggingAvailable = true;
        return true;
    }

    bool write(const Task& task) {
        const auto bytes = task.record.size();
        const bool rotate = !output.isOpen() || outputDate != task.date ||
                            bytes > options.segmentBytes - segmentSize;
        const bool fits = usage.fits(options, bytes, task.date);
        if (!fits && SteadyClock::now() < retryReservationAt)
            return false;

        // The dates on the queued records own ordinary segment rotation. Wall
        // time may already be tomorrow while draining yesterday's records.
        if (rotate) {
            const bool flushed = flushOutput();
            output.close();
            outputLock.reset();
            if (!flushed)
                return false;
        }
        if ((rotate || !fits) && !maintenance(bytes, task.date, task.origin)) {
            // Back off expensive scans, never reject a smaller record that fits.
            retryReservationAt = SteadyClock::now() + std::chrono::seconds(1);
            return false;
        }
        if (rotate && !openSegment(task.date))
            return false;
        const bool success = options.appendFile ? options.appendFile(output.fileName(), task.record)
                                                : output.write(task.record) == task.record.size();
        if (!success) {
            snow_diag_emergency(task.record.constData(), static_cast<size_t>(task.record.size()));
            writeFailure();
        } else {
            // QFile::size() can flush buffered writes. The optional test sink
            // can change the file size independently of the submitted bytes.
            segmentSize = options.appendFile ? output.size() : segmentSize + bytes;
            usage.total += bytes;
            usage.daily[task.date] += bytes;
            std::lock_guard lock(stateMutex);
            state.bytes = usage.total;
            state.loggingAvailable = true;
        }
        if (rotate) {
            notify();
        }
        return success;
    }

    QVector<Artifact> artifacts(CrashReportScan* scan = nullptr) {
        auto files = storage.artifacts(scan);
        for (const auto& file : std::as_const(files)) {
            if (!file.collector || reportedCrashes.contains(file.reportId))
                continue;
            reportedCrashes.insert(file.reportId);
            auto context = file.dumpSummary();
            context.insert(QStringLiteral("dump_file"), QFileInfo(file.path).fileName());
            internal(QtCriticalMsg, QStringLiteral("crash.report_available"), context);
        }
        return files;
    }

    void updateUsage(StorageUsage measured, QDate today) {
        usage = std::move(measured);
        const bool exhausted =
            usage.total >= options.totalBytes || usage.daily.value(today) >= options.dailyBytes;
        const auto limitError = QString::fromUtf8(QT_TRANSLATE_NOOP(
            "DiagnosticsService", "The diagnostics storage limit has been reached"));
        const auto cleanupError = QString::fromUtf8(QT_TRANSLATE_NOOP(
            "DiagnosticsService", "Some expired diagnostics could not be removed"));
        std::lock_guard lock(stateMutex);
        state.bytes = usage.total;
        if (exhausted)
            state.lastError = limitError;
        else if (cleanupFailed)
            state.lastError = cleanupError;
        else if (state.lastError == limitError || state.lastError == cleanupError)
            state.lastError = collectorError;
    }

    // A reservation answers only this request. Discretionary exports also need
    // healthy cleanup. The writer can still append smaller records that fit.
    bool maintenance(qint64 reservation = 0, QDate reservationDate = {},
                     TaskOrigin origin = TaskOrigin::Application) {
        const auto today = currentTime().date();
        const bool exporting = reservation > 0 && !reservationDate.isValid();
        if (!flushOutput()) {
            nextMaintenance = SteadyClock::now() + std::chrono::seconds(1);
            return false;
        }
        rotateEmergency(today);
        QLockFile maintenanceLock(
            QDir(state.directory).filePath(QStringLiteral("maintenance.lock")));
        maintenanceLock.setStaleLockTime(0);
        if (!maintenanceLock.tryLock(0)) {
            nextMaintenance = SteadyClock::now() + std::chrono::seconds(1);
            if (reservation > 0) {
                updateUsage(storage.measure(), today);
                notify();
            }
            return (!exporting || !cleanupFailed) &&
                   usage.fits(options, reservation, reservationDate);
        }
        if (collector && !pipe.isEmpty()) {
            const bool available = collector->healthy();
            bool lostCapture = false;
            {
                std::lock_guard<std::mutex> lock(stateMutex);
                lostCapture = state.crashCaptureAvailable && !available;
                state.crashCaptureAvailable = available;
                if (!available && state.lastError.isEmpty())
                    state.lastError = QString::fromUtf8(QT_TRANSLATE_NOOP(
                        "DiagnosticsService", "The crash collector could not be started. Check the "
                                              "application installation"));
            }
            if (lostCapture)
                internal(QtWarningMsg, QStringLiteral("crash.capture_unavailable"),
                         {{QStringLiteral("stage"), QStringLiteral("running")}});
        }
        auto result =
            storage.prune(artifacts(), today, emergencyPath, reservation, reservationDate);
        cleanupFailed = result.deletionFailed;
        updateUsage(std::move(result.usage), today);
        retryReservationAt = {};
        deferDropReport = false;
        nextMaintenance = SteadyClock::now() + std::chrono::minutes(15);
        for (const auto& dump : std::as_const(result.dumps))
            internal(QtWarningMsg, QStringLiteral("retention.dump_removed"),
                     {{QStringLiteral("dump_id"), dump.id},
                      {QStringLiteral("outcome"),
                       dump.expired ? QStringLiteral("expired") : QStringLiteral("budget")}});
        if (result.removed && origin == TaskOrigin::Application)
            internal(QtInfoMsg, QStringLiteral("retention.removed"),
                     {{QStringLiteral("count"), static_cast<qint64>(result.removed)}});
        notify();
        return (!exporting || !cleanupFailed) && usage.fits(options, reservation, reservationDate);
    }

#ifdef Q_OS_WIN
    QJsonObject windowsSummary(const QVector<Artifact>& files, const CrashReportScan& reportScan,
                               const ExportRequest& request) const {
        const auto& from = request.from;
        const auto& until = request.until;
        QMap<QString, SessionEvidence> sessions;
        QMap<QString, QJsonObject> exits;
        QJsonArray unassignedReports;
        for (const auto& entry : files) {
            if (entry.text) {
                auto& session = sessions[entry.sessionId];
                session.include(entry.date);
                if (session.checkpoint.isEmpty())
                    session.live |= entry.liveSession;
                continue;
            }
            if ((entry.evidence == Artifact::Evidence::None && !entry.isDump()) ||
                !safePath(entry.path))
                continue;
            if (entry.evidence == Artifact::Evidence::Checkpoint) {
                auto& session = sessions[entry.sessionId];
                session.checkpoint = readSessionCheckpoint(entry.path);
                session.live = entry.liveSession;
                const auto start = QDateTime::fromString(
                    session.checkpoint.value(QStringLiteral("started")).toString(), Qt::ISODate);
                if (start.isValid())
                    session.include(start.toLocalTime().date());
                const auto ended = QDateTime::fromString(
                    session.checkpoint.value(QStringLiteral("session_ended")).toString(),
                    Qt::ISODate);
                if (ended.isValid())
                    session.include(ended.toLocalTime().date());
            } else if (entry.evidence == Artifact::Evidence::ExitRecord) {
                const auto exit = readWindowsExit(entry.path);
                if (!exit.isEmpty())
                    exits.insert(entry.sessionId, exit);
            } else if (entry.isDump()) {
                const auto dump = entry.dumpSummary();
                if (entry.sessionId.isEmpty()) {
                    if (entry.reportCreated >= from && entry.reportCreated < until)
                        unassignedReports.append(dump);
                } else {
                    auto& session = sessions[entry.sessionId];
                    session.include(entry.date);
                    session.dumps.append(dump);
                }
            }
        }
        // Resolve checkpoint and date coverage before opening any legacy log tails. A session
        // can span days, and an exit record can be its only evidence in the requested interval.
        const auto firstDay = from.toLocalTime().date();
        const auto lastDay = until.addMSecs(-1).toLocalTime().date();
        QSet<QString> legacySessions;
        for (auto it = sessions.cbegin(); it != sessions.cend(); ++it) {
            if (!it->checkpoint.isEmpty())
                continue;
            auto evidence = it.value();
            const auto exit = exits.constFind(it.key());
            if (exit != exits.cend()) {
                evidence.include(QDateTime::fromString(
                                     exit->value(QStringLiteral("ended")).toString(), Qt::ISODate)
                                     .toLocalTime()
                                     .date());
            }
            if (evidence.overlaps(firstDay, lastDay))
                legacySessions.insert(it.key());
        }
        for (const auto& entry : files) {
            if (!entry.text || !legacySessions.contains(entry.sessionId) || !safePath(entry.path))
                continue;
            auto& session = sessions[entry.sessionId];
            const auto tail =
                lastCompleteEvent(entry.path, entry.sessionId,
                                  QFileInfo(entry.path).fileName().startsWith(u"emergency-"));
            const auto time = tail.value(QStringLiteral("last_event_time")).toString();
            if (!time.isEmpty() &&
                time > session.legacyTail.value(QStringLiteral("last_event_time")).toString())
                session.legacyTail = tail;
            session.legacyClean |=
                tail.value(QStringLiteral("last_event")).toString() == u"session.clean_shutdown";
        }
        auto events = request.windowsEvents;
        if (events.isEmpty()) {
            events = {{QStringLiteral("status"), QStringLiteral("unavailable")},
                      {QStringLiteral("reason"), QStringLiteral("query_failed")},
                      {QStringLiteral("from"), from.toUTC().toString(Qt::ISODateWithMs)},
                      { QStringLiteral("until"),
                        until.toUTC().toString(Qt::ISODateWithMs) }};
        }
        auto summary = summarizeSessions(std::move(sessions), exits, unassignedReports,
                                         reportScan.summary(), from, until);
        summary.insert(QStringLiteral("windows_events"), events);
        return summary;
    }
#endif

    void snapshotSaved(const QString& path, qint64 bytes) {
        storage.pendingSnapshot = path;
        // The next inventory may be delayed by a concurrent maintenance pass.
        {
            std::lock_guard lock(stateMutex);
            usage.total += bytes;
            state.bytes = usage.total;
        }
        maintenance();
    }

    LogExportResult exportNow(const ExportRequest& request) {
        const auto& date = *request.date;
        if (writeFailed || !flushOutput()) {
            return {false,
                    {},
                    QString::fromUtf8(QT_TRANSLATE_NOOP(
                        "DiagnosticsService",
                        "Writing the log file failed. Check available disk space"))};
        }
        QByteArray combined;
        CrashReportScan reportScan;
        auto files = artifacts(&reportScan);
        std::sort(files.begin(), files.end(),
                  [](const Artifact& a, const Artifact& b) { return a.path < b.path; });
        for (const auto& entry : files) {
            if (!entry.text ||
                (entry.date != date &&
                 !QFileInfo(entry.path).fileName().startsWith(QStringLiteral("emergency-"))) ||
                !safePath(entry.path))
                continue;
            QFile file(entry.path);
            if (!file.open(QIODevice::ReadOnly)) {
                return {false,
                        {},
                        QString::fromUtf8(QT_TRANSLATE_NOOP("DiagnosticsService",
                                                            "A log file could not be read"))};
            }
            const qint64 limit = file.size();
            while (file.pos() < limit) {
                const QByteArray line = file.readLine(kRecordLimit + 1);
                if (line.isEmpty())
                    break;
                if (!line.endsWith('\n') || file.pos() > limit)
                    continue;
                const auto document = QJsonDocument::fromJson(line);
                if (!document.isObject())
                    continue;
                const QDate recordDate = recordTime(document.object()).toLocalTime().date();
                if (recordDate.isValid() && recordDate != date)
                    continue;
                if (combined.size() + line.size() > options.dailyBytes) {
                    return {false,
                            {},
                            QString::fromUtf8(QT_TRANSLATE_NOOP(
                                "DiagnosticsService", "Today's log exceeds the export limit"))};
                }
                combined += line;
            }
        }
        {
            for (const Artifact& report : files) {
                if (!report.isDump() || report.date != date)
                    continue;
                const auto context = report.dumpSummary();
                std::lock_guard<std::mutex> lock(mutex);
                combined += encoder.encode(QtCriticalMsg, QStringLiteral("snow_shot.diagnostics"),
                                           QStringLiteral("crash.summary"), {}, context, {},
                                           report.reportCreated.toLocalTime());
            }
        }
#ifdef Q_OS_WIN
        const auto generated = currentTime();
        const auto summary = windowsSummary(files, reportScan, request);
        const auto appendSummary = [&](const QString& event, const QJsonObject& fields) {
            // The envelope identifies the export. Fields carry the original evidence timestamps
            // and any subject session.
            const QJsonObject row{
                {QStringLiteral("event"), event},
                {QStringLiteral("session"), state.sessionId},
                {QStringLiteral("time"), generated.toUTC().toString(Qt::ISODateWithMs)},
                { QStringLiteral("fields"),
                  fields }};
            combined += QJsonDocument(row).toJson(QJsonDocument::Compact) + '\n';
        };
        for (const auto row : summary.value(QStringLiteral("sessions")).toArray())
            appendSummary(QStringLiteral("session.summary"), row.toObject());
        appendSummary(QStringLiteral("crash_reports.scan"),
                      summary.value(QStringLiteral("crash_reports")).toObject());
        auto collection = summary.value(QStringLiteral("windows_events")).toObject();
        const auto events = collection.take(QStringLiteral("events")).toArray();
        appendSummary(QStringLiteral("windows_events.collection"), collection);
        for (const auto row : events)
            appendSummary(QStringLiteral("windows_events.event"), row.toObject());
#endif
        if (combined.size() > options.dailyBytes + 1024 * 1024) {
            return {false,
                    {},
                    QString::fromUtf8(QT_TRANSLATE_NOOP("DiagnosticsService",
                                                        "Today's log exceeds the export limit"))};
        }
        if (combined.isEmpty()) {
            std::lock_guard<std::mutex> lock(mutex);
            combined = encoder.encode(QtInfoMsg, QStringLiteral("snow_shot.diagnostics"),
                                      QStringLiteral("export.day_status"), {}, {}, {},
                                      QDateTime(date, QTime(0, 0), currentTime().timeZone()));
        }
        storage.pendingSnapshot.clear();
        snapshotLock.reset();
        if (!maintenance(combined.size())) {
            return {false,
                    {},
                    QString::fromUtf8(QT_TRANSLATE_NOOP(
                        "DiagnosticsService", "There is not enough space for a log snapshot"))};
        }
        const QString directory =
            QDir(state.directory)
                .filePath(QStringLiteral("exports/%1-%2")
                              .arg(date.toString(Qt::ISODate),
                                   QUuid::createUuid().toString(QUuid::Id128)));
        if (!prepareDirectory(directory)) {
            return {false,
                    {},
                    QString::fromUtf8(QT_TRANSLATE_NOOP(
                        "DiagnosticsService", "The log snapshot directory could not be created"))};
        }
        const QString path = QDir(directory).filePath(
            QStringLiteral("snow-shot-%1.log").arg(date.toString(Qt::ISODate)));
        snapshotLock = std::make_unique<QLockFile>(path + QStringLiteral(".lock"));
        snapshotLock->setStaleLockTime(0);
        if (!snapshotLock->tryLock(0))
            return {false,
                    {},
                    QString::fromUtf8(QT_TRANSLATE_NOOP("DiagnosticsService",
                                                        "The log snapshot could not be saved"))};
        QSaveFile snapshot(path);
        if (!snapshot.open(QIODevice::WriteOnly) || snapshot.write(combined) != combined.size() ||
            !snapshot.commit()) {
            return {false,
                    {},
                    QString::fromUtf8(QT_TRANSLATE_NOOP("DiagnosticsService",
                                                        "The log snapshot could not be saved"))};
        }
        snapshotSaved(path, combined.size());
        return {true, path, {}};
    }

    LogExportResult exportArchive([[maybe_unused]] const ExportRequest& request) {
        const auto failure = [](const char* message) {
            return LogExportResult{false, {}, QString::fromUtf8(message)};
        };
        const char* saveError =
            QT_TRANSLATE_NOOP("DiagnosticsService", "The log archive could not be saved");
        if (!flushOutput())
            return failure(saveError);

        // Snapshot the inventory and sizes once. Other sessions and the emergency
        // writer may continue appending while this worker streams their files.
        CrashReportScan reportScan;
        auto files = artifacts(&reportScan);
        std::sort(files.begin(), files.end(),
                  [](const Artifact& a, const Artifact& b) { return a.path < b.path; });
        const QDateTime now = currentTime();
        for (auto& entry : files)
            if (entry.text || entry.isDump())
                entry.bytes = QFileInfo(entry.path).size();
        const QString directory =
            QDir(state.directory)
                .filePath(QStringLiteral("exports/%1-%2")
                              .arg(now.date().toString(Qt::ISODate),
                                   QUuid::createUuid().toString(QUuid::Id128)));
        if (!prepareDirectory(directory))
            return failure(QT_TRANSLATE_NOOP("DiagnosticsService",
                                             "The log archive directory could not be created"));
        const QString path =
            QDir(directory).filePath(QStringLiteral("snow-shot-logs-%1.zip")
                                         .arg(now.toString(QStringLiteral("yyyyMMdd-HHmmss"))));
        const QString temporary = path + QStringLiteral(".tmp");
        auto archiveLock = std::make_unique<QLockFile>(path + QStringLiteral(".lock"));
        archiveLock->setStaleLockTime(0);
        if (!archiveLock->tryLock(0))
            return failure(saveError);
        bool saved = false;
        void* writer = mz_zip_writer_create();
        const auto cleanup = qScopeGuard([&] {
            if (writer)
                mz_zip_writer_delete(&writer);
            QFile::remove(temporary);
            if (!saved)
                QFile::remove(path);
            archiveLock.reset();
            if (!saved)
                QDir().rmdir(directory);
        });
        if (!writer || mz_zip_writer_open_file(writer, platform::minizipPath(temporary).constData(),
                                               0, 0) != MZ_OK)
            return failure(saveError);

        QSet<QString> sources;
        QSet<QString> names;
        QByteArray buffer(64 * 1024, Qt::Uninitialized);
        for (const Artifact& entry : files) {
            if ((!entry.text && !entry.isDump()) || !safePath(entry.path))
                continue;
            const QString canonical = QFileInfo(entry.path).canonicalFilePath();
            if (!canonical.isEmpty() && sources.contains(canonical))
                continue;
            sources.insert(canonical);
            QString name;
            if (entry.isDump()) {
                name =
                    QStringLiteral("crashes/%1.dmp").arg(QFileInfo(entry.path).completeBaseName());
            } else {
                for (const QString& root : options.directories) {
                    if (!QDir::isAbsolutePath(root))
                        continue;
                    const QString relative = QDir(root).relativeFilePath(entry.path);
                    if (!relative.startsWith(u"../") && QDir::isRelativePath(relative)) {
                        name = relative;
                        break;
                    }
                }
            }
            if (name.isEmpty())
                return failure(saveError);
            // Fallback roots can contain the same relative filename. Keep both.
            const QString original = name;
            for (int suffix = 2; names.contains(name); ++suffix)
                name = QStringLiteral("%1-%2").arg(original).arg(suffix);
            names.insert(name);

            QFile file(entry.path);
            if (!file.open(QIODevice::ReadOnly))
                return failure(QT_TRANSLATE_NOOP("DiagnosticsService",
                                                 "A diagnostics file could not be read"));
            const QByteArray encodedName = name.toUtf8();
            mz_zip_file info{};
            info.filename = encodedName.constData();
            info.flag = MZ_ZIP_FLAG_UTF8;
            info.compression_method = MZ_COMPRESS_METHOD_DEFLATE;
            info.uncompressed_size = entry.bytes;
            if (mz_zip_writer_entry_open(writer, &info) != MZ_OK)
                return failure(saveError);
            qint64 remaining = entry.bytes;
            while (remaining > 0) {
                const qint64 count =
                    file.read(buffer.data(), std::min<qint64>(buffer.size(), remaining));
                if (count <= 0)
                    return failure(QT_TRANSLATE_NOOP("DiagnosticsService",
                                                     "A diagnostics file could not be read"));
                if (mz_zip_writer_entry_write(writer, buffer.constData(),
                                              static_cast<int32_t>(count)) != count)
                    return failure(saveError);
                remaining -= count;
            }
            if (mz_zip_writer_entry_close(writer) != MZ_OK)
                return failure(saveError);
            if (entry.isDump()) {
                const auto context = entry.dumpSummary();
                const QByteArray json = QJsonDocument(context).toJson(QJsonDocument::Compact);
                const QByteArray contextName = (name + QStringLiteral(".json")).toUtf8();
                info.filename = contextName.constData();
                info.uncompressed_size = json.size();
                if (mz_zip_writer_add_buffer(writer, const_cast<char*>(json.constData()),
                                             static_cast<int32_t>(json.size()), &info) != MZ_OK)
                    return failure(saveError);
            }
        }
#ifdef Q_OS_WIN
        const auto summary = windowsSummary(files, reportScan, request);
        const auto metadata = QJsonDocument(summary).toJson(QJsonDocument::Indented);
        mz_zip_file summaryEntry{};
        summaryEntry.filename = "diagnostics-summary.json";
        summaryEntry.compression_method = MZ_COMPRESS_METHOD_DEFLATE;
        if (mz_zip_writer_add_buffer(writer, const_cast<char*>(metadata.constData()),
                                     static_cast<int32_t>(metadata.size()), &summaryEntry) != MZ_OK)
            return failure(saveError);
#endif
        if (mz_zip_writer_close(writer) != MZ_OK)
            return failure(saveError);
        mz_zip_writer_delete(&writer);
        // Reserve budget after capturing every source, so retention cannot remove
        // evidence before it is safely contained in the archive.
        storage.pendingSnapshot.clear();
        snapshotLock.reset();
        const auto archiveBytes = QFileInfo(temporary).size();
        if (!maintenance(archiveBytes))
            return failure(QT_TRANSLATE_NOOP("DiagnosticsService",
                                             "There is not enough space for a log archive"));
        if (!QFile::rename(temporary, path))
            return failure(saveError);
        snapshotLock = std::move(archiveLock);
        saved = true;
        snapshotSaved(path, archiveBytes);
        return {true, path, {}};
    }

    static LogExportResult exportUnavailable() {
        return {false,
                {},
                QString::fromUtf8(QT_TRANSLATE_NOOP(
                    "DiagnosticsService", "Log export is unavailable or already running"))};
    }

    void finishExport(ExportRequest& request, LogExportResult result) {
        {
            std::lock_guard lock(stateMutex);
            state.exporting = false;
        }
        request.completion.set_value(std::move(result));
    }

    // Called with the queue mutex held. Only the writer accesses log and retention state.
    void queueExport(const std::shared_ptr<ExportRequest>& request) {
        try {
            queue.post([this, request] {
                LogExportResult result;
                try {
                    result = request->date ? exportNow(*request) : exportArchive(*request);
                } catch (...) {
                    result.error = QString::fromUtf8(
                        request->date ? QT_TRANSLATE_NOOP("DiagnosticsService",
                                                          "The log snapshot could not be saved")
                                      : QT_TRANSLATE_NOOP("DiagnosticsService",
                                                          "The log archive could not be saved"));
                }
                finishExport(*request, std::move(result));
                notify();
            });
        } catch (...) {
            finishExport(*request, exportUnavailable());
        }
        wake.notify_one();
    }

    void stop() {
        stopping = true;
#ifdef Q_OS_WIN
        if (auto request = std::exchange(collectingEvents, {}))
            finishExport(*request, exportUnavailable());
#endif
    }

    struct Work {
        Task task;
        SteadyClock::duration waited;
        quint64 reportedDrops = 0;
    };

    Work nextWork() {
        std::unique_lock lock(mutex);
        const auto summaryReady = [this] {
            return pendingDrops > 0 && queue.recordsDrained() && !deferDropReport;
        };
        const auto beforeWait = SteadyClock::now();
        wake.wait_for(lock, std::chrono::seconds(1),
                      [&] { return stopping || !queue.empty() || summaryReady(); });
        const auto waited = SteadyClock::now() - beforeWait;
        // A direct report cannot displace a record or feed its own counter.
        if (summaryReady())
            return {writerReport(TaskOrigin::DropSummary), waited, pendingDrops};
        if (!queue.empty())
            return {queue.take(), waited};
        if (stopping)
            return {writerReport(TaskOrigin::Shutdown), waited};
        return {Task{}, waited};
    }

    void process(const Work& work) {
        const auto& task = work.task;
        if (task.command)
            task.command();
        bool written = !task.record.isEmpty() && write(task);
        if (task.level == QtWarningMsg || task.level == QtCriticalMsg ||
            SteadyClock::now() - lastFlush >= std::chrono::seconds(1)) {
            if (!flushOutput())
                written = false;
        }
        if (task.record.isEmpty() || task.origin == TaskOrigin::Shutdown)
            return;

        // Retry reporting after a successful append or a maintenance pass.
        // Acknowledge only the snapshot that was flushed. Producers may have
        // added more drops while the writer was outside the queue mutex.
        deferDropReport = !written;
        if (work.reportedDrops) {
            if (written) {
                std::lock_guard lock(mutex);
                pendingDrops -= work.reportedDrops;
            }
        } else if (!written) {
            std::lock_guard lock(mutex);
            task.admission.cancel();
            accountDrops(1);
        }
    }

    void checkClock(SteadyClock::duration waited, TaskOrigin origin) {
        const auto wallNow = currentTime();
        const auto sampledAt = SteadyClock::now();
        // Wall-clock transitions belong to the session, independently of the
        // queued record's date, segment rotation and maintenance lock.
        const auto previousDate = lastWallTime.date();
        const auto currentDate = wallNow.date();
        const bool newDate =
            previousDate.isValid() && currentDate.isValid() && previousDate != currentDate;
        const bool timeJump =
            detail::clockDiscontinuity(lastWallTime, wallNow, sampledAt - lastClockSample, waited);
        lastClockSample = sampledAt;
        lastWallTime = wallNow;
        if (newDate) {
            internal(QtInfoMsg, QStringLiteral("session.date_changed"),
                     {{QStringLiteral("previous_date"), previousDate.toString(Qt::ISODate)},
                      {QStringLiteral("current_date"), currentDate.toString(Qt::ISODate)}});
        }
        if (timeJump || newDate || sampledAt >= nextMaintenance)
            maintenance(0, {}, origin);
    }

    void loop() {
        const QScopedValueRollback writer(currentWriter, this);
        try {
            {
                const auto activity = runtime::RuntimeActivityTracker::shared().acquire(false);
#ifdef Q_OS_WIN
                persistCheckpoint();
#endif
                recoverSessions();
            }
            for (;;) {
                auto work = nextWork();
                // Tasks own a lease from admission through processing. Idle
                // maintenance needs one only for the time the writer is awake.
                if (!work.task.activity)
                    work.task.activity = runtime::RuntimeActivityTracker::shared().acquire(false);
                const auto origin = work.task.origin;
                const QScopedValueRollback guard(insideRecord, origin != TaskOrigin::Application);
                platform::applyApplicationQoSToCurrentThread();
                process(work);
                if (origin == TaskOrigin::Shutdown)
                    break;
                checkClock(work.waited, origin);
            }
            const auto shutdownActivity = runtime::RuntimeActivityTracker::shared().acquire(false);
            flushOutput();
            output.close();
            outputLock.reset();
        } catch (...) {
            fail(QString::fromUtf8(QT_TRANSLATE_NOOP(
                "DiagnosticsService", "The diagnostics writer stopped unexpectedly")));
            std::lock_guard<std::mutex> lock(mutex);
            stop();
            queue.clear();
        }
    }
};

DiagnosticsService::DiagnosticsService(QObject* parent)
    : QObject(parent), m_impl(std::make_shared<Impl>(*this)) {}
DiagnosticsService::~DiagnosticsService() {
    shutdown();
}
DiagnosticsService& DiagnosticsService::instance() {
    static DiagnosticsService service;
    return service;
}

std::shared_ptr<DiagnosticsService::Impl> DiagnosticsService::sessionSnapshot() const {
    std::lock_guard<std::mutex> lock(m_sessionMutex);
    return m_impl;
}

void DiagnosticsService::publishSession(std::shared_ptr<Impl> session) {
    std::lock_guard<std::mutex> lock(m_sessionMutex);
    m_impl.swap(session);
}

DiagnosticsStartup::DiagnosticsStartup(DiagnosticsOptions options)
    : m_data(std::make_unique<Data>()) {
    auto& impl = *m_data;
    impl.options = std::move(options);
    impl.options.segmentBytes = std::max<qint64>(kRecordLimit, impl.options.segmentBytes);
    impl.options.dailyBytes = std::max(impl.options.segmentBytes, impl.options.dailyBytes);
    impl.options.totalBytes = std::max<qint64>(0, impl.options.totalBytes);
    impl.options.queueBytes = std::max<qsizetype>(kRecordLimit, impl.options.queueBytes);
    impl.options.queueRecords = std::max<qsizetype>(1, impl.options.queueRecords);
    impl.state.sessionId = QUuid::createUuid().toString(QUuid::Id128);
    QStringList candidates;
    for (const QString& candidate : impl.options.directories) {
        if (QDir::isAbsolutePath(candidate)) {
            const QString root = QDir::cleanPath(candidate);
            if (!candidates.contains(root, Qt::CaseInsensitive))
                candidates.append(root);
        }
    }
    for (const QString& root : candidates) {
        if (!prepareDirectory(root))
            continue;
        QFile probe(QDir(root).filePath(QStringLiteral("probe-%1").arg(impl.state.sessionId)));
        if (!probe.open(QIODevice::WriteOnly | QIODevice::NewOnly))
            continue;
        probe.close();
        probe.remove();
        impl.state.directory = root;
        break;
    }
    if (impl.state.directory.isEmpty()) {
        impl.state.lastError = QString::fromUtf8(QT_TRANSLATE_NOOP(
            "DiagnosticsService", "No writable diagnostics directory is available"));
        return;
    }
    // Recovery, usage and retention own only the live directory and the registered
    // crash database. Trying a fallback must never claim its previous sessions.
    impl.roots.append(impl.state.directory);
    impl.crashDatabases.append(QDir(impl.state.directory).filePath(QStringLiteral("crashes")));
    if (impl.state.directory != candidates.front()) {
        impl.state.fallbackReason = QString::fromUtf8(
            QT_TRANSLATE_NOOP("DiagnosticsService",
                              "The preferred log directory is unavailable; a fallback is in use"));
    }
    impl.sessionLock = std::make_unique<QLockFile>(
        QDir(impl.state.directory)
            .filePath(QStringLiteral("session-%1.lock").arg(impl.state.sessionId)));
    impl.sessionLock->setStaleLockTime(0);
    if (!impl.sessionLock->tryLock(0)) {
        return;
    }
    impl.markerPath = QDir(impl.state.directory)
                          .filePath(QStringLiteral("session-%1.open").arg(impl.state.sessionId));
    const QDateTime started = impl.currentTime();
    impl.lastWallTime = started;
    impl.lastClockSample = SteadyClock::now();
    QFile marker(impl.markerPath);
    if (marker.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
        marker.write(started.toString(Qt::ISODateWithMs).toUtf8() + '\n' +
                     QByteArray::number(QCoreApplication::applicationPid()) + '\n');
        marker.close();
    }
    if (impl.options.installMessageHandler)
        snow_diag_prepare(impl.state.sessionId.toUtf8().constData(),
                          impl.options.version.toUtf8().constData(),
                          impl.options.revision.toUtf8().constData());
    impl.rotateEmergency(started.date());
    const QString registered =
        impl.options.crashCollector ? QString() : QString::fromUtf8(snow_diag_database());
    if (!registered.isEmpty()) {
        impl.captureDatabase = registered;
        impl.options.crashCaptureDirectory = registered;
    }
    if (impl.options.enableCrashCapture) {
        impl.collector =
            impl.options.crashCollector ? impl.options.crashCollector : makeCrashCollector();
        QString error;
        const QString database =
            !registered.isEmpty() ? registered
            : impl.options.crashCaptureDirectory.isEmpty()
                ? QDir(impl.state.directory).filePath(QStringLiteral("crashes"))
                : QDir::cleanPath(impl.options.crashCaptureDirectory);
        if (prepareDirectory(database)) {
            impl.state.crashCaptureAvailable = impl.collector->initialize(
                database, impl.options.handlerPath, impl.state.sessionId, &error);
            if (impl.state.crashCaptureAvailable) {
                impl.captureDatabase = impl.collector->databaseDirectory();
                if (impl.captureDatabase.isEmpty())
                    impl.captureDatabase = database;
                impl.options.crashCaptureDirectory = impl.captureDatabase;
            }
        } else {
            error = QCoreApplication::translate(
                "DiagnosticsService", "The local crash database could not be initialized");
        }
        if (!impl.state.crashCaptureAvailable)
            impl.state.lastError = error;
        impl.collectorError = error;
        impl.pipe = impl.collector->pipeName();
    }
#ifdef Q_OS_WIN
    impl.checkpointPath =
        QDir(impl.state.directory)
            .filePath(QStringLiteral("session-%1.state").arg(impl.state.sessionId));
    static std::atomic<qint64> nextSessionOrdinal{0};
    const auto registeredRun =
        impl.options.crashCollector ? QString() : QString::fromLatin1(snow_diag_run_id());
    impl.checkpoint = {
        {QStringLiteral("run_id"), registeredRun.isEmpty() ? impl.state.sessionId : registeredRun},
        {QStringLiteral("session_ordinal"), ++nextSessionOrdinal},
        {QStringLiteral("started"), started.toUTC().toString(Qt::ISODateWithMs)},
        {QStringLiteral("process_id"), QCoreApplication::applicationPid()},
        {QStringLiteral("crash_capture_available"), impl.state.crashCaptureAvailable}};
    const auto processStart = currentWindowsProcessStartTime();
    if (processStart.isValid())
        impl.checkpoint.insert(QStringLiteral("process_started"),
                               processStart.toString(Qt::ISODateWithMs));
    if (impl.options.installMessageHandler)
        installExceptionFallback();
#elif defined(Q_OS_MACOS)
    if (impl.options.installMessageHandler)
        snow_diag_install_signal_logging(impl.state.crashCaptureAvailable);
#endif
    // Completed reports remain readable even when a recovery/export session does
    // not install native crash capture. Legacy databases under log roots stay readable too.
    if (!impl.options.crashCaptureDirectory.isEmpty()) {
        const QString database = QDir::cleanPath(impl.options.crashCaptureDirectory);
        if (!impl.crashDatabases.contains(database, Qt::CaseInsensitive))
            impl.crashDatabases.append(database);
        if (!impl.roots.contains(database, Qt::CaseInsensitive))
            impl.roots.append(database);
    }
    if (impl.options.installMessageHandler && !QCoreApplication::instance()) {
        std::lock_guard lock(handlerMutex);
        consoleOutput = impl.options.mirrorToConsole;
        previousHandler = qInstallMessageHandler(messageHandler);
        impl.earlyHandler = true;
    }
}

DiagnosticsStartup::DiagnosticsStartup(DiagnosticsStartup&&) noexcept = default;

DiagnosticsStartup::~DiagnosticsStartup() {
    if (!m_data || !m_data->sessionLock || !m_data->sessionLock->isLocked())
        return;
    if (m_data->earlyHandler) {
        std::lock_guard lock(handlerMutex);
        qInstallMessageHandler(previousHandler);
        previousHandler = nullptr;
    }
#ifdef Q_OS_WIN
    m_data->completeCheckpoint();
#endif
    if (m_data->options.installMessageHandler)
        snow_diag_shutdown();
    QFile::remove(m_data->markerPath);
}

bool DiagnosticsService::initialize(DiagnosticsOptions options) {
    shutdown();
    return startPrepared(DiagnosticsStartup(std::move(options)));
}

bool DiagnosticsService::startPrepared(DiagnosticsStartup&& startup) {
    if (!startup.m_data)
        return false;
    const auto current = sessionSnapshot();
    {
        std::lock_guard lock(current->mutex);
        if (current->running)
            return false;
    }
    const auto session = std::make_shared<Impl>(*this, std::move(*startup.m_data));
    startup.m_data.reset();
    auto& impl = *session;
    if (!impl.sessionLock || !impl.sessionLock->isLocked()) {
        publishSession(session);
        impl.notify();
        return false;
    }
    impl.running = true;
    // Publish only after all immutable session data is prepared. Calls already using
    // the stopped session keep it alive until they release their own snapshot.
    publishSession(session);
    impl.worker = std::thread([session] {
        snow_shot::platform::applyApplicationQoSToCurrentThread();
        session->loop();
    });
    if (impl.options.installMessageHandler) {
        std::lock_guard<std::mutex> lock(handlerMutex);
        installedService = this;
        consoleOutput = impl.options.mirrorToConsole;
        if (!impl.earlyHandler)
            previousHandler = qInstallMessageHandler(messageHandler);
        impl.ownsHandler = true;
    }
    record(QtInfoMsg, QStringLiteral("snow_shot.app"), QStringLiteral("session.start"), {},
           {{QStringLiteral("product"), app::edition::productId()},
            {QStringLiteral("crash_capture_available"), status().crashCaptureAvailable},
            {QStringLiteral("version"), impl.options.version},
            {QStringLiteral("revision"), impl.options.revision},
            {QStringLiteral("build"), impl.options.buildConfiguration},
            {QStringLiteral("qt"), QString::fromLatin1(qVersion())},
            {QStringLiteral("os"), QSysInfo::prettyProductName()},
            {QStringLiteral("arch"), QSysInfo::currentCpuArchitecture()}});
    if (!impl.collectorError.isEmpty())
        record(QtWarningMsg, QStringLiteral("snow_shot.diagnostics"),
               QStringLiteral("crash.capture_unavailable"), {},
               {{QStringLiteral("stage"), QStringLiteral("startup")}});
    requestMaintenance();
    if (impl.options.waitForInitialFlush)
        static_cast<void>(flush());
    std::lock_guard<std::mutex> lock(impl.mutex);
    return impl.running && !impl.stopping;
}

DiagnosticsOptions DiagnosticsService::options() const {
    return sessionSnapshot()->options;
}

void DiagnosticsService::shutdown() {
    const auto session = sessionSnapshot();
    auto& impl = *session;
    if (!impl.running)
        return;
    if (impl.ownsHandler) {
        std::lock_guard<std::mutex> lock(handlerMutex);
        if (installedService == this) {
            qInstallMessageHandler(previousHandler);
            installedService = nullptr;
            previousHandler = nullptr;
        }
    }
    {
        std::lock_guard<std::mutex> lock(impl.mutex);
        impl.stop();
    }
    impl.wake.notify_all();
    if (impl.worker.joinable())
        impl.worker.join();
#ifdef Q_OS_WIN
    impl.completeCheckpoint();
#endif
    impl.storage.recoverySourceLocks.clear();
    impl.storage.remove(impl.markerPath);
    {
        std::lock_guard<std::mutex> lock(impl.mutex);
        impl.running = false;
    }
    impl.sessionLock.reset();
    if (impl.ownsHandler)
        snow_diag_shutdown();
    impl.emergencyLock.reset();
    impl.collector.reset();
}

DiagnosticsStatus DiagnosticsService::status() const {
    const auto session = sessionSnapshot();
    std::lock_guard<std::mutex> lock(session->stateMutex);
    auto status = session->state;
    if (!session->segmentError.isEmpty())
        status.lastError = session->segmentError;
    return status;
}
QStringList DiagnosticsService::directories() const {
    return sessionSnapshot()->roots;
}
QString DiagnosticsService::crashPipeName() const {
    return sessionSnapshot()->pipe;
}
QProcessEnvironment DiagnosticsService::childProcessEnvironment() const {
    const auto session = sessionSnapshot();
    auto environment = QProcessEnvironment::systemEnvironment();
    const auto pipeKey = QStringLiteral("SNOW_SHOT_CRASHPAD_PIPE");
    const auto sessionKey = QStringLiteral("SNOW_SHOT_DIAGNOSTICS_SESSION");
    environment.remove(pipeKey);
    environment.remove(sessionKey);
    {
        std::lock_guard<std::mutex> lock(session->stateMutex);
        if (session->state.crashCaptureAvailable && !session->pipe.isEmpty())
            environment.insert(pipeKey, session->pipe);
    }
    if (!session->state.sessionId.isEmpty())
        environment.insert(sessionKey, session->state.sessionId);
    return environment;
}
QString DiagnosticsService::crashCaptureDirectory() const {
    return sessionSnapshot()->captureDatabase;
}

DiagnosticsService::ConsoleAction
DiagnosticsService::record(QtMsgType level, const QString& category, const QString& event,
                           const QString& message, const QJsonObject& fields,
                           const QMessageLogContext& context) noexcept {
    if (level == QtFatalMsg)
        qtFatal("logger.fatal", context);
    if (insideRecord)
        return ConsoleAction::Suppress;
    try {
        const auto session = sessionSnapshot();
        const auto origin =
            session.get() == Impl::currentWriter ? TaskOrigin::Writer : TaskOrigin::Application;
        return session->enqueue(level, category, event, message, fields, context, origin);
    } catch (...) {
        constexpr char failure[] = "{\"level\":\"ERROR\",\"event\":\"logger.failure\"}\n";
        snow_diag_emergency(failure, sizeof(failure) - 1);
        return ConsoleAction::Suppress;
    }
}

bool DiagnosticsService::flush(std::chrono::milliseconds timeout) {
    const auto session = sessionSnapshot();
    auto promise = std::make_shared<std::promise<bool>>();
    auto future = promise->get_future();
    {
        std::lock_guard<std::mutex> lock(session->mutex);
        if (!session->running || session->stopping || !session->queue.canPostBarrier())
            return false;
        session->queue.post([session, promise] {
            const bool flushed = session->flushOutput();
            std::lock_guard<std::mutex> stateLock(session->stateMutex);
            promise->set_value(flushed && !session->writeFailed && session->state.loggingAvailable);
        });
    }
    session->wake.notify_one();
    if (future.wait_for(timeout) != std::future_status::ready)
        return false;
    try {
        return future.get();
    } catch (...) {
        return false;
    }
}

void DiagnosticsService::requestMaintenance() {
    const auto session = sessionSnapshot();
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->running || session->stopping || session->maintenancePending)
        return;
    session->maintenancePending = true;
    session->queue.post([session] {
        {
            std::lock_guard<std::mutex> lock(session->mutex);
            session->maintenancePending = false;
        }
        session->maintenance();
    });
    session->wake.notify_one();
}

std::shared_future<LogExportResult> DiagnosticsService::exportDay(const QDate& date) {
    return startExport(date);
}

std::shared_future<LogExportResult> DiagnosticsService::exportLogs() {
    return startExport(std::nullopt);
}

std::shared_future<LogExportResult> DiagnosticsService::startExport(std::optional<QDate> date) {
    if (date)
        record(QtInfoMsg, QStringLiteral("snow_shot.diagnostics"),
               QStringLiteral("export.snapshot"));
    const auto session = sessionSnapshot();
    auto request = std::make_shared<Impl::ExportRequest>(date);
    auto future = request->completion.get_future().share();
#ifdef Q_OS_WIN
    const auto applicationDirectory = QCoreApplication::applicationDirPath();
    try {
        const auto now = session->currentTime();
        request->from = date.value_or(now.date().addDays(-6)).startOfDay(now.timeZone());
        request->until = date ? date->addDays(1).startOfDay(now.timeZone()) : now.addMSecs(1);
    } catch (...) {
        request->completion.set_value(Impl::exportUnavailable());
        return future;
    }
#endif
    {
        std::lock_guard lock(session->mutex);
        {
            std::lock_guard stateLock(session->stateMutex);
            if (!session->running || session->stopping || session->state.exporting ||
                (date && !date->isValid())) {
                request->completion.set_value(Impl::exportUnavailable());
                return future;
            }
            session->state.exporting = true;
        }
        try {
            request->activity = runtime::RuntimeActivityTracker::shared().acquire();
#ifdef Q_OS_WIN
            session->collectingEvents = request;
            // A slow Windows event provider must not delay the writer or session shutdown.
            std::thread([weak = std::weak_ptr<Impl>(session),
                         reader = session->options.windowsEventReader, applicationDirectory,
                         from = request->from, until = request->until] {
                QJsonObject events;
                try {
                    events = collectWindowsEvents(from, until, applicationDirectory, reader);
                } catch (...) {
                }
                if (const auto impl = weak.lock()) {
                    std::lock_guard lock(impl->mutex);
                    if (auto pending = std::exchange(impl->collectingEvents, {})) {
                        pending->windowsEvents = std::move(events);
                        impl->queueExport(pending);
                    }
                }
            }).detach();
#else
            session->queueExport(request);
#endif
        } catch (...) {
#ifdef Q_OS_WIN
            session->collectingEvents.reset();
            if (request->from.isValid() && request->until.isValid()) {
                session->queueExport(request);
            } else
#endif
            {
                session->finishExport(*request, Impl::exportUnavailable());
            }
        }
    }
    session->notify();
    return future;
}

void DiagnosticsService::discardSnapshot(const QString& path) {
    const auto session = sessionSnapshot();
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->running || session->stopping)
        return;
    session->queue.post([session, path] {
        if (session->storage.pendingSnapshot != path)
            return;
        session->storage.pendingSnapshot.clear();
        session->snapshotLock.reset();
        if (session->storage.remove(path))
            QDir().rmdir(QFileInfo(path).absolutePath());
        session->maintenance();
    });
    session->wake.notify_one();
}

void DiagnosticsService::protectSnapshot(const QString& path) {
    const auto session = sessionSnapshot();
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->running || session->stopping)
        return;
    session->queue.post([session, path] {
        session->storage.protectedSnapshot = path;
        session->storage.pendingSnapshot.clear();
        QSaveFile publication(
            QDir(session->state.directory).filePath(QStringLiteral("clipboard-snapshot.json")));
        const QByteArray data =
            QJsonDocument(QJsonObject{{QStringLiteral("path"),
                                       QDir(session->state.directory).relativeFilePath(path)}})
                .toJson(QJsonDocument::Compact);
        if (!publication.open(QIODevice::WriteOnly) || publication.write(data) != data.size() ||
            !publication.commit()) {
            session->fail(QString::fromUtf8(
                QT_TRANSLATE_NOOP("DiagnosticsService", "The log snapshot could not be saved")));
        }
        session->snapshotLock.reset();
        session->maintenance();
    });
    session->wake.notify_one();
}

void logEvent(const QString& category, const QString& event, const QJsonObject& fields,
              QtMsgType level) noexcept {
    DiagnosticsService::instance().record(level, category, event, {}, fields);
}
} // namespace snow_shot::diagnostics
