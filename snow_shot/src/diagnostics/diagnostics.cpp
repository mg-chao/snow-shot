#include "snow_shot/app/edition.h"
#include "snow_shot/platform/applicationqos.h"
#include "snow_shot/diagnostics/diagnostics.h"
#include "snow_shot/runtime/runtimeactivitytracker.h"
#include "diagnosticsbridge.h"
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
#include <QSet>
#include <QSysInfo>
#include <QThread>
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
#include <deque>
#include <limits>
#include <map>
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
constexpr qsizetype kRecordLimit = 16 * 1024;
std::mutex handlerMutex;
DiagnosticsService* installedService = nullptr;
QtMessageHandler previousHandler = nullptr;
bool consoleOutput = true;
thread_local bool insideHandler = false;
thread_local bool insideRecord = false;

bool linked(const QString& path) {
    const QFileInfo info(path);
#ifdef Q_OS_WIN
    const DWORD attributes = GetFileAttributesW(reinterpret_cast<LPCWSTR>(path.utf16()));
    if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        return true;
    }
#endif
    return info.isSymLink();
}

bool safePath(const QString& path) {
    QString current = QFileInfo(path).absoluteFilePath();
    for (;;) {
        if (linked(current)) {
            return false;
        }
        const QString parent = QFileInfo(current).absolutePath();
        if (parent == current) {
            return true;
        }
        current = parent;
    }
}

bool prepareDirectory(const QString& path) {
    return !path.isEmpty() && QDir::isAbsolutePath(path) && safePath(path) && QDir().mkpath(path) &&
           safePath(path);
}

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
    for (const auto& day : root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (QDate::fromString(day.fileName(), Qt::ISODate).toString(Qt::ISODate) !=
                day.fileName() ||
            linked(day.absoluteFilePath()))
            continue;
        for (const auto& file :
             QDir(day.absoluteFilePath()).entryInfoList({QStringLiteral("*.log")}, QDir::Files)) {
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

QString severity(QtMsgType type) {
    switch (type) {
    case QtDebugMsg:
        return QStringLiteral("DEBUG");
    case QtInfoMsg:
        return QStringLiteral("INFO");
    case QtWarningMsg:
        return QStringLiteral("WARN");
    case QtCriticalMsg:
        return QStringLiteral("ERROR");
    case QtFatalMsg:
        return QStringLiteral("FATAL");
    }
    return QStringLiteral("INFO");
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
    insideHandler = true;
    try {
        std::lock_guard<std::mutex> lock(handlerMutex);
        if (installedService != nullptr) {
            installedService->record(type, QString::fromUtf8(context.category),
                                     QStringLiteral("qt.message"), message, {}, context);
        }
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
    insideHandler = false;
}

struct Artifact {
    QString path;
    QDate date;
    qint64 bytes = 0;
    bool snapshot = false;
    bool text = false;
    bool protectedFile = false;
    QString reportId;
    std::shared_ptr<CrashCollector> collector;
    bool liveSession = false;
    QJsonObject reportContext = {};
    QDateTime reportCreated = {};
    QDateTime modified = {};

    QJsonObject dumpSummary() const {
        QJsonObject context = reportContext;
        context.insert(QStringLiteral("dump_id"), reportId);
        context.insert(QStringLiteral("created"),
                       reportCreated.toUTC().toString(Qt::ISODateWithMs));
        context.insert(QStringLiteral("exception_status"),
                       context.contains(QStringLiteral("exception_code"))
                           ? QStringLiteral("available")
                           : QStringLiteral("unavailable"));
        return context;
    }
#ifdef Q_OS_WIN
    enum class Evidence { None, Checkpoint, ExitRecord };
    Evidence evidence = Evidence::None;
    QString sessionId = {};
#endif
};

#ifdef Q_OS_WIN
void extendCheckpointRetention(QVector<Artifact>& files) {
    using Age = std::pair<QDate, QDateTime>;
    QHash<QString, Age> sessionAges;
    QHash<QString, Age> exitAges;
    Age newestExit;
    for (const auto& file : std::as_const(files)) {
        if (file.sessionId.isEmpty() || file.evidence == Artifact::Evidence::Checkpoint)
            continue;
        const Age age{file.date, file.modified};
        const bool isExit = file.evidence == Artifact::Evidence::ExitRecord;
        auto& latest = (isExit ? exitAges : sessionAges)[file.sessionId];
        latest = std::max(latest, age);
        if (isExit)
            newestExit = std::max(newestExit, age);
    }

    for (auto& file : files) {
        if (file.evidence != Artifact::Evidence::Checkpoint)
            continue;
        auto age = std::max(Age{file.date, file.modified}, sessionAges.value(file.sessionId));
        // The handler writes the exit record under the original run ID after the process
        // ends, even when a storage move has since changed the logging session ID.
        if (age < newestExit && safePath(file.path)) {
            const auto checkpoint = readSessionCheckpoint(file.path);
            const auto run = checkpoint.value(QStringLiteral("run_id")).toString();
            age = std::max(age, exitAges.value(run));
        }
        file.date = age.first;
        file.modified = age.second;
    }
}
#endif

struct CrashReportScan {
    void add(CrashReportListing::Status status) {
        switch (status) {
        case CrashReportListing::Status::Complete:
            ++complete;
            break;
        case CrashReportListing::Status::Partial:
            ++partial;
            break;
        case CrashReportListing::Status::Failed:
            ++failed;
            break;
        }
    }

    QJsonObject summary() const {
        const auto status = partial || (complete && failed) ? QStringLiteral("partial")
                            : failed                        ? QStringLiteral("read_failed")
                            : complete                      ? QStringLiteral("complete")
                                                            : QStringLiteral("no_database");
        return {{QStringLiteral("status"), status},
                {QStringLiteral("databases_read"), complete},
                {QStringLiteral("databases_partially_read"), partial},
                {QStringLiteral("databases_failed"), failed}};
    }

    int complete = 0;
    int partial = 0;
    int failed = 0;
};

qint64 treeBytes(const QString& path) {
    if (linked(path)) {
        return 0;
    }
    qint64 bytes = 0;
    for (const QFileInfo& entry :
         QDir(path).entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden)) {
        if (!linked(entry.absoluteFilePath())) {
            bytes += entry.isDir() ? treeBytes(entry.absoluteFilePath()) : entry.size();
        }
    }
    return bytes;
}
} // namespace

struct DiagnosticsStartup::Data {
    DiagnosticsOptions options;
    DiagnosticsStatus state;
    QStringList roots;
    QStringList crashDatabases;
    QString captureDatabase;
    QString pipe;
    QString collectorError;
    QString emergencyPath;
    QString markerPath;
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
                          options.clock().toUTC().toString(Qt::ISODateWithMs));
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
    struct Task {
        Task() = default;
        Task(QByteArray value, QDate day, QtMsgType severity, std::function<void()> work,
             bool restartsQuiet = false)
            : record(std::move(value)), date(day), level(severity), command(std::move(work)),
              activity(runtime::RuntimeActivityTracker::shared().acquire(restartsQuiet)) {}
        QByteArray record;
        QDate date;
        QtMsgType level = QtInfoMsg;
        std::function<void()> command;
        runtime::RuntimeActivityLease activity;
    };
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
    QString protectedSnapshot;
    QString pendingSnapshot;
    std::unique_ptr<QLockFile> outputLock;
    std::unique_ptr<QLockFile> snapshotLock;
    QHash<QString, std::shared_ptr<CrashCollector>> archiveCollectors;
    QSet<QString> reportedCrashes;
    std::map<QString, std::unique_ptr<QLockFile>> recoverySourceLocks;
    QFile output;
    QDate outputDate;
    quint64 part = 0;
    std::mutex mutex;
#ifdef Q_OS_WIN
    std::shared_ptr<ExportRequest> collectingEvents;
#endif
    std::condition_variable wake;
    std::deque<Task> tasks;
    qsizetype queuedBytes = 0;
    qsizetype queuedRecords = 0;
    quint64 sequence = 0;
    quint64 dropped = 0;
    quint64 reportedDrops = 0;
    bool stopping = false;
    bool running = false;
    bool budgetBlocked = false;
    bool ownsHandler = false;
    bool rotated = false;
    bool maintenancePending = false;
    bool maintenanceRunning = false;
    bool writeFailed = false;
    std::chrono::steady_clock::time_point lastFlush;
    std::chrono::steady_clock::time_point lastWake;
    QDateTime lastWallTime;
    std::thread worker;
    std::chrono::steady_clock::time_point lastMaintenance;
    QDate maintenanceDate;
    QMap<QDate, qint64> dailyBytes;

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
    bool remove(const QString& path) {
        return safePath(path) &&
               (!QFileInfo::exists(path) ||
                (options.removeFile ? options.removeFile(path) : QFile::remove(path)));
    }
    bool active(const QString& root, const QString& session) const {
        if (root == state.directory && session == state.sessionId) {
            return true;
        }
        const auto path = QDir(root).filePath(QStringLiteral("session-%1.lock").arg(session));
#ifdef Q_OS_WIN
        if (GetFileAttributesW(reinterpret_cast<LPCWSTR>(path.utf16())) ==
            INVALID_FILE_ATTRIBUTES) {
            const auto error = GetLastError();
            if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
                return false;
        }
#endif
        QLockFile lock(path);
        lock.setStaleLockTime(0);
        return !lock.tryLock(0);
    }
    bool fileActive(const QString& path) const {
        if (recoverySourceLocks.contains(path))
            return true;
        QLockFile lock(path + QStringLiteral(".lock"));
        lock.setStaleLockTime(0);
        return !lock.tryLock(0);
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
            for (const auto& file :
                 QDir(root).entryInfoList({QStringLiteral("session-*.open")}, QDir::Files)) {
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
                        recoverySourceLocks.emplace(path, std::move(lock));
                    }
                    recovery.protectedSources = std::move(sources);
                }
            }
        }
        // Opening or rotating an output segment may prune evidence for any stale session.
        // Checkpoint all tails before the first write and retire each marker only after a flush.
        for (const auto& recovery : pending) {
            const auto now = options.clock();
            const auto record = [&] {
                std::lock_guard lock(mutex);
                const bool completed =
                    recovery.fields.value(QStringLiteral("shutdown_completed")).toBool();
                return encode(completed ? QtInfoMsg : QtWarningMsg,
                              QStringLiteral("snow_shot.diagnostics"),
                              completed ? QStringLiteral("session.completed_shutdown")
                                        : QStringLiteral("session.unexpected_termination"),
                              {}, recovery.fields, {}, now);
            }();
            if (write({record, now.date(), QtWarningMsg, {}}) && output.flush() &&
                remove(recovery.marker)) {
                for (const auto& path : recovery.protectedSources)
                    recoverySourceLocks.erase(path);
            }
        }
    }
    QByteArray encode(QtMsgType level, const QString& category, const QString& event,
                      const QString& message, const QJsonObject& fields,
                      const QMessageLogContext& context, const QDateTime& now) {
        QJsonObject record{
            {QStringLiteral("time"), now.toString(Qt::ISODateWithMs)},
            {QStringLiteral("level"), severity(level)},
            {QStringLiteral("category"), category.left(128)},
            {QStringLiteral("event"), event.left(128)},
            {QStringLiteral("pid"), QCoreApplication::applicationPid()},
            {QStringLiteral("tid"),
             QString::number(reinterpret_cast<quintptr>(QThread::currentThreadId()))},
            {QStringLiteral("session"), state.sessionId},
            {QStringLiteral("sequence"), static_cast<qint64>(++sequence)},
            {QStringLiteral("message"), DiagnosticsService::sanitize(message.left(8192))}};
        QJsonObject safeFields;
        // Callers supply metadata only; deny content-bearing keys as a second boundary.
        static const QSet<QString> allowed{QStringLiteral("restore_presentation"),
                                           QStringLiteral("backend_preference"),
                                           QStringLiteral("format"),
                                           QStringLiteral("codec"),
                                           QStringLiteral("hardware"),
                                           QStringLiteral("fps"),
                                           QStringLiteral("quality"),
                                           QStringLiteral("encoding_preset"),
                                           QStringLiteral("post_processing"),
                                           QStringLiteral("first_frame"),
                                           QStringLiteral("end_frame"),
                                           QStringLiteral("start_us"),
                                           QStringLiteral("end_us"),
                                           QStringLiteral("speed_percent"),
                                           QStringLiteral("export_attempt"),
                                           QStringLiteral("cache_hit"),
                                           QStringLiteral("action"),
                                           QStringLiteral("detached"),
                                           QStringLiteral("foreground_is_self"),
                                           QStringLiteral("frames_received"),
                                           QStringLiteral("frames_accepted"),
                                           QStringLiteral("receive_timeouts"),
                                           QStringLiteral("duplicate_frames"),
                                           QStringLiteral("invalid_frames"),
                                           QStringLiteral("mailbox_replaced"),
                                           QStringLiteral("pool_unavailable"),
                                           QStringLiteral("dropped_events"),
                                           QStringLiteral("pixel_format"),
                                           QStringLiteral("stride_bytes"),
                                           QStringLiteral("duplicate"),
                                           QStringLiteral("expected_width"),
                                           QStringLiteral("expected_height"),
                                           QStringLiteral("changed"),
                                           QStringLiteral("fatal"),
                                           QStringLiteral("selection"),
                                           QStringLiteral("physical_selection"),
                                           QStringLiteral("overlay_rect"),
                                           QStringLiteral("thumbnail_visible"),
                                           QStringLiteral("restore_colors"),
                                           QStringLiteral("mode"),
                                           QStringLiteral("dpr"),
                                           QStringLiteral("display_index"),
                                           QStringLiteral("target_is_self"),
                                           QStringLiteral("capture_is_self"),
                                           QStringLiteral("target_found"),
                                           QStringLiteral("inactive_scroll_enabled"),
                                           QStringLiteral("preview_received"),
                                           QStringLiteral("reason"),
                                           QStringLiteral("operation"),
                                           QStringLiteral("stage"),
                                           QStringLiteral("queue_ms"),
                                           QStringLiteral("worker_ms"),
                                           QStringLiteral("initialization_ms"),
                                           QStringLiteral("inference_ms"),
                                           QStringLiteral("render_ms"),
                                           QStringLiteral("x"),
                                           QStringLiteral("y"),
                                           QStringLiteral("scale"),
                                           QStringLiteral("refresh_rate"),
                                           QStringLiteral("width"),
                                           QStringLiteral("height"),
                                           QStringLiteral("priority"),
                                           QStringLiteral("pending_count"),
                                           QStringLiteral("running_count"),
                                           QStringLiteral("slot_count"),
                                           QStringLiteral("shared_memory_bytes"),
                                           QStringLiteral("request_kind"),
                                           QStringLiteral("duration_ms"),
                                           QStringLiteral("attempt_group_id"),
                                           QStringLiteral("attempt"),
                                           QStringLiteral("source_index"),
                                           QStringLiteral("hresult"),
                                           QStringLiteral("code"),
                                           QStringLiteral("status"),
                                           QStringLiteral("backend"),
                                           QStringLiteral("preferred_backend"),
                                           QStringLiteral("display_backends"),
                                           QStringLiteral("version"),
                                           QStringLiteral("revision"),
                                           QStringLiteral("build"),
                                           QStringLiteral("qt"),
                                           QStringLiteral("os"),
                                           QStringLiteral("arch"),
                                           QStringLiteral("count"),
                                           QStringLiteral("child_pid"),
                                           QStringLiteral("program"),
                                           QStringLiteral("working_directory"),
                                           QStringLiteral("program_exists"),
                                           QStringLiteral("working_directory_exists"),
                                           QStringLiteral("exit_code"),
                                           QStringLiteral("exit_code_hex"),
                                           QStringLiteral("shutdown_completed"),
                                           QStringLiteral("exit_signal"),
                                           QStringLiteral("native_exit_reason"),
                                           QStringLiteral("outcome"),
                                           QStringLiteral("dump_id"),
                                           QStringLiteral("dump_file"),
                                           QStringLiteral("created"),
                                           QStringLiteral("previous_session"),
                                           QStringLiteral("previous_started"),
                                           QStringLiteral("previous_pid"),
                                           QStringLiteral("last_event"),
                                           QStringLiteral("last_event_time"),
                                           QStringLiteral("last_fatal_event"),
                                           QStringLiteral("last_fatal_time"),
                                           QStringLiteral("crash_capture_available"),
                                           QStringLiteral("process_id"),
                                           QStringLiteral("process_role"),
                                           QStringLiteral("crash_session"),
                                           QStringLiteral("thread_id"),
                                           QStringLiteral("exception_status"),
                                           QStringLiteral("exception_code"),
                                           QStringLiteral("exception_address")};
        const bool captureTimeout =
            category == u"snow_shot.capture" && event == u"capture.first_frame_timeout";
        for (auto it = fields.begin(); it != fields.end(); ++it) {
            const bool timeoutField =
                captureTimeout && (it.key() == u"target" || it.key() == u"elapsed_ms" ||
                                   it.key() == u"budget_ms" || it.key() == u"blocking_call");
            if ((allowed.contains(it.key()) || timeoutField) && !it.value().isObject() &&
                !it.value().isArray()) {
                safeFields.insert(it.key(), it.value().isString()
                                                ? QJsonValue(DiagnosticsService::sanitize(
                                                      it.value().toString().left(512)))
                                                : it.value());
            }
        }
        record.insert(QStringLiteral("fields"), safeFields);
        if (context.file != nullptr) {
            QString source = QString::fromUtf8(context.file).replace(u'\\', u'/');
            const qsizetype project = source.indexOf(QStringLiteral("snow_shot/"));
            source = project >= 0 ? source.mid(project) : QFileInfo(source).fileName();
            record.insert(QStringLiteral("source"), source.left(512));
            record.insert(QStringLiteral("line"), context.line);
        }
        QByteArray bytes = QJsonDocument(record).toJson(QJsonDocument::Compact);
        if (bytes.size() >= kRecordLimit) {
            record.insert(QStringLiteral("message"), QStringLiteral("[record truncated]"));
            record.insert(QStringLiteral("fields"), QJsonObject{});
            record.insert(QStringLiteral("truncated"), true);
            bytes = QJsonDocument(record).toJson(QJsonDocument::Compact);
        }
        return bytes + '\n';
    }
    void internal(QtMsgType level, const QString& event, const QJsonObject& fields = {}) {
        owner.record(level, QStringLiteral("snow_shot.diagnostics"), event, {}, fields);
    }
    bool write(const Task& task) {
        if (task.record.isEmpty())
            return false;
        if (budgetBlocked) {
            std::lock_guard<std::mutex> lock(mutex);
            ++dropped;
            std::lock_guard<std::mutex> stateLock(stateMutex);
            state.droppedRecords = dropped;
            return false;
        }
        if (owner.status().bytes + task.record.size() > options.totalBytes ||
            dailyBytes.value(task.date) + task.record.size() > options.dailyBytes) {
            maintenance(task.record.size(), task.date);
            if (budgetBlocked)
                return false;
        }
        if (!output.isOpen() || outputDate != task.date ||
            output.size() + task.record.size() > options.segmentBytes) {
            output.close();
            outputLock.reset();
            if (!maintenanceRunning)
                maintenance(task.record.size());
            if (budgetBlocked)
                return false;
            const QString directory =
                QDir(state.directory).filePath(task.date.toString(Qt::ISODate));
            if (!prepareDirectory(directory)) {
                fail(QString::fromUtf8(
                    QT_TRANSLATE_NOOP("DiagnosticsService", "The log directory is not writable")));
                return false;
            }
            output.setFileName(QDir(directory).filePath(QStringLiteral("snow-shot-%1-%2.log")
                                                            .arg(state.sessionId)
                                                            .arg(++part, 6, 10, u'0')));
            outputLock = std::make_unique<QLockFile>(output.fileName() + QStringLiteral(".lock"));
            outputLock->setStaleLockTime(0);
            if (!safePath(output.fileName()) || !outputLock->tryLock(0) ||
                !output.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
                fail(QString::fromUtf8(
                    QT_TRANSLATE_NOOP("DiagnosticsService", "The log file could not be opened")));
                std::lock_guard<std::mutex> lock(stateMutex);
                state.loggingAvailable = false;
                return false;
            }
            outputDate = task.date;
            {
                std::lock_guard<std::mutex> lock(stateMutex);
                state.currentFile = output.fileName();
                state.loggingAvailable = true;
            }
            rotated = true;
        }
        const bool success = options.appendFile ? options.appendFile(output.fileName(), task.record)
                                                : output.write(task.record) == task.record.size();
        if (!success) {
            writeFailed = true;
            snow_diag_emergency(task.record.constData(), static_cast<size_t>(task.record.size()));
            fail(QString::fromUtf8(QT_TRANSLATE_NOOP(
                "DiagnosticsService", "Writing the log file failed. Check available disk space")));
            std::lock_guard<std::mutex> lock(stateMutex);
            state.loggingAvailable = false;
        } else {
            std::lock_guard<std::mutex> lock(stateMutex);
            state.bytes += task.record.size();
            state.loggingAvailable = true;
            dailyBytes[task.date] += task.record.size();
        }
        if (rotated) {
            notify();
        }
        return success;
    }

    QVector<Artifact> artifacts(CrashReportScan* scan = nullptr) {
        QVector<Artifact> result;
        static const QRegularExpression logName(
            QStringLiteral("^snow-shot-([a-f0-9]{32})-[0-9]{6,}\\.log$"));
        static const QRegularExpression emergencyName(
            QStringLiteral("^emergency-([a-f0-9]{32})\\.log$"));
        for (const QString& root : roots) {
            if (!safePath(root) || !QFileInfo(root).isDir()) {
                continue;
            }
            for (const QFileInfo& day :
                 QDir(root).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
                const QDate date = QDate::fromString(day.fileName(), Qt::ISODate);
                if (!date.isValid() || date.toString(Qt::ISODate) != day.fileName() ||
                    linked(day.absoluteFilePath())) {
                    continue;
                }
                for (const QFileInfo& file :
                     QDir(day.absoluteFilePath()).entryInfoList(QDir::Files)) {
                    const auto match = logName.match(file.fileName());
                    const auto emergency = emergencyName.match(file.fileName());
                    if ((match.hasMatch() || emergency.hasMatch()) &&
                        !linked(file.absoluteFilePath())) {
                        const auto path = file.absoluteFilePath();
                        // Windows directory entries may have stale sizes while a log is open.
                        const auto size = output.isOpen() && path == output.fileName()
                                              ? output.size()
                                              : QFileInfo(path).size();
                        result.push_back({path,
                                          date,
                                          size,
                                          false,
                                          true,
                                          fileActive(file.absoluteFilePath()),
                                          {},
                                          {}});
                        result.back().liveSession = result.back().protectedFile;
                        result.back().modified = file.lastModified();
#ifdef Q_OS_WIN
                        result.back().sessionId =
                            match.hasMatch() ? match.captured(1) : emergency.captured(1);
#endif
                    }
                }
            }
            const QStringList rootPatterns{
                QStringLiteral("emergency-*.log"),
#ifdef Q_OS_WIN
                QStringLiteral("session-*.state"),
#endif
            };
#ifdef Q_OS_WIN
            static const QRegularExpression checkpointName(
                QStringLiteral(R"(^session-([0-9a-f]{32})\.state$)"));
#endif
            for (const QFileInfo& file : QDir(root).entryInfoList(rootPatterns, QDir::Files)) {
                const auto match = emergencyName.match(file.fileName());
                if (match.hasMatch() && !linked(file.absoluteFilePath())) {
                    result.push_back({file.absoluteFilePath(),
                                      file.lastModified().date(),
                                      QFileInfo(file.absoluteFilePath()).size(),
                                      false,
                                      true,
                                      active(root, match.captured(1)),
                                      {},
                                      {}});
                    result.back().liveSession = result.back().protectedFile;
                    result.back().modified = file.lastModified();
#ifdef Q_OS_WIN
                    result.back().sessionId = match.captured(1);
#endif
                    continue;
                }
#ifdef Q_OS_WIN
                const auto checkpointMatch = checkpointName.match(file.fileName());
                if (!checkpointMatch.hasMatch() || linked(file.absoluteFilePath()))
                    continue;
                Artifact entry{file.absoluteFilePath(),
                               file.lastModified().date(),
                               file.size(),
                               false,
                               false,
                               false,
                               {},
                               {}};
                entry.evidence = Artifact::Evidence::Checkpoint;
                entry.sessionId = checkpointMatch.captured(1);
                entry.modified = file.lastModified();
                // Maintenance only needs to check a session lock when it evicts the checkpoint.
                if (scan)
                    entry.liveSession = active(root, entry.sessionId);
                result.append(entry);
#endif
            }
            const QString exports = QDir(root).filePath(QStringLiteral("exports"));
            QString publishedSnapshot;
            const QString publicationPath =
                QDir(root).filePath(QStringLiteral("clipboard-snapshot.json"));
            if (safePath(publicationPath)) {
                QFile publication(publicationPath);
                if (publication.open(QIODevice::ReadOnly)) {
                    publishedSnapshot = QJsonDocument::fromJson(publication.read(4096))
                                            .object()
                                            .value(QStringLiteral("path"))
                                            .toString();
                }
            }
            if (safePath(exports)) {
                for (const QFileInfo& folder :
                     QDir(exports).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
                    const QString name = folder.fileName();
                    const QDate date = QDate::fromString(name.left(10), Qt::ISODate);
                    static const QRegularExpression exportName(
                        QStringLiteral("^[0-9]{4}-[0-9]{2}-[0-9]{2}-[a-f0-9]{32}$"));
                    if (!date.isValid() || !exportName.match(name).hasMatch() ||
                        !safePath(folder.absoluteFilePath())) {
                        continue;
                    }
                    const QStringList names{
                        QStringLiteral("snow-shot-%1.log").arg(date.toString(Qt::ISODate)),
                        QStringLiteral("snow-shot-logs-*.zip")};
                    for (const QFileInfo& snapshot :
                         QDir(folder.absoluteFilePath()).entryInfoList(names, QDir::Files)) {
                        const QString file = snapshot.absoluteFilePath();
                        if (!safePath(file))
                            continue;
                        result.push_back(
                            {file,
                             date,
                             QFileInfo(file).size(),
                             true,
                             false,
                             file == protectedSnapshot || file == pendingSnapshot ||
                                 QDir(root).relativeFilePath(file) == publishedSnapshot ||
                                 fileActive(file),
                             {},
                             {}});
                        result.back().modified = snapshot.lastModified();
                    }
                }
            }
        }
        for (const QString& database : crashDatabases) {
#ifdef Q_OS_WIN
            static const QRegularExpression exitName(
                QStringLiteral(R"(^exit-([0-9a-f]{32})\.record$)"));
            if (safePath(database)) {
                for (const auto& file :
                     QDir(database).entryInfoList({QStringLiteral("exit-*.record")}, QDir::Files)) {
                    const auto match = exitName.match(file.fileName());
                    if (!match.hasMatch() || linked(file.absoluteFilePath()))
                        continue;
                    Artifact entry{file.absoluteFilePath(),
                                   file.lastModified().date(),
                                   file.size(),
                                   false,
                                   false,
                                   false,
                                   {},
                                   {}};
                    entry.evidence = Artifact::Evidence::ExitRecord;
                    entry.sessionId = match.captured(1);
                    entry.modified = file.lastModified();
                    result.append(entry);
                }
            }
#endif
            auto reportCollector = collector;
            if (!reportCollector || database != captureDatabase) {
                const bool safeDatabase = safePath(database);
                const QFileInfo info(database);
                if (!safeDatabase || !info.isDir()) {
                    archiveCollectors.remove(database);
                    // Fallback roots normally have no database. A configured database or an
                    // existing, unusable entry is evidence of an incomplete scan.
                    if (scan && (!safeDatabase || info.exists() ||
                                 database == options.crashCaptureDirectory)) {
                        scan->add(CrashReportListing::Status::Failed);
                    }
                    continue;
                }
                reportCollector = archiveCollectors.value(database);
                if (!reportCollector) {
                    reportCollector = makeCrashCollector();
                    QString error;
                    if (!reportCollector->initialize(database, {}, {}, &error)) {
                        if (scan)
                            scan->add(CrashReportListing::Status::Failed);
                        continue;
                    }
                    archiveCollectors.insert(database, reportCollector);
                }
            }
            if (reportCollector) {
                auto listing = reportCollector->listReports();
                for (const CrashReport& report : listing.reports) {
                    if (safePath(report.path)) {
                        result.push_back({report.path, report.created.toLocalTime().date(),
                                          report.bytes, false, false, false, report.id,
                                          reportCollector});
                        result.back().reportContext = report.context;
                        result.back().reportCreated = report.created;
                        result.back().modified = QFileInfo(report.path).lastModified();
#ifdef Q_OS_WIN
                        result.back().sessionId =
                            report.context.value(QStringLiteral("crash_session")).toString();
#endif
                        if (!reportedCrashes.contains(report.id)) {
                            reportedCrashes.insert(report.id);
                            auto context = result.back().dumpSummary();
                            context.insert(QStringLiteral("dump_file"),
                                           QFileInfo(report.path).fileName());
                            internal(QtCriticalMsg, QStringLiteral("crash.report_available"),
                                     context);
                        }
                    } else if (listing.status == CrashReportListing::Status::Complete) {
                        listing.status = CrashReportListing::Status::Partial;
                    }
                }
                if (scan)
                    scan->add(listing.status);
            }
        }
        return result;
    }

    void maintenance(qint64 reservation = 0, QDate reservationDate = {}) {
        if (maintenanceRunning)
            return;
        maintenanceRunning = true;
        struct Reset {
            bool& flag;
            ~Reset() {
                flag = false;
            }
        } reset{maintenanceRunning};
        if (output.isOpen())
            output.flush();
        if (output.isOpen() && outputDate != options.clock().date()) {
            output.close();
            outputLock.reset();
        }
        rotateEmergency(options.clock().date());
        QLockFile maintenanceLock(
            QDir(state.directory).filePath(QStringLiteral("maintenance.lock")));
        maintenanceLock.setStaleLockTime(0);
        if (!maintenanceLock.tryLock(0)) {
            return;
        }
        const QDate today = options.clock().date();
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
        auto files = artifacts();
#ifdef Q_OS_WIN
        extendCheckpointRetention(files);
#endif
        qint64 total = 0;
        for (const auto& file : files) {
            if (!file.collector
#ifdef Q_OS_WIN
                && file.evidence != Artifact::Evidence::ExitRecord
#endif
            )
                total += file.bytes;
        }
        for (const QString& database : crashDatabases) {
            if (safePath(database)) {
                total += treeBytes(database);
            }
        }
        std::sort(files.begin(), files.end(), [](const Artifact& a, const Artifact& b) {
            if (a.snapshot != b.snapshot)
                return a.snapshot;
            if (a.date != b.date)
                return a.date < b.date;
            if (a.modified != b.modified)
                return a.modified < b.modified;
#ifdef Q_OS_WIN
            // Evict evidence before its checkpoint when both have the same retention age.
            return a.evidence != Artifact::Evidence::Checkpoint &&
                   b.evidence == Artifact::Evidence::Checkpoint;
#else
            return false;
#endif
        });
        QMap<QDate, qint64> daily;
        for (const auto& file : files) {
            if (file.text)
                daily[file.date] += file.bytes;
        }
        quint64 removedCount = 0;
        bool deletionFailed = false;
        // Age precedes budget eviction, even when an unexpired snapshot is obsolete.
        std::stable_partition(files.begin(), files.end(), [today](const Artifact& file) {
            return file.date < today.addDays(-6);
        });
        for (const auto& file : files) {
            const bool expired = file.date < today.addDays(-6);
            if (file.liveSession || (file.protectedFile && !expired) ||
                (output.isOpen() && file.path == output.fileName()) || file.path == emergencyPath) {
                continue;
            }
            if (!expired && total + reservation <= options.totalBytes &&
                (!file.text ||
                 daily[file.date] + (file.date == reservationDate ? reservation : 0) <=
                     options.dailyBytes)) {
                continue;
            }
#ifdef Q_OS_WIN
            if (file.evidence == Artifact::Evidence::Checkpoint &&
                active(QFileInfo(file.path).absolutePath(), file.sessionId))
                continue;
#endif
            const bool removed =
                file.collector ? file.collector->removeReport(file.reportId) : remove(file.path);
            if (removed) {
                total -= file.bytes;
                if (file.text)
                    daily[file.date] -= file.bytes;
                ++removedCount;
                if (file.collector) {
                    internal(QtWarningMsg, QStringLiteral("retention.dump_removed"),
                             {{QStringLiteral("dump_id"), file.reportId},
                              {QStringLiteral("outcome"),
                               expired ? QStringLiteral("expired") : QStringLiteral("budget")}});
                }
                const QString parent = QFileInfo(file.path).absolutePath();
                if (!file.collector && safePath(parent))
                    QDir().rmdir(parent);
            } else {
                deletionFailed = true;
                fail(QString::fromUtf8(QT_TRANSLATE_NOOP(
                    "DiagnosticsService", "Some expired diagnostics could not be removed")));
            }
        }
        // Recount database metadata as well as dumps after Crashpad has completed deletion.
        total = 0;
        for (const auto& file : files) {
            if (!file.collector && safePath(file.path)
#ifdef Q_OS_WIN
                && file.evidence != Artifact::Evidence::ExitRecord
#endif
            )
                total += QFileInfo(file.path).size();
        }
        for (const QString& database : crashDatabases) {
            if (safePath(database))
                total += treeBytes(database);
        }
        dailyBytes = daily;
        budgetBlocked = total + reservation > options.totalBytes || deletionFailed ||
                        (reservationDate.isValid() &&
                         daily.value(reservationDate) + reservation > options.dailyBytes) ||
                        daily.value(today) > options.dailyBytes;
        if (budgetBlocked) {
            fail(QString::fromUtf8(QT_TRANSLATE_NOOP(
                "DiagnosticsService", "The diagnostics storage limit has been reached")));
        }
        {
            std::lock_guard<std::mutex> lock(stateMutex);
            state.bytes = std::max<qint64>(total, 0);
            if (!budgetBlocked &&
                (state.lastError ==
                     QStringLiteral("The diagnostics storage limit has been reached") ||
                 state.lastError ==
                     QStringLiteral("Some expired diagnostics could not be removed")))
                state.lastError = collectorError;
        }
        lastMaintenance = std::chrono::steady_clock::now();
        maintenanceDate = today;
        if (removedCount > 0 && !budgetBlocked) {
            internal(QtInfoMsg, QStringLiteral("retention.removed"),
                     {{QStringLiteral("count"), static_cast<qint64>(removedCount)}});
        }
        notify();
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
            if ((entry.evidence == Artifact::Evidence::None && !entry.collector) ||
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
            } else if (entry.collector) {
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

    LogExportResult exportNow(const ExportRequest& request) {
        const auto& date = *request.date;
        if (writeFailed || (output.isOpen() && !output.flush())) {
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
                if (!report.collector || report.date != date)
                    continue;
                const auto context = report.dumpSummary();
                std::lock_guard<std::mutex> lock(mutex);
                combined += encode(QtCriticalMsg, QStringLiteral("snow_shot.diagnostics"),
                                   QStringLiteral("crash.summary"), {}, context, {},
                                   report.reportCreated.toLocalTime());
            }
        }
#ifdef Q_OS_WIN
        const auto generated = options.clock();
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
            combined = encode(QtInfoMsg, QStringLiteral("snow_shot.diagnostics"),
                              QStringLiteral("export.day_status"), {}, {}, {},
                              QDateTime(date, QTime(0, 0), options.clock().timeZone()));
        }
        pendingSnapshot.clear();
        snapshotLock.reset();
        maintenance(combined.size());
        if (budgetBlocked) {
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
        pendingSnapshot = path;
        maintenance();
        return {true, path, {}};
    }

    LogExportResult exportArchive([[maybe_unused]] const ExportRequest& request) {
        const auto failure = [](const char* message) {
            return LogExportResult{false, {}, QString::fromUtf8(message)};
        };
        const char* saveError =
            QT_TRANSLATE_NOOP("DiagnosticsService", "The log archive could not be saved");
        if (output.isOpen() && !output.flush())
            return failure(saveError);

        // Snapshot the inventory and sizes once. Other sessions and the emergency
        // writer may continue appending while this worker streams their files.
        CrashReportScan reportScan;
        auto files = artifacts(&reportScan);
        std::sort(files.begin(), files.end(),
                  [](const Artifact& a, const Artifact& b) { return a.path < b.path; });
        const QDateTime now = options.clock();
        if (output.isOpen() && !output.flush())
            return failure(saveError);
        for (auto& entry : files)
            if (entry.text || entry.collector)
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
            if ((!entry.text && !entry.collector) || !safePath(entry.path))
                continue;
            const QString canonical = QFileInfo(entry.path).canonicalFilePath();
            if (!canonical.isEmpty() && sources.contains(canonical))
                continue;
            sources.insert(canonical);
            QString name;
            if (entry.collector) {
                name =
                    QStringLiteral("crashes/%1.dmp").arg(QFileInfo(entry.path).completeBaseName());
            } else {
                for (const QString& root : roots) {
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
            if (entry.collector) {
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
        pendingSnapshot.clear();
        snapshotLock.reset();
        maintenance(QFileInfo(temporary).size());
        if (budgetBlocked)
            return failure(QT_TRANSLATE_NOOP("DiagnosticsService",
                                             "There is not enough space for a log archive"));
        if (!QFile::rename(temporary, path))
            return failure(saveError);
        pendingSnapshot = path;
        snapshotLock = std::move(archiveLock);
        saved = true;
        maintenance();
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
            tasks.emplace_back(QByteArray{}, QDate{}, QtInfoMsg, [this, request] {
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

    void loop() {
        try {
            {
                const auto activity = runtime::RuntimeActivityTracker::shared().acquire(false);
#ifdef Q_OS_WIN
                persistCheckpoint();
#endif
                recoverSessions();
            }
            for (;;) {
                Task task;
                quint64 dropCount = 0;
                {
                    std::unique_lock<std::mutex> lock(mutex);
                    wake.wait_for(lock, std::chrono::seconds(1),
                                  [this] { return stopping || !tasks.empty(); });
                    if (tasks.empty() && stopping)
                        break;
                    if (!tasks.empty()) {
                        task = std::move(tasks.front());
                        tasks.pop_front();
                        if (!task.record.isEmpty()) {
                            queuedBytes -= task.record.size();
                            --queuedRecords;
                        }
                    }
                    if (!budgetBlocked) {
                        dropCount = dropped - reportedDrops;
                        reportedDrops = dropped;
                    }
                }
                // The resident writer sleeps without a reservation. Its periodic flush and
                // retention work blocks admission without extending the user's quiet period.
                const auto maintenanceActivity =
                    runtime::RuntimeActivityTracker::shared().acquire(false);
                platform::applyApplicationQoSToCurrentThread();
                if (task.command)
                    task.command();
                else
                    write(task);
                if (dropCount > 0) {
                    internal(QtWarningMsg, QStringLiteral("logger.records_dropped"),
                             {{QStringLiteral("count"), static_cast<qint64>(dropCount)}});
                }
                const auto steadyNow = std::chrono::steady_clock::now();
                if (output.isOpen() && (task.level == QtWarningMsg || task.level == QtCriticalMsg ||
                                        steadyNow - lastFlush >= std::chrono::seconds(1))) {
                    if (!output.flush()) {
                        writeFailed = true;
                        fail(QString::fromUtf8(QT_TRANSLATE_NOOP(
                            "DiagnosticsService",
                            "Writing the log file failed. Check available disk space")));
                    }
                    lastFlush = steadyNow;
                }
                const auto wallNow = options.clock();
                const bool timeJump =
                    lastWallTime.isValid() &&
                    (steadyNow - lastWake > std::chrono::seconds(5) ||
                     std::abs(
                         lastWallTime.msecsTo(wallNow) -
                         std::chrono::duration_cast<std::chrono::milliseconds>(steadyNow - lastWake)
                             .count()) > 5000);
                lastWake = steadyNow;
                lastWallTime = wallNow;
                const bool newDate = options.clock().date() != maintenanceDate;
                if (newDate && maintenanceDate.isValid()) {
                    internal(QtInfoMsg, QStringLiteral("session.date_changed"));
                }
                if (rotated || timeJump || newDate ||
                    std::chrono::steady_clock::now() - lastMaintenance >=
                        std::chrono::minutes(15) ||
                    (output.isOpen() && output.size() >= options.segmentBytes)) {
                    rotated = false;
                    maintenance();
                }
            }
            const auto shutdownActivity = runtime::RuntimeActivityTracker::shared().acquire(false);
            if (output.isOpen() && !output.flush())
                writeFailed = true;
            output.close();
            outputLock.reset();
        } catch (...) {
            fail(QString::fromUtf8(QT_TRANSLATE_NOOP(
                "DiagnosticsService", "The diagnostics writer stopped unexpectedly")));
            std::lock_guard<std::mutex> lock(mutex);
            stop();
            tasks.clear();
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
    impl.options.queueBytes = std::max<qsizetype>(kRecordLimit, impl.options.queueBytes);
    impl.options.queueRecords = std::max<qsizetype>(1, impl.options.queueRecords);
    impl.state.sessionId = QUuid::createUuid().toString(QUuid::Id128);
    for (const QString& candidate : impl.options.directories) {
        if (!candidate.isEmpty() && QDir::isAbsolutePath(candidate)) {
            const QString root = QDir::cleanPath(candidate);
            if (!impl.roots.contains(root, Qt::CaseInsensitive))
                impl.roots.append(root);
        }
    }
    for (const QString& root : impl.roots) {
        impl.crashDatabases.append(QDir(root).filePath(QStringLiteral("crashes")));
    }
    for (const QString& root : impl.roots) {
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
    if (impl.state.directory != impl.roots.value(0)) {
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
    const QDateTime started = impl.options.clock();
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
    impl.rotateEmergency(impl.options.clock().date());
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
    record(QtInfoMsg, QStringLiteral("snow_shot.app"), QStringLiteral("session.clean_shutdown"));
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
    impl.recoverySourceLocks.clear();
    impl.remove(impl.markerPath);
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
    return session->state;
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

void DiagnosticsService::record(QtMsgType level, const QString& category, const QString& event,
                                const QString& message, const QJsonObject& fields,
                                const QMessageLogContext& context) noexcept {
    try {
        if (level == QtFatalMsg)
            qtFatal("logger.fatal", context);
        if (insideRecord)
            return;
        insideRecord = true;
        struct Reset {
            ~Reset() {
                insideRecord = false;
            }
        } reset;
        const auto session = sessionSnapshot();
        auto& impl = *session;
        std::unique_lock<std::mutex> lock(impl.mutex);
        if (!impl.running || impl.stopping || level == QtDebugMsg)
            return;
        const QDateTime now = impl.options.clock();
        QByteArray bytes = impl.encode(level, category, event, message, fields, context, now);
        snow_diag_breadcrumb(bytes.constData(), static_cast<size_t>(bytes.size()));
        const auto full = [&] {
            return impl.queuedBytes + bytes.size() > impl.options.queueBytes ||
                   impl.queuedRecords >= impl.options.queueRecords;
        };
        while (full() && level != QtInfoMsg) {
            const auto expendable =
                std::find_if(impl.tasks.begin(), impl.tasks.end(), [](const Impl::Task& task) {
                    return !task.record.isEmpty() && task.level == QtInfoMsg;
                });
            if (expendable != impl.tasks.end()) {
                impl.queuedBytes -= expendable->record.size();
                --impl.queuedRecords;
                impl.tasks.erase(expendable);
                ++impl.dropped;
            } else
                break;
        }
        if (full()) {
            ++impl.dropped;
        } else {
            impl.queuedBytes += bytes.size();
            ++impl.queuedRecords;
            impl.tasks.push_back({std::move(bytes), now.date(), level, {}});
        }
        {
            std::lock_guard<std::mutex> stateLock(impl.stateMutex);
            impl.state.droppedRecords = impl.dropped;
        }
        lock.unlock();
        impl.wake.notify_one();
    } catch (...) {
        constexpr char failure[] = "{\"level\":\"ERROR\",\"event\":\"logger.failure\"}\n";
        snow_diag_emergency(failure, sizeof(failure) - 1);
    }
}

bool DiagnosticsService::flush(std::chrono::milliseconds timeout) {
    const auto session = sessionSnapshot();
    auto promise = std::make_shared<std::promise<bool>>();
    auto future = promise->get_future();
    {
        std::lock_guard<std::mutex> lock(session->mutex);
        if (!session->running || session->stopping || session->tasks.size() >= 4160)
            return false;
        session->tasks.push_back({{}, {}, QtInfoMsg, [session, promise] {
                                      const bool flushed =
                                          session->output.isOpen() && session->output.flush();
                                      std::lock_guard<std::mutex> stateLock(session->stateMutex);
                                      promise->set_value(flushed && !session->writeFailed &&
                                                         session->state.loggingAvailable);
                                  }});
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
    session->tasks.push_back({{}, {}, QtInfoMsg, [session] {
                                  {
                                      std::lock_guard<std::mutex> lock(session->mutex);
                                      session->maintenancePending = false;
                                  }
                                  session->maintenance();
                              }});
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
        const auto now = session->options.clock();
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
    session->tasks.push_back({{}, {}, QtInfoMsg, [session, path] {
                                  if (session->pendingSnapshot != path)
                                      return;
                                  session->pendingSnapshot.clear();
                                  session->snapshotLock.reset();
                                  if (session->remove(path))
                                      QDir().rmdir(QFileInfo(path).absolutePath());
                                  session->maintenance();
                              }});
    session->wake.notify_one();
}

void DiagnosticsService::protectSnapshot(const QString& path) {
    const auto session = sessionSnapshot();
    std::lock_guard<std::mutex> lock(session->mutex);
    if (!session->running || session->stopping)
        return;
    session->tasks.push_back(
        {{}, {}, QtInfoMsg, [session, path] {
             session->protectedSnapshot = path;
             session->pendingSnapshot.clear();
             QSaveFile publication(QDir(session->state.directory)
                                       .filePath(QStringLiteral("clipboard-snapshot.json")));
             const QByteArray data =
                 QJsonDocument(QJsonObject{{QStringLiteral("path"),
                                            QDir(session->state.directory).relativeFilePath(path)}})
                     .toJson(QJsonDocument::Compact);
             if (!publication.open(QIODevice::WriteOnly) ||
                 publication.write(data) != data.size() || !publication.commit()) {
                 session->fail(QString::fromUtf8(QT_TRANSLATE_NOOP(
                     "DiagnosticsService", "The log snapshot could not be saved")));
             }
             session->snapshotLock.reset();
             session->maintenance();
         }});
    session->wake.notify_one();
}

QString DiagnosticsService::sanitize(QString text) {
    static const QRegularExpression secret(QStringLiteral(
        "(?i)\\bauthorization\\s*[:=]\\s*(?:(?:bearer|basic)\\s+)?[^\\s,;\"']+|bearer\\s+[^\\s\"']+"
        "|\\b(?:api[_-]?key|token|password|secret)\\b\\s*[:=]\\s*[^\\s,;\"']+"));
    text.replace(secret, QStringLiteral("[redacted]"));
    static const QRegularExpression quotedSecret(QStringLiteral(
        R"((?i)\b(?:authorization|api[_-]?key|(?:access[_-]?|refresh[_-]?)?token|password|(?:client[_-]?)?secret)\b["']?\s*[:=]\s*(?:"[^"\r\n]*"|'[^'\r\n]*'|[^\s,;}]+))"));
    text.replace(quotedSecret, QStringLiteral("[redacted]"));
    static const QRegularExpression urlCredentials(
        QStringLiteral(R"((https?://)[^\s/@]+:[^\s/@]+@)"));
    text.replace(urlCredentials, QStringLiteral("\\1[redacted]@"));
    static const QRegularExpression urlQuery(QStringLiteral("(https?://[^\\s?]+)\\?[^\\s]+"));
    text.replace(urlQuery, QStringLiteral("\\1?[redacted]"));
    const QString home = QDir::homePath();
    if (!home.isEmpty()) {
        text.replace(home, QStringLiteral("<home>"), Qt::CaseInsensitive);
        text.replace(QDir::toNativeSeparators(home), QStringLiteral("<home>"), Qt::CaseInsensitive);
    }
    return text;
}

void logEvent(const QString& category, const QString& event, const QJsonObject& fields,
              QtMsgType level) noexcept {
    DiagnosticsService::instance().record(level, category, event, {}, fields);
}
} // namespace snow_shot::diagnostics
