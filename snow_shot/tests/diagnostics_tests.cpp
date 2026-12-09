#include "../src/presentation/capture/screenshotscrollingdiagnostics.h"
#include "snow_shot/diagnostics/diagnostics.h"
#include "snow_shot/diagnostics/processdiagnostics.h"
#include "snow_shot/runtime/runtimeactivitytracker.h"

#ifdef Q_OS_WIN
#include "snow_shot/diagnostics/capturediagnostics.h"
#include <qt_windows.h>
#endif

#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QJsonDocument>
#include <QLockFile>
#include <QProcess>
#include <QSet>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QUuid>

#include <atomic>
#include <cstdlib>
#include <cstdio>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <vector>

using namespace snow_shot::diagnostics;
namespace {
void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}
QByteArray read(const QString& path) {
    QFile file(path);
    require(file.open(QIODevice::ReadOnly), "file must be readable");
    return file.readAll();
}
void put(const QString& path, const QByteArray& bytes) {
    require(QDir().mkpath(QFileInfo(path).absolutePath()), "fixture directory");
    QFile file(path);
    require(file.open(QIODevice::WriteOnly), "fixture file");
    require(file.write(bytes) == bytes.size(), "fixture bytes");
}
DiagnosticsOptions optionsFor(const QString& directory) {
    DiagnosticsOptions options;
    options.directories = {directory};
    options.enableCrashCapture = false;
    options.installMessageHandler = false;
    options.mirrorToConsole = false;
    return options;
}

void childDiagnosticLines() {
    ChildDiagnosticLines reader;
    QList<QByteArray> lines;
    int oversized = 0;
    const auto visit = [&](const QByteArray& line, bool discarded) {
        if (discarded)
            ++oversized;
        else
            lines.append(line);
    };
    const QByteArray utf8 = QStringLiteral("日志").toUtf8();
    reader.consume(utf8.first(1), false, visit);
    reader.consume(utf8.sliced(1) + "\r\n", false, visit);
    reader.consume(QByteArray(8193, 'x'), false, visit);
    reader.consume("snow.diagnostics: fatal runtime.panic\n", false, visit);
    reader.consume(QByteArray(8192, 'a') + "\nlast", true, visit);
    reader.consume({}, true, visit);
    require(lines == QList<QByteArray>{utf8, QByteArray(8192, 'a'), "last"} && oversized == 1,
            "frame split UTF-8, CRLF, oversized lines and the unterminated tail exactly once");
#ifdef Q_OS_WIN
    require(classifyChildExit(0x40000015, QProcess::NormalExit, {}) == ChildExit::Crash &&
                childCrashpadExitReason(0x40000015) == u"fatal_app_exit",
            "legacy worker abort is a crash even without a stderr marker");
    require(classifyChildExit(static_cast<int>(0xc0000005u), QProcess::CrashExit, {},
                              {.kill = true}) == ChildExit::Crash,
            "a parent kill request does not mask an access violation");
#elif defined(Q_OS_UNIX)
    require(classifyChildExit(SIGKILL, QProcess::CrashExit, {}, {.kill = true}) ==
                    ChildExit::StoppedByParent &&
                classifyChildExit(SIGTERM, QProcess::CrashExit, {}, {.terminate = true}) ==
                    ChildExit::StoppedByParent &&
                classifyChildExit(SIGTERM, QProcess::CrashExit, {}, {.kill = true}) ==
                    ChildExit::Terminated &&
                classifyChildExit(SIGSEGV, QProcess::CrashExit, {}, {.kill = true}) ==
                    ChildExit::Crash,
            "only the requested termination signal identifies a parent stop");
#endif
}

#ifdef Q_OS_WIN
constexpr auto kNoDumpExitCode = 0xffff7001u;
using WinHandle = std::unique_ptr<void, decltype(&CloseHandle)>;

void crashBeforeParentStop() {
    const QString gateName =
        QStringLiteral("Local\\snow-shot-test-") + QUuid::createUuid().toString(QUuid::Id128);
    WinHandle gate(CreateEventW(nullptr, TRUE, FALSE, reinterpret_cast<LPCWSTR>(gateName.utf16())),
                   CloseHandle);
    require(gate != nullptr, "create exit fixture event");

    QProcess child;
    child.start(QCoreApplication::applicationFilePath(),
                {QStringLiteral("--exit-on-event"), gateName});
    require(child.waitForStarted(5000), "start exit fixture");
    WinHandle process(OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(child.processId())),
                      CloseHandle);
    require(process && SetEvent(gate.get()) &&
                WaitForSingleObject(process.get(), 5000) == WAIT_OBJECT_0 &&
                child.state() == QProcess::Running,
            "the child has exited before Qt processes the notification");

    child.kill();
    require(child.waitForFinished(5000) &&
                static_cast<quint32>(child.exitCode()) == kNoDumpExitCode &&
                child.exitStatus() == QProcess::NormalExit &&
                classifyChildExit(child.exitCode(), child.exitStatus(), {}, {.kill = true}) ==
                    ChildExit::Crash,
            "preserve the actual crash status when a parent stop arrives after exit");
}
#endif

enum class RecoveryWriteFailure { None, Append, CheckpointAndAppend };

void recoverBeforeRetention(RecoveryWriteFailure failure) {
    QTemporaryDir directory(QDir(QDir::tempPath()).canonicalPath() +
                            QStringLiteral("/snow-diag-XXXXXX"));
    const QDir root(directory.path());
    const QDir day(root.filePath(QStringLiteral("2026-02-01")));
    const QDateTime now(QDate(2026, 2, 15), QTime(12, 0), QTimeZone::UTC);
    const QStringList sessions{QString(32, u'a'), QString(32, u'b')};
    const auto markerPath = [&](const QString& session) {
        return root.filePath(QStringLiteral("session-%1.open").arg(session));
    };
    const auto logPath = [&](const QString& session) {
        return day.filePath(QStringLiteral("snow-shot-%1-000001.log").arg(session));
    };
    const auto emergencyPath = [&](const QString& session) {
        return day.filePath(QStringLiteral("emergency-%1.log").arg(session));
    };
    for (const auto& session : sessions) {
        put(markerPath(session), "2026-02-01T12:00:00Z\n123\n");
        QJsonObject record{{QStringLiteral("session"), session},
                           {QStringLiteral("pid"), 123},
                           {QStringLiteral("event"), QStringLiteral("test.last_event")},
                           {QStringLiteral("time"), QStringLiteral("2026-02-01T13:00:00Z")}};
        put(logPath(session), QJsonDocument(record).toJson(QJsonDocument::Compact) + '\n');
        record.insert(QStringLiteral("level"), QStringLiteral("FATAL"));
        record.insert(QStringLiteral("event"), QStringLiteral("cpp.terminate"));
        put(emergencyPath(session), QJsonDocument(record).toJson(QJsonDocument::Compact) + '\n');
    }
    auto options = optionsFor(directory.path());
    options.clock = [now] { return now; };
    if (failure != RecoveryWriteFailure::None) {
#ifdef Q_OS_WIN
        WinHandle lockedMarker(nullptr, CloseHandle);
        if (failure == RecoveryWriteFailure::CheckpointAndAppend) {
            const auto path = QDir::toNativeSeparators(markerPath(sessions.front()));
            // Deny replacement of this marker while leaving both the marker and the logs readable.
            const HANDLE handle = CreateFileW(reinterpret_cast<LPCWSTR>(path.utf16()), GENERIC_READ,
                                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            require(handle != INVALID_HANDLE_VALUE, "lock the fixture marker against replacement");
            lockedMarker.reset(handle);
        }
#endif
        auto failingOptions = options;
        failingOptions.appendFile = [](const QString& path, const QByteArray& bytes) {
            if (bytes.contains("session.unexpected_termination"))
                return false;
            QFile file(path);
            return file.open(QIODevice::Append) && file.write(bytes) == bytes.size();
        };
        DiagnosticsService failingService;
        require(failingService.initialize(std::move(failingOptions)) && !failingService.flush(),
                "interrupt the recovery summary append");
        for (const auto& session : sessions) {
            const bool stillNeeded =
                failure == RecoveryWriteFailure::CheckpointAndAppend && session == sessions.front();
            require(QFileInfo::exists(markerPath(session)) &&
                        QFileInfo::exists(logPath(session)) == stillNeeded &&
                        QFileInfo::exists(emergencyPath(session)) == stillNeeded,
                    "retain the marker and prune the original evidence only after checkpointing");
        }
    }
    DiagnosticsService service;
    require(service.initialize(options) && service.flush(), "recover expired sessions");
    QStringList recovered;
    for (const auto& line : read(service.status().currentFile).split('\n')) {
        const auto fields =
            QJsonDocument::fromJson(line).object().value(QStringLiteral("fields")).toObject();
        if (fields.value(QStringLiteral("last_event")).toString() == u"test.last_event" &&
            fields.value(QStringLiteral("last_fatal_event")).toString() == u"cpp.terminate")
            recovered.append(fields.value(QStringLiteral("previous_session")).toString());
    }
    recovered.sort();
    require(recovered == sessions, "recover both summaries after retention and a possible retry");
    for (const auto& session : sessions) {
        require(
            !QFileInfo::exists(markerPath(session)) && !QFileInfo::exists(logPath(session)) &&
                !QFileInfo::exists(emergencyPath(session)),
            "successful recovery retires the marker and allows retention to prune its evidence");
    }
}

void recoverAbruptExit(bool externallyKilled) {
    QTemporaryDir directory(QDir(QDir::tempPath()).canonicalPath() +
                            QStringLiteral("/snow-diag-XXXXXX"));
    QProcess child;
    child.start(QCoreApplication::applicationFilePath(),
                {QStringLiteral("--abrupt-exit"), directory.path(),
                 externallyKilled ? QStringLiteral("kill") : QStringLiteral("exit")});
    require(child.waitForStarted(5000), "start abrupt exit fixture");
    const qint64 childPid = child.processId();
    if (externallyKilled) {
        require(child.waitForReadyRead(5000) && child.readAllStandardOutput().trimmed() == "ready",
                "fixture flushed its last event before an external kill");
        child.kill();
        require(child.waitForFinished(10000), "external kill ends the session");
    } else {
        require(child.waitForFinished(10000) && child.exitCode() == 42,
                "fixture exits without running diagnostic shutdown");
    }

    QDirIterator files(directory.path(), {QStringLiteral("snow-shot-*.log")}, QDir::Files,
                       QDirIterator::Subdirectories);
    require(files.hasNext(), "abrupt exit left a log segment");
    QFile log(files.next());
    require(log.open(QIODevice::Append), "append an interrupted write");
    log.write("{\"event\":\"incomplete");
    log.close();
    const QString session = QFileInfo(log).fileName().mid(10, 32);
    // A new segment may have been opened without getting its first complete record.
    put(QFileInfo(log).dir().filePath(QStringLiteral("snow-shot-%1-000002.log").arg(session)), {});

    const QDir root(directory.path());
    const QString marker = root.filePath(QStringLiteral("session-%1.open").arg(session));
    const QString earlySession = QStringLiteral("0123456789abcdef0123456789abcdef");
    put(root.filePath(QStringLiteral("session-%1.open").arg(earlySession)),
        "2026-01-01T01:02:03Z\n123\n");
    {
        auto options = optionsFor(directory.path());
        options.appendFile = [](const QString& path, const QByteArray& bytes) {
            if (bytes.contains("session.unexpected_termination"))
                return false;
            QFile file(path);
            return file.open(QIODevice::Append) && file.write(bytes) == bytes.size();
        };
        DiagnosticsService failingService;
        require(failingService.initialize(std::move(options)), "start recovery with failed writes");
        require(!failingService.flush() && QFileInfo::exists(marker),
                "retain the marker when evidence cannot be written");
    }

    DiagnosticsService service;
    auto options = optionsFor(directory.path());
    options.appendFile = [&service](const QString& path, const QByteArray& bytes) {
        QFile file(path);
        if (!file.open(QIODevice::Append) || file.write(bytes) != bytes.size())
            return false;
        if (bytes.contains("session.unexpected_termination")) {
            service.record(QtInfoMsg, QStringLiteral("test"),
                           QStringLiteral("test.recovery_write"));
        }
        return true;
    };
    require(service.initialize(std::move(options)) && service.flush(),
            "recover previously interrupted session");
    int recovered = 0;
    int recoveredEarly = 0;
    int recordsDuringRecovery = 0;
    QSet<qint64> sequences;
    for (const auto& line : read(service.status().currentFile).split('\n')) {
        const auto row = QJsonDocument::fromJson(line).object();
        if (row.isEmpty())
            continue;
        const auto sequence = row.value(QStringLiteral("sequence")).toInteger();
        require(sequence > 0 && !sequences.contains(sequence),
                "normal and recovery records have distinct sequence numbers");
        sequences.insert(sequence);
        const auto event = row.value(QStringLiteral("event")).toString();
        if (event == QStringLiteral("test.recovery_write"))
            ++recordsDuringRecovery;
        if (event != QStringLiteral("session.unexpected_termination"))
            continue;
        const auto fields = row.value(QStringLiteral("fields")).toObject();
        if (fields.value(QStringLiteral("previous_session")) == earlySession) {
            require(fields.value(QStringLiteral("previous_pid")).toInteger() == 123 &&
                        !fields.contains(QStringLiteral("last_event")),
                    "metadata from startup survives a missing log segment");
            ++recoveredEarly;
            continue;
        }
        require(fields.value(QStringLiteral("previous_session")) == session &&
                    fields.value(QStringLiteral("previous_pid")).toInteger() == childPid &&
                    fields.value(QStringLiteral("last_event")) ==
                        QStringLiteral("ocr.process_exit") &&
                    !fields.value(QStringLiteral("previous_started")).toString().isEmpty() &&
                    !fields.value(QStringLiteral("last_event_time")).toString().isEmpty() &&
                    !line.contains("private fixture message"),
                "recovery identifies the last complete event without copying its message");
        ++recovered;
    }
    require(recovered == 1 && recoveredEarly == 1 && !QFileInfo::exists(marker),
            "recover each interrupted session once and clear its marker");
    require(recordsDuringRecovery == 2, "recovery writes allow logging through the normal queue");
}
void diagnosticTasksDistinguishBackgroundAndRequestedWork() {
    QTemporaryDir directory(QDir(QDir::tempPath()).canonicalPath() +
                            QStringLiteral("/snow-diag-XXXXXX"));
    DiagnosticsService service;
    std::atomic_bool armed{false};
    std::promise<void> entered;
    auto blocked = entered.get_future();
    std::promise<void> release;
    auto resumed = release.get_future().share();
    auto options = optionsFor(directory.path());
    options.appendFile = [&](const QString& path, const QByteArray& bytes) {
        if (armed.exchange(false)) {
            entered.set_value();
            resumed.wait();
        }
        QFile file(path);
        return file.open(QIODevice::WriteOnly | QIODevice::Append) &&
               file.write(bytes) == bytes.size();
    };
    require(service.initialize(options), "activity logger initializes");
    require(service.flush(), "activity logger settles startup");
    const auto before = snow_shot::runtime::RuntimeActivityTracker::shared().snapshot();
    armed.store(true);
    service.record(QtWarningMsg, QStringLiteral("test"), QStringLiteral("blocked.write"));
    const bool reached = blocked.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    const auto writing = snow_shot::runtime::RuntimeActivityTracker::shared().snapshot();
    auto exported = service.exportDay(QDate::currentDate());
    const auto queued = snow_shot::runtime::RuntimeActivityTracker::shared().snapshot();
    release.set_value();
    const auto result = exported.get();
    require(service.flush(), "activity logger flushes completed tasks");
    service.shutdown();
    const auto after = snow_shot::runtime::RuntimeActivityTracker::shared().snapshot();
    require(reached && writing.activeCount > 0, "native log writing retains an activity lease");
    require(queued.activeCount > writing.activeCount,
            "accepted log export reserves activity while waiting behind another task");
    require(result.success, "protected queued log export succeeds");
    require(after.activeCount == 0, "completed diagnostic work releases every activity lease");
    require(writing.idlePeriod == before.idlePeriod && writing.lastActivity == before.lastActivity,
            "background diagnostic writing preserves the user's quiet period");
    require(queued.idlePeriod > writing.idlePeriod && queued.lastActivity >= writing.lastActivity,
            "accepted diagnostic archive export restarts inactivity before execution");
    require(after.idlePeriod > queued.idlePeriod && after.lastActivity >= queued.lastActivity,
            "actual archive export completion restarts inactivity after execution");
}
void scrollingMetadataAndReportCadence() {
    using snow_shot::capture_detail::ScrollingCaptureDiagnostics;
    using namespace std::chrono_literals;
    ScrollingCaptureDiagnostics counters;
    const auto start = counters.started;
    require(!counters.reportDue(start + 4999ms), "no premature progress report");
    require(counters.reportDue(start + 5s), "first stalled-stream report after five seconds");
    require(!counters.reportDue(start + 34s), "progress reports must be rate limited");
    require(counters.reportDue(start + 35s), "long capture retains periodic diagnostics");
    counters.received = 4;
    counters.accepted = 1;
    counters.duplicates = 1;
    counters.invalid = 2;
    counters.timeouts = 9;
    counters.mailboxReplaced = 3;
    auto fields = counters.fields(start + 35s);
    fields.insert(QStringLiteral("overlay_rect"), QStringLiteral("0,0 1920x1080"));
    fields.insert(QStringLiteral("dpr"), 1.25);
    fields.insert(QStringLiteral("thumbnail_visible"), false);
    fields.insert(QStringLiteral("backend"), 3);
    fields.insert(QStringLiteral("operation"), QStringLiteral("7"));
    fields.insert(QStringLiteral("window_title"), QStringLiteral("private title"));
    QTemporaryDir directory(QDir(QDir::tempPath()).canonicalPath() +
                            QStringLiteral("/snow-diag-XXXXXX"));
    DiagnosticsService service;
    require(service.initialize(optionsFor(directory.path())), "scrolling diagnostic logger");
    service.record(QtWarningMsg, QStringLiteral("snow_shot.scrolling"),
                   QStringLiteral("scrolling.capture_progress"), {}, fields);
    require(service.flush(), "scrolling metadata flush");
    bool found = false;
    for (const auto& line : read(service.status().currentFile).split('\n')) {
        const auto record = QJsonDocument::fromJson(line).object();
        if (record.value(QStringLiteral("event")) != QStringLiteral("scrolling.capture_progress"))
            continue;
        const auto actual = record.value(QStringLiteral("fields")).toObject();
        fields.remove(QStringLiteral("window_title"));
        require(actual == fields,
                "scrolling metadata survives export while content keys stay excluded");
        found = true;
    }
    require(found, "scrolling progress event must be persisted");
}

void displayMetadata() {
    QTemporaryDir directory(QDir(QDir::tempPath()).canonicalPath() +
                            QStringLiteral("/snow-diag-XXXXXX"));
    DiagnosticsService service;
    require(service.initialize(optionsFor(directory.path())), "display logger initializes");
    const QJsonObject fields{
        {QStringLiteral("width"), 1920}, {QStringLiteral("height"), 1080},
        {QStringLiteral("x"), -1920},    {QStringLiteral("y"), 0},
        {QStringLiteral("scale"), 2.0},  {QStringLiteral("refresh_rate"), 60.0},
        {QStringLiteral("count"), 2}};
    auto input = fields;
    input.insert(QStringLiteral("display_serial"), QStringLiteral("private-serial"));
    service.record(QtInfoMsg, QStringLiteral("snow_shot.platform"),
                   QStringLiteral("display.configuration"), {}, input);
    const auto exported = service.exportDay(QDate::currentDate()).get();
    require(exported.success, "display metadata exports");
    bool found = false;
    for (const auto& line : read(exported.path).split('\n')) {
        const auto record = QJsonDocument::fromJson(line).object();
        if (record.value(QStringLiteral("event")) == QStringLiteral("display.configuration")) {
            require(record.value(QStringLiteral("fields")).toObject() == fields,
                    "display geometry and scaling survive while hardware identifiers are excluded");
            found = true;
        }
    }
    require(found, "display event persisted");
}

#ifdef Q_OS_WIN
void captureBackendAttempts() {
    const auto text = [](QByteArrayView view) -> SnowCaptureDiagnosticText {
        return {reinterpret_cast<const uint8_t*>(view.data()), static_cast<size_t>(view.size())};
    };
    QTemporaryDir directory(QDir(QDir::tempPath()).canonicalPath() +
                            QStringLiteral("/snow-diag-XXXXXX"));
    DiagnosticsService service;
    require(service.initialize(optionsFor(directory.path())), "capture diagnostics initialize");
    SnowCaptureBackendAttempt attempt{17,
                                      48125,
                                      text("dxgi"),
                                      text("frame"),
                                      text("failed"),
                                      text("first_frame"),
                                      text("first_frame_timeout"),
                                      text("AcquireNextFrame timed out"),
                                      static_cast<int32_t>(0x887A0027u),
                                      1};
    recordCaptureBackendAttempt(service, attempt);
    attempt = {17, 3400, text("wgc"), text("frame"), text("succeeded"), {}, {}, {}, 0, 0};
    recordCaptureBackendAttempt(service, attempt);
    const SnowCaptureFirstFrameTimeout timeout{text("gdi"), text("window:123"), 1050250, 1000000,
                                               1};
    recordCaptureFirstFrameTimeout(service, timeout);
    require(service.flush(), "capture attempts flush");

    QList<QJsonObject> records;
    QJsonObject timeoutRecord;
    for (const auto& line : read(service.status().currentFile).split('\n')) {
        const auto record = QJsonDocument::fromJson(line).object();
        if (record.value(QStringLiteral("event")) == QStringLiteral("capture.backend_attempt"))
            records.push_back(record);
        if (record.value(QStringLiteral("event")) == QStringLiteral("capture.first_frame_timeout"))
            timeoutRecord = record.value(QStringLiteral("fields")).toObject();
    }
    require(records.size() == 2, "fallback success preserves the failure event");
    const auto failure = records[0].value(QStringLiteral("fields")).toObject();
    const auto success = records[1].value(QStringLiteral("fields")).toObject();
    require(failure.value(QStringLiteral("attempt_group_id")) == QStringLiteral("17") &&
                success.value(QStringLiteral("attempt_group_id")) == QStringLiteral("17"),
            "attempts share a group identifier");
    require(failure.value(QStringLiteral("backend")) == QStringLiteral("dxgi") &&
                failure.value(QStringLiteral("operation")) == QStringLiteral("frame") &&
                failure.value(QStringLiteral("outcome")) == QStringLiteral("failed") &&
                failure.value(QStringLiteral("stage")) == QStringLiteral("first_frame") &&
                failure.value(QStringLiteral("reason")) == QStringLiteral("first_frame_timeout") &&
                failure.value(QStringLiteral("duration_ms")).toDouble() == 48.125 &&
                failure.value(QStringLiteral("hresult")) == QStringLiteral("0x887A0027") &&
                records[0].value(QStringLiteral("message")) ==
                    QStringLiteral("AcquireNextFrame timed out"),
            "failure diagnostics reach the log with native detail");
    require(success.value(QStringLiteral("backend")) == QStringLiteral("wgc") &&
                success.value(QStringLiteral("outcome")) == QStringLiteral("succeeded") &&
                !success.contains(QStringLiteral("hresult")),
            "fallback success omits unavailable HRESULT");
    require(timeoutRecord.value(QStringLiteral("backend")) == QStringLiteral("gdi") &&
                timeoutRecord.value(QStringLiteral("target")) == QStringLiteral("window:123") &&
                timeoutRecord.value(QStringLiteral("elapsed_ms")).toDouble() == 1050.25 &&
                timeoutRecord.value(QStringLiteral("budget_ms")).toDouble() == 1000.0 &&
                timeoutRecord.value(QStringLiteral("blocking_call")).toBool(),
            "first-frame timeout logs the backend, target, elapsed time, and budget");
}
#endif

void concurrentRecordsAndSnapshots() {
    QTemporaryDir directory(QDir(QDir::tempPath()).canonicalPath() +
                            QStringLiteral("/snow-diag-XXXXXX"));
    DiagnosticsService service;
    require(service.initialize(optionsFor(directory.path())), "initialize logger");
    std::vector<std::thread> writers;
    for (int thread = 0; thread < 4; ++thread) {
        writers.emplace_back([&service] {
            for (int i = 0; i < 100; ++i) {
                service.record(QtInfoMsg, QStringLiteral("test"), QStringLiteral("parallel"),
                               QString::fromUtf8("unicode \xe4\xb8\xad\xe6\x96\x87\n\"quoted\""));
            }
        });
    }
    for (auto& writer : writers)
        writer.join();
    require(service.flush(), "flush barrier");
    auto result = service.exportDay(QDate::currentDate()).get();
    require(result.success, "snapshot succeeds");
    const QByteArray snapshot = read(result.path);
    int count = 0;
    for (const auto& line : snapshot.split('\n')) {
        if (line.isEmpty())
            continue;
        const auto document = QJsonDocument::fromJson(line);
        require(document.isObject(), "records must remain valid JSON under contention");
        const auto object = document.object();
        require(!object.value(QStringLiteral("session")).toString().isEmpty(),
                "session identifier");
        if (object.value(QStringLiteral("event")).toString() == QStringLiteral("parallel"))
            ++count;
    }
    require(count == 400, "all accepted concurrent records reach the snapshot");
    service.protectSnapshot(result.path);
    service.record(QtCriticalMsg, QStringLiteral("test"), QStringLiteral("later"));
    require(service.flush(), "later flush");
    require(read(result.path) == snapshot, "published snapshots must be immutable");
}
void restartPublishesPreparedSession() {
    QTemporaryDir directory(QDir(QDir::tempPath()).canonicalPath() +
                            QStringLiteral("/snow-diag-XXXXXX"));
    DiagnosticsService service;
    const auto source = QDir(directory.path()).filePath(QStringLiteral("source"));
    const auto destination = QDir(directory.path()).filePath(QStringLiteral("destination"));
    require(service.initialize(optionsFor(source)), "source logger initializes");
    const auto before = service.status();
    std::promise<void> preparing;
    auto prepared = preparing.get_future();
    std::promise<void> resume;
    auto resumed = resume.get_future().share();
    std::once_flag pause;
    auto options = optionsFor(destination);
    options.clock = [&] {
        std::call_once(pause, [&] {
            preparing.set_value();
            resumed.wait();
        });
        return QDateTime::currentDateTime();
    };
    auto restart = std::async(std::launch::async, [&] { return service.initialize(options); });
    const bool reached = prepared.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    const auto during = service.status();
    const auto directories = service.directories();
    const auto visibleOptions = service.options();
    service.record(QtWarningMsg, QStringLiteral("test"), QStringLiteral("during.restart"));
    service.requestMaintenance();
    resume.set_value();
    const bool initialized = restart.get();
    service.shutdown();
    require(reached && initialized, "paused logger restart completes");
    require(during.sessionId == before.sessionId && during.directory == before.directory &&
                during.currentFile == before.currentFile && directories == QStringList{source} &&
                visibleOptions.directories == QStringList{source},
            "partially initialized diagnostics session must not replace the published session");
    require(service.status().directory == destination, "prepared destination session published");
}
struct ClockCopyGate {
    std::atomic_bool armed{false};
    std::promise<void> entered;
    std::shared_future<void> resume;
};
struct PausingClock {
    explicit PausingClock(std::shared_ptr<ClockCopyGate> value) : gate(std::move(value)) {}
    PausingClock(const PausingClock& other) : gate(other.gate) {
        if (gate->armed.exchange(false)) {
            gate->entered.set_value();
            gate->resume.wait();
        }
    }
    QDateTime operator()() const {
        return QDateTime::currentDateTime();
    }
    std::shared_ptr<ClockCopyGate> gate;
};
void restartRetainsInFlightReader() {
    QTemporaryDir directory(QDir(QDir::tempPath()).canonicalPath() +
                            QStringLiteral("/snow-diag-XXXXXX"));
    DiagnosticsService service;
    const auto gate = std::make_shared<ClockCopyGate>();
    std::promise<void> resume;
    gate->resume = resume.get_future().share();
    auto entered = gate->entered.get_future();
    auto lifetime = std::make_shared<int>(0);
    const std::weak_ptr<int> retiredSession = lifetime;
    auto options = optionsFor(QDir(directory.path()).filePath(QStringLiteral("source")));
    options.clock = PausingClock(gate);
    options.removeFile = [lifetime](const QString& path) { return QFile::remove(path); };
    lifetime.reset();
    require(service.initialize(std::move(options)), "retained-reader source initializes");
    gate->armed.store(true);
    auto reader = std::async(std::launch::async, [&] { return service.options(); });
    const bool paused = entered.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    const auto destination = QDir(directory.path()).filePath(QStringLiteral("destination"));
    const bool initialized = service.initialize(optionsFor(destination));
    const bool retained = !retiredSession.expired();
    resume.set_value();
    const auto snapshot = reader.get();
    service.shutdown();
    require(paused && initialized, "logger restarts while an options reader is in flight");
    require(retained && snapshot.directories ==
                            QStringList{QDir(directory.path()).filePath(QStringLiteral("source"))},
            "retired session stays alive until an in-flight reader finishes its snapshot");
}
void retentionAndRollover() {
    QTemporaryDir directory(QDir(QDir::tempPath()).canonicalPath() +
                            QStringLiteral("/snow-diag-XXXXXX"));
    std::atomic<qint64> time{
        QDateTime(QDate(2026, 9, 7), QTime(23, 59), QTimeZone::LocalTime).toMSecsSinceEpoch()};
    auto options = optionsFor(directory.path());
    options.clock = [&] { return QDateTime::fromMSecsSinceEpoch(time.load()); };
    const QString old =
        QDir(directory.path())
            .filePath(
                QStringLiteral("2026-08-31/snow-shot-aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa-000001.log"));
    const QString kept =
        QDir(directory.path())
            .filePath(
                QStringLiteral("2026-09-01/snow-shot-bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb-000001.log"));
    const QString unrelated =
        QDir(directory.path()).filePath(QStringLiteral("2026-08-31/user.log"));
    put(old, "old");
    put(kept, "kept");
    put(unrelated, "user");
    DiagnosticsService service;
    require(service.initialize(options), "retention initialize");
    require(!QFileInfo::exists(old), "eighth date expires");
    require(QFileInfo::exists(kept), "seventh date retained");
    require(QFileInfo::exists(unrelated), "unrelated files preserved");
    time.fetch_add(120000);
    service.record(QtInfoMsg, QStringLiteral("test"), QStringLiteral("midnight"));
    service.requestMaintenance();
    require(service.flush(), "midnight flush");
    require(service.status().currentFile.contains(QStringLiteral("2026-09-08")),
            "rotate at midnight");
    require(!QFileInfo::exists(kept), "retention advances while running");
    require(service.exportDay(QDate(2026, 9, 8)).get().success, "export uses requested day");
}
void fallbackPrivacyAndFailures() {
    QTemporaryDir directory(QDir(QDir::tempPath()).canonicalPath() +
                            QStringLiteral("/snow-diag-XXXXXX"));
    const QString blocked = QDir(directory.path()).filePath(QStringLiteral("file"));
    put(blocked, "not a directory");
    auto options = optionsFor(QDir(directory.path()).filePath(QStringLiteral("fallback")));
    options.directories.prepend(blocked);
    DiagnosticsService service;
    require(service.initialize(options), "fallback initialization");
    require(!service.status().fallbackReason.isEmpty(), "fallback must be visible");
    service.record(
        QtWarningMsg, QStringLiteral("test"), QStringLiteral("private"),
        QStringLiteral(
            "Authorization: Bearer topsecret api_key=secret https://host/a?token=secret"),
        {{QStringLiteral("body"), QStringLiteral("captured-content")}});
    require(service.flush(), "privacy flush");
    const auto result = service.exportDay(QDate::currentDate()).get();
    require(result.success, "privacy snapshot");
    const auto bytes = read(result.path);
    require(!bytes.contains("topsecret") && !bytes.contains("api_key=secret") &&
                !bytes.contains("captured-content"),
            "secrets and bodies excluded");
    const auto redacted = DiagnosticsService::sanitize(QStringLiteral(
        R"({"password":"quoted secret", "access_token": "private-token", 'client_secret': 'private-client'} https://user:private-pass@example.com/path)"));
    require(!redacted.contains(QStringLiteral("quoted secret")) &&
                !redacted.contains(QStringLiteral("private-")),
            "quoted credentials, tokens and URL passwords are redacted");
    service.shutdown();
    options.appendFile = [](const QString&, const QByteArray&) { return false; };
    require(service.initialize(options), "write failure must not prevent worker startup");
    require(!service.status().loggingAvailable && !service.status().lastError.isEmpty(),
            "write failure visible");
    require(!service.flush(), "flush cannot report success after a failed write");
}
void boundedQueueAndRecord() {
    QTemporaryDir directory(QDir(QDir::tempPath()).canonicalPath() +
                            QStringLiteral("/snow-diag-XXXXXX"));
    DiagnosticsService service;
    auto options = optionsFor(directory.path());
    options.queueRecords = 1;
    options.segmentBytes = 32768;
    options.dailyBytes = 65536;
    options.totalBytes = 131072;
    require(service.initialize(options), "bounded logger initialize");
    for (int i = 0; i < 10000; ++i) {
        service.record(QtInfoMsg, QStringLiteral("test"), QStringLiteral("flood"),
                       QString(20000, u'x'));
    }
    service.record(QtCriticalMsg, QStringLiteral("test"), QStringLiteral("important"));
    service.requestMaintenance();
    require(service.flush(std::chrono::seconds(10)), "bounded writer drains");
    require(service.status().droppedRecords > 0, "overload is accounted for");
    require(service.status().bytes <= options.totalBytes, "budget enforced");
    for (const QFileInfo& day :
         QDir(directory.path()).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        for (const QFileInfo& file :
             QDir(day.absoluteFilePath()).entryInfoList({QStringLiteral("*.log")}, QDir::Files)) {
            for (const auto& line : read(file.absoluteFilePath()).split('\n')) {
                require(line.size() < 16384, "individual records remain bounded");
            }
        }
    }
}
void liveSessionsAndDeletionFailures() {
    QTemporaryDir directory(QDir(QDir::tempPath()).canonicalPath() +
                            QStringLiteral("/snow-diag-XXXXXX"));
    const QString session = QStringLiteral("cccccccccccccccccccccccccccccccc");
    const QString old =
        QDir(directory.path())
            .filePath(QStringLiteral("2025-12-01/snow-shot-%1-000001.log").arg(session));
    put(old, "active");
    QLockFile other(old + QStringLiteral(".lock"));
    require(other.tryLock(), "other session lock");
    auto options = optionsFor(directory.path());
    options.clock = [] { return QDateTime(QDate(2026, 1, 1), QTime(12, 0)); };
    DiagnosticsService service;
    require(service.initialize(options), "live sessions initialize");
    require(QFileInfo::exists(old), "never remove another active session after clock changes");
    other.unlock();
    service.requestMaintenance();
    require(service.flush(), "unlocked cleanup");
    require(!QFileInfo::exists(old), "inactive expired session can be removed");
    service.shutdown();
    put(old, "undeletable");
    options.removeFile = [old](const QString& path) { return path != old && QFile::remove(path); };
    require(service.initialize(options), "degraded startup");
    require(QFileInfo::exists(old) && !service.status().lastError.isEmpty(),
            "cleanup failure remains visible");
    require(!service.exportDay(QDate(2026, 1, 1)).get().success,
            "degraded cleanup limits discretionary snapshots");
}
void closedSegmentsAndEmergencyRollover() {
    QTemporaryDir directory(QDir(QDir::tempPath()).canonicalPath() +
                            QStringLiteral("/snow-diag-XXXXXX"));
    DiagnosticsService service;
    auto options = optionsFor(directory.path());
    std::atomic<qint64> time{QDateTime(QDate(2026, 12, 31), QTime(23, 59)).toMSecsSinceEpoch()};
    options.clock = [&] { return QDateTime::fromMSecsSinceEpoch(time.load()); };
    options.installMessageHandler = true;
    options.segmentBytes = 16384;
    options.dailyBytes = 32768;
    options.totalBytes = 131072;
    require(service.initialize(options), "rollover logger starts");
    for (int i = 0; i < 12; ++i) {
        service.record(QtInfoMsg, QStringLiteral("test"), QStringLiteral("segment"),
                       QString(6000, u'x'));
        require(service.flush(), "segment flush");
    }
    service.requestMaintenance();
    require(service.flush(), "daily maintenance barrier");
    qint64 dayBytes = 0;
    const QString oldDay = QDir(directory.path()).filePath(QStringLiteral("2026-12-31"));
    for (const QFileInfo& file : QDir(oldDay).entryInfoList({QStringLiteral("*.log")}, QDir::Files))
        dayBytes += file.size();
    if (dayBytes > options.dailyBytes) {
        std::fprintf(stderr, "day bytes=%lld tracked=%lld error=%s\n", dayBytes,
                     service.status().bytes, qPrintable(service.status().lastError));
        for (const QFileInfo& file : QDir(oldDay).entryInfoList(QDir::Files))
            std::fprintf(stderr, "%s %lld\n", qPrintable(file.fileName()), file.size());
    }
    require(dayBytes <= options.dailyBytes, "closed segments are reclaimed during a live session");
    time.fetch_add(8LL * 24 * 60 * 60 * 1000);
    service.record(QtWarningMsg, QStringLiteral("test"), QStringLiteral("resume"));
    service.requestMaintenance();
    require(service.flush(), "resume flush");
    require(QDir(oldDay).entryList({QStringLiteral("*.log")}, QDir::Files).isEmpty(),
            "expired emergency and ordinary segments are removed across year change");
    require(service.status().currentFile.contains(QStringLiteral("2027-01-08")), "new year date");
}

void reentrantClockAndFiltering() {
    QTemporaryDir directory(QDir(QDir::tempPath()).canonicalPath() +
                            QStringLiteral("/snow-diag-XXXXXX"));
    DiagnosticsService service;
    auto options = optionsFor(directory.path());
    options.clock = [&] {
        service.record(QtInfoMsg, QStringLiteral("test"), QStringLiteral("nested"));
        return QDateTime::currentDateTime();
    };
    require(service.initialize(options), "reentrant clock starts without deadlock");
    service.record(QtDebugMsg, QStringLiteral("test"), QStringLiteral("filtered"));
    service.record(QtWarningMsg, QStringLiteral("test"), QStringLiteral("outer"));
    require(service.flush(), "reentrant writer flushes");
    const auto bytes = read(service.status().currentFile);
    require(!bytes.contains("filtered") && bytes.contains("outer"), "release severity filtering");
    require(service.exportDay(QDate::currentDate()).get().success,
            "a clock that records diagnostics can also be used for exports");
}
class FixtureCollector final : public CrashCollector {
  public:
    QString dump;
    QString metadata;
    QString pipe;
    std::atomic<bool> available{true};
    bool deleted = false;
    bool initialize(const QString&, const QString&, const QString&, QString*) override {
        return true;
    }
    CrashReportListing listReports() override {
        if (dump.isEmpty() || deleted)
            return {};
        return {{{QStringLiteral("oversized"),
                  dump,
                  QDateTime::currentDateTime(),
                  QFileInfo(dump).size(),
                  {}}}};
    }
    bool removeReport(const QString& id) override {
        deleted =
            id == QStringLiteral("oversized") && QFile::remove(dump) && QFile::remove(metadata);
        return deleted;
    }
    QString pipeName() const override {
        return pipe;
    }
    bool healthy() const override {
        return available.load();
    }
};

void collectorLossIsRecorded() {
    QTemporaryDir directory(QDir(QDir::tempPath()).canonicalPath() +
                            QStringLiteral("/snow-diag-XXXXXX"));
    auto collector = std::make_shared<FixtureCollector>();
    collector->pipe = QStringLiteral("test-crash-endpoint");
    auto options = optionsFor(directory.path());
    options.crashCollector = collector;
    options.enableCrashCapture = true;
    DiagnosticsService service;
    require(service.initialize(options), "initialize a logger with an available collector");
    const auto endpointKey = QStringLiteral("SNOW_SHOT_CRASHPAD_PIPE");
    require(service.childProcessEnvironment().value(endpointKey) == collector->pipe,
            "child processes receive the healthy collector endpoint");
    collector->available = false;
    service.requestMaintenance();
    require(service.flush() && service.flush(), "check collector health and persist the change");
    const auto environment = service.childProcessEnvironment();
    require(!service.status().crashCaptureAvailable && !environment.contains(endpointKey) &&
                environment.value(QStringLiteral("SNOW_SHOT_DIAGNOSTICS_SESSION")) ==
                    service.status().sessionId,
            "child processes retain session correlation and skip the failed collector");

    service.requestMaintenance();
    require(service.flush() && service.flush() &&
                read(service.status().currentFile).count("crash.capture_unavailable") == 1,
            "collector loss is recorded once while it remains unavailable");
}

void oversizedDumpAndJunctionExclusion() {
    QTemporaryDir directory(QDir(QDir::tempPath()).canonicalPath() +
                            QStringLiteral("/snow-diag-XXXXXX"));
    QTemporaryDir external(QDir(QDir::tempPath()).canonicalPath() +
                           QStringLiteral("/snow-diag-external-XXXXXX"));
    const QString protectedFile =
        QDir(external.path())
            .filePath(QStringLiteral("snow-shot-aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa-000001.log"));
    put(protectedFile, "unrelated evidence");
    const QString junction = QDir(directory.path()).filePath(QStringLiteral("2020-01-01"));
#ifdef Q_OS_WIN
    require(QProcess::execute(QStringLiteral("cmd.exe"),
                              {QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"),
                               QDir::toNativeSeparators(junction),
                               QDir::toNativeSeparators(external.path())}) == 0,
            "create junction fixture");
#endif
    auto collector = std::make_shared<FixtureCollector>();
    collector->dump =
        QDir(directory.path()).filePath(QStringLiteral("crashes/reports/oversized.dmp"));
    collector->metadata = collector->dump + QStringLiteral(".meta");
    put(collector->dump, QByteArray(80000, 'x'));
    put(collector->metadata, "metadata");
    auto options = optionsFor(directory.path());
    options.crashCollector = collector;
    options.enableCrashCapture = true;
    options.segmentBytes = 16384;
    options.dailyBytes = 32768;
    options.totalBytes = 65536;
    DiagnosticsService service;
    require(service.initialize(options), "oversized dump logger initializes");
    require(service.flush(), "dump maintenance flushes");
    require(collector->deleted && !QFileInfo::exists(collector->metadata),
            "dump deletion uses collector metadata API");
    require(service.status().bytes <= options.totalBytes,
            "completed oversized dump cannot exhaust budget");
    require(read(service.status().currentFile).contains("retention.dump_removed"),
            "dump removal is recorded");
    require(read(protectedFile) == "unrelated evidence", "cleanup never follows junctions");
}
void simultaneousSessionsAndPersistentSnapshot() {
    QTemporaryDir directory(QDir(QDir::tempPath()).canonicalPath() +
                            QStringLiteral("/snow-diag-XXXXXX"));
    const auto options = optionsFor(directory.path());
    DiagnosticsService first;
    DiagnosticsService second;
    require(first.initialize(options) && second.initialize(options), "simultaneous loggers");
    require(first.status().currentFile != second.status().currentFile,
            "session filenames never collide");
    first.record(QtWarningMsg, QStringLiteral("test"), QStringLiteral("first"));
    second.record(QtWarningMsg, QStringLiteral("test"), QStringLiteral("second"));
    require(first.flush() && second.flush(), "both sessions flush");
    const auto result = first.exportDay(QDate::currentDate()).get();
    require(result.success, "multi-session snapshot");
    const auto bytes = read(result.path);
    require(bytes.contains("first") && bytes.contains("second"), "snapshot merges sessions");
    first.protectSnapshot(result.path);
    require(first.flush(), "snapshot protection persisted");
    first.shutdown();
    second.requestMaintenance();
    require(second.flush(), "other process cleanup");
    require(QFileInfo::exists(result.path), "clipboard attachment survives publisher shutdown");
}
void handlerLifecycleAndMissingCollector() {
    QTemporaryDir directory(QDir(QDir::tempPath()).canonicalPath() +
                            QStringLiteral("/snow-diag-XXXXXX"));
    auto options = optionsFor(directory.path());
    options.installMessageHandler = true;
    options.enableCrashCapture = true;
    options.handlerPath = QDir(directory.path()).filePath(QStringLiteral("missing-handler.exe"));
    DiagnosticsService service;
    require(service.initialize(options), "missing helper does not prevent text logging");
    require(!service.status().crashCaptureAvailable && !service.status().lastError.isEmpty(),
            "missing helper visible");
    qWarning("lifecycle warning");
    require(service.flush(), "Qt adapter flushes");
    const auto records = read(service.status().currentFile);
    require(records.contains("lifecycle warning") && records.contains("crash.capture_unavailable"),
            "the log records Qt warnings and collector startup failure");
    const QString path = service.status().currentFile;
    service.shutdown();
    require(read(path).contains("session.clean_shutdown"),
            "orderly shutdown persists final record");
}

void verifyQtTeardown(int argc, char** argv) {
    QTemporaryDir directory(QDir(QDir::tempPath()).canonicalPath() +
                            QStringLiteral("/snow-diag-XXXXXX"));
    std::unique_ptr<DiagnosticsService> service;
    QString logPath, markerPath;
    bool markerDuringTeardown = false;
    {
        QCoreApplication app(argc, argv);
        auto options = optionsFor(directory.path());
        options.installMessageHandler = true;
        service = std::make_unique<DiagnosticsService>();
        require(service->initialize(options) && service->flush(),
                "start the teardown fixture logger");
        const auto status = service->status();
        logPath = status.currentFile;
        markerPath = QDir(directory.path())
                         .filePath(QStringLiteral("session-%1.open").arg(status.sessionId));
        auto* child = new QObject(&app);
        QObject::connect(child, &QObject::destroyed, [&] {
            markerDuringTeardown = QFileInfo::exists(markerPath);
            qWarning("Qt teardown fixture warning");
        });
    }
    service->shutdown();
    const auto records = read(logPath);
    const auto warning = records.indexOf("Qt teardown fixture warning");
    require(markerDuringTeardown && !QFileInfo::exists(markerPath) && warning >= 0 &&
                records.indexOf("session.clean_shutdown") > warning,
            "Qt-owned objects can log before the diagnostics session closes");
}
} // namespace
int main(int argc, char** argv) {
    try {
        if (argc == 2 && QByteArrayView(argv[1]) == "--qt-teardown") {
            verifyQtTeardown(argc, argv);
            return 0;
        }
        std::optional<DiagnosticsStartup> startup;
        QString startupMarker;
        if (argc == 4 && QByteArrayView(argv[1]) == "--abrupt-exit") {
            auto options = optionsFor(QString::fromLocal8Bit(argv[2]));
            options.installMessageHandler = true;
            startup.emplace(options);
            const QDir root(options.directories.front());
            const auto markers = root.entryList({QStringLiteral("session-*.open")}, QDir::Files);
            require(markers.size() == 1, "native startup reserves one session before Qt");
            startupMarker = markers.front();
        }
        QCoreApplication app(argc, argv);
#ifdef Q_OS_WIN
        if (app.arguments().size() == 3 && app.arguments().at(1) == u"--exit-on-event") {
            const auto name = app.arguments().at(2);
            WinHandle gate(OpenEventW(SYNCHRONIZE, FALSE, reinterpret_cast<LPCWSTR>(name.utf16())),
                           CloseHandle);
            require(gate && WaitForSingleObject(gate.get(), 5000) == WAIT_OBJECT_0,
                    "wait for the fixture to observe the process handle");
            ExitProcess(kNoDumpExitCode);
        }
#endif
        if (startup) {
            DiagnosticsService service;
            require(service.startPrepared(std::move(*startup)), "adopt the early crash session");
            require(startupMarker ==
                        QStringLiteral("session-%1.open").arg(service.status().sessionId),
                    "the logger adopts the original crash identity and marker");
            qWarning("prepared session adopted");
            require(service.flush() &&
                        read(service.status().currentFile).contains("prepared session adopted"),
                    "Qt messages reach the writer after early capture");
            service.record(QtWarningMsg, QStringLiteral("snow_shot.ocr"),
                           QStringLiteral("ocr.process_exit"),
                           QStringLiteral("private fixture message"));
            require(service.flush(), "persist fixture event");
            if (app.arguments().value(3) == u"kill") {
                std::fputs("ready\n", stdout);
                std::fflush(stdout);
                return app.exec();
            }
            std::_Exit(42);
        }
        childDiagnosticLines();
        recoverBeforeRetention(RecoveryWriteFailure::None);
        recoverBeforeRetention(RecoveryWriteFailure::Append);
#ifdef Q_OS_WIN
        crashBeforeParentStop();
        recoverBeforeRetention(RecoveryWriteFailure::CheckpointAndAppend);
#endif
        recoverAbruptExit(false);
        recoverAbruptExit(true);
        diagnosticTasksDistinguishBackgroundAndRequestedWork();
        scrollingMetadataAndReportCadence();
        displayMetadata();
#ifdef Q_OS_WIN
        captureBackendAttempts();
#endif
        concurrentRecordsAndSnapshots();
        restartPublishesPreparedSession();
        restartRetainsInFlightReader();
        retentionAndRollover();
        fallbackPrivacyAndFailures();
        boundedQueueAndRecord();
        liveSessionsAndDeletionFailures();
        simultaneousSessionsAndPersistentSnapshot();
        closedSegmentsAndEmergencyRollover();
        reentrantClockAndFiltering();
        collectorLossIsRecorded();
        oversizedDumpAndJunctionExclusion();
        handlerLifecycleAndMissingCollector();
        QProcess teardown;
        teardown.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--qt-teardown")});
        require(teardown.waitForFinished(10000), "teardown fixture completes");
        if (teardown.exitCode() != 0)
            std::fputs(teardown.readAllStandardError().constData(), stderr);
        require(teardown.exitStatus() == QProcess::NormalExit && teardown.exitCode() == 0,
                "the teardown fixture records the final Qt warning");
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
    return 0;
}
