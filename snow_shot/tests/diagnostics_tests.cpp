#include "../src/presentation/capture/screenshotscrollingdiagnostics.h"
#include "../src/diagnostics/diagnosticspolicy.h"
#include "warning_counter.h"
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

#ifdef Q_OS_WIN
void hideArtifact(const QString& path) {
    const auto* native = reinterpret_cast<LPCWSTR>(path.utf16());
    const auto attributes = GetFileAttributesW(native);
    require(attributes != INVALID_FILE_ATTRIBUTES &&
                SetFileAttributesW(native, attributes | FILE_ATTRIBUTE_HIDDEN),
            "hide a managed artifact");
}
#endif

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
#ifdef Q_OS_WIN
    if (externallyKilled) {
        hideArtifact(marker);
        hideArtifact(log.fileName());
        hideArtifact(QFileInfo(log).absolutePath());
    }
#endif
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
        } else if (bytes.contains("test.recovery_write")) {
            service.record(QtInfoMsg, QStringLiteral("test"),
                           QStringLiteral("test.recursive_write"));
        }
        return true;
    };
    require(service.initialize(std::move(options)) && service.flush() && service.flush(),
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
        require(event != u"test.recursive_write", "a log write cannot feed itself indefinitely");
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
        {QStringLiteral("count"), 2},    {QStringLiteral("display_id"), 29}};
    auto input = fields;
    input.insert(QStringLiteral("display_serial"), QStringLiteral("private-serial"));
    service.record(QtInfoMsg, QStringLiteral("snow_shot.platform"),
                   QStringLiteral("display.configuration"), {}, input);
    service.record(QtInfoMsg, QStringLiteral("snow_shot.platform"),
                   QStringLiteral("display.configuration"), {},
                   {{QStringLiteral("display_id"), QStringLiteral("private-identifier")}});
    service.record(QtInfoMsg, QStringLiteral("snow_shot.platform"),
                   QStringLiteral("display.removed"), {}, {{QStringLiteral("display_id"), 29}});
    const auto exported = service.exportDay(QDate::currentDate()).get();
    require(exported.success, "display metadata exports");
    int configurations = 0;
    bool removed = false;
    for (const auto& line : read(exported.path).split('\n')) {
        const auto record = QJsonDocument::fromJson(line).object();
        const auto metadata = record.value(QStringLiteral("fields")).toObject();
        if (record.value(QStringLiteral("event")) == QStringLiteral("display.configuration")) {
            require(metadata == (configurations == 0 ? fields : QJsonObject{}),
                    "only numeric display IDs survive alongside geometry and refresh rate");
            ++configurations;
        } else if (record.value(QStringLiteral("event")) == QStringLiteral("display.removed")) {
            require(metadata.isEmpty(), "display IDs are scoped to configuration events");
            removed = true;
        }
    }
    require(configurations == 2 && removed, "display events persisted");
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
    require(service.flush() &&
                read(service.status().currentFile).count("session.date_changed") == 1,
            "rotating on the first new-day record must not consume the date change");
    require(!QFileInfo::exists(kept), "retention advances while running");
    require(service.exportDay(QDate(2026, 9, 8)).get().success, "export uses requested day");
}
void rolloverWhileMaintenanceLocked() {
    QTemporaryDir directory(QDir(QDir::tempPath()).canonicalPath() +
                            QStringLiteral("/snow-diag-XXXXXX"));
    std::atomic<qint64> time{QDateTime(QDate(2026, 12, 25), QTime(23, 59)).toMSecsSinceEpoch()};
    const auto expiring = directory.filePath(
        QStringLiteral("2026-12-19/snow-shot-aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa-000001.log"));
    put(expiring, "seventh day");
    std::promise<void> removed;
    auto cleanup = removed.get_future();
    auto options = optionsFor(directory.path());
    options.clock = [&] { return QDateTime::fromMSecsSinceEpoch(time.load()); };
    options.removeFile = [&](const QString& path) {
        const bool ok = QFile::remove(path);
        if (ok && path == expiring)
            removed.set_value();
        return ok;
    };
    DiagnosticsService service;
    require(service.initialize(options) && service.flush(), "initialize before midnight");
    require(!read(service.status().currentFile).contains("session.date_changed"),
            "startup is not a date change");
    QLockFile lock(directory.filePath(QStringLiteral("maintenance.lock")));
    require(lock.tryLock(0), "hold the maintenance lock across midnight");
    time.fetch_add(120000);
    // Maintenance may precede the queued date-change event.
    service.requestMaintenance();
    require(service.flush(), "the original segment still flushes during rollover");
    for (int i = 0; i < 5; ++i)
        require(service.flush(), "writer stays responsive during lock contention");
    const auto path = service.status().currentFile;
    const auto rollover = read(path);
    require(path.contains(QStringLiteral("2026-12-26")) &&
                rollover.count("session.date_changed") == 1,
            "a skipped cleanup must not keep reporting the same date change");
    const auto fields =
        QJsonDocument::fromJson(rollover).object().value(QStringLiteral("fields")).toObject();
    require(fields.value(QStringLiteral("previous_date")).toString() == u"2026-12-25" &&
                fields.value(QStringLiteral("current_date")).toString() == u"2026-12-26",
            "the rollover identifies both local dates");
    require(QFileInfo::exists(expiring), "cleanup respects the other writer's lock");
    lock.unlock();
    require(cleanup.wait_for(std::chrono::seconds(5)) == std::future_status::ready,
            "the idle writer retries cleanup after lock contention");
    require(service.flush() && service.flush() && read(path).count("session.date_changed") == 1,
            "catching up on cleanup must not replay the rollover");
    time.fetch_sub(120000);
    service.record(QtInfoMsg, QStringLiteral("test"), QStringLiteral("clock.reset"));
    require(service.flush() && service.flush() &&
                read(service.status().currentFile).count("session.date_changed") == 1,
            "a backward date change is reported once in its own segment");
}

void failedRolloverReportsUnavailableUntilRecovery() {
    QTemporaryDir root(QDir(QDir::tempPath()).canonicalPath() +
                       QStringLiteral("/snow-diag-XXXXXX"));
    auto options = optionsFor(root.path());
    std::atomic<int> day{26};
    options.clock = [&] { return QDateTime(QDate(2026, 12, day.load()), QTime(12, 0)); };
    DiagnosticsService service;
    require(service.initialize(options) && service.flush(), "open the first day's segment");
    const auto original = service.status().currentFile;
    const auto obstruction = root.filePath(QStringLiteral("2026-12-27"));
    put(obstruction, "not a directory");
    day = 27;
    service.record(QtCriticalMsg, QStringLiteral("test"), QStringLiteral("blocked.rollover"));
    require(!service.flush() && !service.flush(),
            "a closed segment cannot acknowledge a failed rollover");
    const auto failed = service.status();
    require(!failed.loggingAvailable && failed.currentFile.isEmpty() &&
                !failed.lastError.isEmpty() && failed.droppedRecords > 0 &&
                !read(original).contains("blocked.rollover"),
            "an inaccessible day directory invalidates the previous segment");

    require(QFile::remove(obstruction), "unblock the new day's directory");
    service.record(QtWarningMsg, QStringLiteral("test"), QStringLiteral("recovered.rollover"));
    require(service.flush(), "a successful reopen restores flushes");
    const auto recovered = service.status();
    require(recovered.loggingAvailable && recovered.lastError.isEmpty() &&
                QFileInfo(recovered.currentFile).absolutePath() == obstruction &&
                read(recovered.currentFile).contains("recovered.rollover"),
            "recovery publishes the new segment and clears the temporary error");
}

void backlogDrainsIntoItsOriginalSegment() {
    QTemporaryDir root(QDir(QDir::tempPath()).canonicalPath() +
                       QStringLiteral("/snow-diag-XXXXXX"));
    auto options = optionsFor(root.path());
    std::atomic<int> day{26};
    options.clock = [&] { return QDateTime(QDate(2026, 12, day.load()), QTime(12, 0)); };
    std::promise<void> entered;
    auto blocked = entered.get_future();
    std::promise<void> release;
    auto resumed = release.get_future().share();
    options.appendFile = [&](const QString& path, const QByteArray& bytes) {
        if (bytes.contains("hold.writer")) {
            entered.set_value();
            resumed.wait();
        }
        QFile file(path);
        return file.open(QIODevice::Append) && file.write(bytes) == bytes.size();
    };
    DiagnosticsService service;
    require(service.initialize(options) && service.flush(), "start a writer before midnight");
    const auto path = service.status().currentFile;
    service.record(QtInfoMsg, QStringLiteral("test"), QStringLiteral("hold.writer"));
    const bool reached = blocked.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    for (int i = 0; i < 20; ++i)
        service.record(QtInfoMsg, QStringLiteral("test"), QStringLiteral("previous.day"));
    day = 27;
    release.set_value();
    require(reached && service.flush() && service.flush(), "drain both sides of midnight");
    require(
        QFileInfo(path).dir().entryList({QStringLiteral("snow-shot-*.log")}, QDir::Files).size() ==
                1 &&
            read(path).count("previous.day") == 20,
        "all queued records share yesterday's segment");
    const auto next = service.status().currentFile;
    require(next != path && read(next).count("session.date_changed") == 1,
            "rotate when the first new-day record arrives");
}

void budgetWhileMaintenanceLocked(bool daily) {
    QTemporaryDir directory(QDir(QDir::tempPath()).canonicalPath() +
                            QStringLiteral("/snow-diag-XXXXXX"));
    auto options = optionsFor(directory.path());
    options.segmentBytes = 16384;
    options.dailyBytes = daily ? 32768 : 131072;
    options.totalBytes = daily ? 131072 : 32768;
    options.clock = [] { return QDateTime(QDate(2026, 12, 26), QTime(12, 0)); };
    DiagnosticsService service;
    require(service.initialize(options), "initialize bounded logger before contention");
    QLockFile lock(directory.filePath(QStringLiteral("maintenance.lock")));
    require(lock.tryLock(0), "prevent budget reclamation");
    for (int i = 0; i < 10; ++i)
        service.record(QtInfoMsg, QStringLiteral("test"), QStringLiteral("large"),
                       QString(6000, u'x'));
    require(service.flush(), "drain bounded writes");
    qint64 bytes = 0;
    const auto day = QFileInfo(service.status().currentFile).dir();
    for (const auto& file : day.entryInfoList({QStringLiteral("*.log")}, QDir::Files))
        bytes += QFileInfo(file.absoluteFilePath()).size();
    require(bytes <= options.dailyBytes && service.status().bytes <= options.totalBytes &&
                service.status().droppedRecords > 0,
            "failed cleanup cannot bypass the daily or total limit");
    lock.unlock();
    service.requestMaintenance();
    service.record(QtWarningMsg, QStringLiteral("test"), QStringLiteral("resumed"));
    require(service.flush() && read(service.status().currentFile).contains("resumed"),
            "logging resumes once space can be reclaimed");
}

void impossibleRecordPreservesHistory(bool daily) {
    QTemporaryDir root(QDir(QDir::tempPath()).canonicalPath() +
                       QStringLiteral("/snow-diag-XXXXXX"));
    auto options = optionsFor(root.path());
    options.clock = [] { return QDateTime(QDate(2026, 12, 26), QTime(12, 0)); };
    options.segmentBytes = 16 * 1024;
    options.dailyBytes = daily ? 32 * 1024 : 128 * 1024;
    options.totalBytes = daily ? 128 * 1024 : 32 * 1024;
    const auto other = root.filePath(
        QStringLiteral("%1/snow-shot-aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa-000001.log")
            .arg(daily ? QStringLiteral("2026-12-26") : QStringLiteral("2026-12-25")));
    put(other, QByteArray(21500, 'x'));
    QLockFile active(other + QStringLiteral(".lock"));
    require(active.tryLock(0), "reserve space for an active session");
    if (daily) {
        // Reclaiming another day's logs cannot satisfy today's daily limit.
        put(root.filePath(
                QStringLiteral("2026-12-25/snow-shot-bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb-000001.log")),
            QByteArray(8000, 'h'));
    }
    DiagnosticsService service;
    require(service.initialize(options), "initialize the reservation fixture");
    service.record(QtInfoMsg, QStringLiteral("test"), QStringLiteral("existing.evidence"),
                   QString(6000, u'a'));
    require(service.flush(), "persist the current segment before rotation");
    const auto path = service.status().currentFile;
    const auto original = read(path);
    const auto expired = root.filePath(
        QStringLiteral("2026-12-19/snow-shot-cccccccccccccccccccccccccccccccc-000001.log"));
    put(expired, "expired");
    // Two-byte UTF-8 characters force rotation without hitting the message character limit.
    service.record(QtWarningMsg, QStringLiteral("test"), QStringLiteral("cannot.fit"),
                   QString(6500, u'\u03bb'));
    require(service.flush() && service.status().droppedRecords == 1 && QFileInfo::exists(path) &&
                read(path) == original,
            "an impossible reservation must leave the previous segment intact");
    require(!QFileInfo::exists(expired), "age cleanup still runs for a rejected reservation");
    service.record(QtCriticalMsg, QStringLiteral("test"), QStringLiteral("small.critical"));
    require(service.flush() && read(service.status().currentFile).contains("small.critical") &&
                read(path) == original,
            "a smaller record can still be written without reclaiming history");
}

void initialInventoryWhileLocked(bool daily) {
    QTemporaryDir root(QDir(QDir::tempPath()).canonicalPath() +
                       QStringLiteral("/snow-diag-XXXXXX"));
    auto options = optionsFor(root.path());
    options.segmentBytes = 16384;
    options.dailyBytes = daily ? 32768 : 131072;
    options.totalBytes = daily ? 131072 : 32768;
    options.clock = [] { return QDateTime(QDate(2026, 12, 26), QTime(12, 0)); };
    const auto old = root.filePath(
        QStringLiteral("2026-12-26/snow-shot-aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa-000001.log"));
    put(old, QByteArray(28000, 'x'));
    QLockFile lock(root.filePath(QStringLiteral("maintenance.lock")));
    require(lock.tryLock(0), "prevent pruning before initialization");
    DiagnosticsService service;
    require(service.initialize(options) && service.flush() && service.status().bytes > 28000,
            "the startup inventory includes existing logs while allowing writes that fit");
    service.record(QtWarningMsg, QStringLiteral("test"), QStringLiteral("overflow"),
                   QString(6000, u'x'));
    require(service.flush() && QFileInfo::exists(old) && service.status().droppedRecords > 0 &&
                !read(service.status().currentFile).contains("overflow") &&
                service.status().bytes <= 32768,
            "a locked startup cannot assume an empty directory or evict a file");
    lock.unlock();
    service.requestMaintenance();
    service.record(QtWarningMsg, QStringLiteral("test"), QStringLiteral("recovered"),
                   QString(6000, u'x'));
    require(service.flush() && !QFileInfo::exists(old) &&
                read(service.status().currentFile).contains("recovered"),
            "pruning and admission resume after the lock is released");
}

#ifdef Q_OS_WIN
void hiddenLogsRemainInBudget() {
    QTemporaryDir root(QDir(QDir::tempPath()).canonicalPath() +
                       QStringLiteral("/snow-diag-XXXXXX"));
    auto options = optionsFor(root.path());
    options.segmentBytes = 16384;
    options.dailyBytes = 32768;
    options.totalBytes = 65536;
    options.clock = [] { return QDateTime(QDate(2026, 12, 26), QTime(12, 0)); };
    const auto day = root.filePath(QStringLiteral("2026-12-26"));
    const auto hidden =
        QDir(day).filePath(QStringLiteral("snow-shot-aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa-000001.log"));
    put(hidden, QByteArray(13000, 'x'));
    hideArtifact(day);
    hideArtifact(hidden);
    DiagnosticsService service;
    require(service.initialize(options) && service.flush() && service.status().bytes > 13000,
            "hidden files count towards startup storage");
    for (int i = 0; i < 24; ++i)
        service.record(QtInfoMsg, QStringLiteral("test"), QStringLiteral("rotate"),
                       QString(6000, u'x'));
    require(service.flush() && service.flush() && service.flush(), "finish rotating hidden logs");
    qint64 total = 0;
    for (const auto& file :
         QDir(day).entryInfoList({QStringLiteral("*.log")}, QDir::Files | QDir::Hidden))
        total += QFileInfo(file.absoluteFilePath()).size();
    require(total > 0 && total <= options.dailyBytes && !QFileInfo::exists(hidden) &&
                service.status().bytes >= total && service.status().bytes <= options.totalBytes,
            "all rotations enforce the limits even under a hidden date directory");
}
#endif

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
    const auto home = QDir::homePath();
    require(DiagnosticsService::sanitize(home) == QStringLiteral("<home>") &&
                DiagnosticsService::sanitize(QDir::toNativeSeparators(home)) ==
                    QStringLiteral("<home>"),
            "profile directories are redacted in both portable and native paths");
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
    require(!bytes.contains("nested"), "reading the clock must not feed the writer queue");
    require(service.exportDay(QDate::currentDate()).get().success,
            "a clock that records diagnostics can also be used for exports");
}
void writerFeedbackStopsAtOneGeneration() {
    QTemporaryDir root(QDir(QDir::tempPath()).canonicalPath() +
                       QStringLiteral("/snow-diag-XXXXXX"));
    auto options = optionsFor(root.path());
    options.queueRecords = 1;
    std::atomic<int> calls{0};
    std::atomic<bool> inject{false};
    DiagnosticsService service;
    options.appendFile = [&](const QString& path, const QByteArray& bytes) {
        QFile file(path);
        if (!file.open(QIODevice::Append) || file.write(bytes) != bytes.size())
            return false;
        if (inject && ++calls <= 16) {
            // Distinct structured events bypass message coalescing.
            service.record(QtInfoMsg, QStringLiteral("test"), QStringLiteral("writer.first"));
            service.record(QtInfoMsg, QStringLiteral("test"), QStringLiteral("writer.second"));
        }
        return true;
    };
    require(service.initialize(options) && service.flush(), "initialize one-slot writer");
    inject = true;
    service.record(QtInfoMsg, QStringLiteral("test"), QStringLiteral("seed"));
    for (int i = 0; i < 8; ++i)
        require(service.flush(), "drain writer-generated records and the drop report");
    inject = false;
    const auto records = read(service.status().currentFile);
    require(
        calls == 3 && records.count("writer.first") == 1 && !records.contains("writer.second") &&
            records.count("logger.records_dropped") == 1 && service.status().droppedRecords == 1,
        "drop reporting cannot evict the first diagnostic or trigger another report");
}

void shutdownFollowsTheLastDropSummary() {
    QTemporaryDir root(QDir(QDir::tempPath()).canonicalPath() +
                       QStringLiteral("/snow-diag-XXXXXX"));
    auto options = optionsFor(root.path());
    options.queueRecords = 1;
    std::promise<void> entered;
    auto blocked = entered.get_future();
    std::promise<void> release;
    auto resumed = release.get_future().share();
    options.appendFile = [&](const QString& path, const QByteArray& bytes) {
        if (bytes.contains("hold.writer")) {
            entered.set_value();
            resumed.wait();
        }
        QFile file(path);
        return file.open(QIODevice::Append) && file.write(bytes) == bytes.size();
    };
    DiagnosticsService service;
    require(service.initialize(options) && service.flush(), "start shutdown ordering fixture");
    service.record(QtInfoMsg, QStringLiteral("test"), QStringLiteral("hold.writer"));
    const auto reached = blocked.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    service.record(QtInfoMsg, QStringLiteral("test"), QStringLiteral("last.accepted"));
    service.record(QtInfoMsg, QStringLiteral("test"), QStringLiteral("overflow"));
    release.set_value();
    service.shutdown();
    const auto bytes = read(service.status().currentFile);
    require(reached && bytes.contains("last.accepted") && !bytes.contains("overflow") &&
                bytes.count("logger.records_dropped") == 1 &&
                bytes.indexOf("logger.records_dropped") > bytes.indexOf("last.accepted") &&
                bytes.count("session.clean_shutdown") == 1 &&
                bytes.indexOf("session.clean_shutdown") > bytes.indexOf("logger.records_dropped"),
            "shutdown drains accepted evidence and reports drops before the clean marker");
}

void blockedDropReportSurvivesRecovery() {
    QTemporaryDir root(QDir(QDir::tempPath()).canonicalPath() +
                       QStringLiteral("/snow-diag-XXXXXX"));
    auto options = optionsFor(root.path());
    options.queueRecords = 1;
    options.segmentBytes = 16384;
    options.totalBytes = 32768;
    std::promise<void> entered;
    auto blocked = entered.get_future();
    std::promise<void> release;
    auto resumed = release.get_future().share();
    options.appendFile = [&](const QString& path, const QByteArray& bytes) {
        if (bytes.contains("hold.writer")) {
            entered.set_value();
            resumed.wait();
        }
        QFile file(path);
        if (!file.open(QIODevice::Append) || file.write(bytes) != bytes.size())
            return false;
        // Force the summary to reserve a new segment under contention.
        return !bytes.contains("last.accepted") || file.resize(options.segmentBytes);
    };
    DiagnosticsService service;
    require(service.initialize(options) && service.flush(), "initialize the drop report fixture");
    QLockFile lock(root.filePath(QStringLiteral("maintenance.lock")));
    require(lock.tryLock(0), "hold the lock until after the first report attempt");
    const auto other =
        QFileInfo(service.status().currentFile)
            .dir()
            .filePath(QStringLiteral("snow-shot-aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa-000001.log"));
    put(other, QByteArray(16384, 'x'));
    service.record(QtInfoMsg, QStringLiteral("test"), QStringLiteral("hold.writer"));
    const bool reached = blocked.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    service.record(QtInfoMsg, QStringLiteral("test"), QStringLiteral("last.accepted"));
    service.record(QtInfoMsg, QStringLiteral("test"), QStringLiteral("overflow"));
    release.set_value();
    require(reached && service.flush() && service.status().bytes >= options.totalBytes &&
                service.status().droppedRecords == 1,
            "a refused summary never counts itself as a lost record");
    require(QFile::remove(other), "release occupied budget");
    lock.unlock();
    service.requestMaintenance();
    require(service.flush() && service.flush(), "retry reporting after storage recovery");
    service.shutdown();
    const auto records = read(service.status().currentFile);
    require(records.count("logger.records_dropped") == 1 && records.contains("\"count\":1") &&
                records.contains("session.clean_shutdown") && !records.contains("unreported_drops"),
            "acknowledge the original loss once, only after the summary is written");
}

void dropsDuringReport(bool failFirstReport) {
    using namespace std::chrono_literals;
    QTemporaryDir root(QDir(QDir::tempPath()).canonicalPath() +
                       QStringLiteral("/snow-diag-XXXXXX"));
    auto options = optionsFor(root.path());
    options.queueRecords = 1;
    std::promise<void> entered;
    auto blocked = entered.get_future();
    std::promise<void> release;
    auto resumed = release.get_future().share();
    DiagnosticsService service;
    int attempts = 0;
    options.appendFile = [&](const QString& path, const QByteArray& bytes) {
        if (bytes.contains("seed.loss")) {
            // While the writer is here the one-slot queue cannot drain.
            service.record(QtInfoMsg, QStringLiteral("test"), QStringLiteral("first.accepted"));
            service.record(QtInfoMsg, QStringLiteral("test"), QStringLiteral("first.dropped"));
        }
        if (bytes.contains("logger.records_dropped") && ++attempts == 1) {
            entered.set_value();
            resumed.wait();
            if (failFirstReport)
                return false;
        }
        QFile file(path);
        return file.open(QIODevice::Append) && file.write(bytes) == bytes.size();
    };
    require(service.initialize(options) && service.flush(), "initialize concurrent drops fixture");
    service.record(QtInfoMsg, QStringLiteral("test"), QStringLiteral("seed.loss"));
    const bool reached = blocked.wait_for(5s) == std::future_status::ready;
    service.record(QtInfoMsg, QStringLiteral("test"), QStringLiteral("second.accepted"));
    service.record(QtInfoMsg, QStringLiteral("test"), QStringLiteral("second.dropped"));
    release.set_value();
    service.shutdown();
    const auto records = read(service.status().currentFile);
    const auto expected = failFirstReport ? "\"count\":2" : "\"count\":1";
    const int summaries = failFirstReport ? 1 : 2;
    require(reached && attempts == 2 && service.status().droppedRecords == 2 &&
                records.count("logger.records_dropped") == summaries &&
                records.count(expected) == summaries && !records.contains("unreported_drops"),
            "only a delivered report clears the original losses and concurrent drops survive");
}

void retentionCannotEvictItsWayIntoAnotherSummary() {
    QTemporaryDir root(QDir(QDir::tempPath()).canonicalPath() +
                       QStringLiteral("/snow-diag-XXXXXX"));
    auto options = optionsFor(root.path());
    options.segmentBytes = 16384;
    options.dailyBytes = 2 * options.segmentBytes;
    std::atomic<int> summaries{0};
    options.appendFile = [&](const QString& path, const QByteArray& bytes) {
        if (bytes.contains("retention.removed"))
            ++summaries;
        QFile file(path);
        return file.open(QIODevice::Append) && file.write(bytes) == bytes.size() &&
               (summaries > 8 || file.resize(options.segmentBytes));
    };
    DiagnosticsService service;
    require(service.initialize(options) && service.flush(), "start with a full segment");
    for (int i = 0; i < 2; ++i)
        service.record(QtInfoMsg, QStringLiteral("test"), QStringLiteral("seed"));
    for (int i = 0; i < 8; ++i)
        require(service.flush(), "drain retention summaries");
    require(summaries == 1, "evicting a segment for the summary does not schedule another summary");
}

void maintenanceClockDistinguishesSlowWorkFromSuspension() {
    using namespace std::chrono_literals;
    const QDateTime start(QDate(2026, 12, 26), QTime(12, 0));
    require(!detail::clockDiscontinuity(start, start.addSecs(8), 8s, 1s),
            "a slow scan followed by a normal wait is not a time jump");
    require(detail::clockDiscontinuity(start, start.addSecs(8), 8s, 7s),
            "an unusually long wait still triggers maintenance after resume");
    require(detail::clockDiscontinuity(start, start.addSecs(-8), 1s, 1s) &&
                detail::clockDiscontinuity(start, start.addSecs(8), 1s, 1s),
            "wall clock jumps in either direction trigger maintenance");
}

class FixtureCollector final : public CrashCollector {
  public:
    QString dump;
    QString metadata;
    QString pipe;
    std::atomic<bool> available{true};
    std::atomic<int> scans{0};
    bool deleted = false;
    bool initialize(const QString&, const QString&, const QString&, QString*) override {
        return true;
    }
    CrashReportListing listReports() override {
        ++scans;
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

void segmentCollisionPreservesCollectorError() {
    QTemporaryDir root(QDir(QDir::tempPath()).canonicalPath() +
                       QStringLiteral("/snow-diag-XXXXXX"));
    auto options = optionsFor(root.path());
    options.clock = [] { return QDateTime(QDate(2026, 12, 26), QTime(12, 0)); };
    options.segmentBytes = 16 * 1024;
    options.crashCollector = std::make_shared<FixtureCollector>();
    options.enableCrashCapture = true;
    options.crashCaptureDirectory = root.filePath(QStringLiteral("blocked-crashes"));
    put(options.crashCaptureDirectory, "not a directory");
    DiagnosticsService service;
    require(service.initialize(options), "initialize with an unavailable crash database");
    const QString payload(6000, u'\u03bb');
    service.record(QtInfoMsg, QStringLiteral("test"), QStringLiteral("fill.segment"), payload);
    require(service.flush(), "fill the first segment");
    const auto initial = service.status();
    require(!initial.crashCaptureAvailable && !initial.lastError.isEmpty(),
            "the collector error is visible before rotation");
    const auto occupied =
        QFileInfo(initial.currentFile)
            .dir()
            .filePath(QStringLiteral("snow-shot-%1-000002.log").arg(initial.sessionId));
    put(occupied, "existing file");
    service.record(QtWarningMsg, QStringLiteral("test"), QStringLiteral("rotate"), payload);
    require(!service.flush(), "a segment name collision fails the flush");
    const auto failed = service.status();
    require(!failed.loggingAvailable && failed.currentFile.isEmpty() &&
                !failed.lastError.isEmpty() && failed.lastError != initial.lastError &&
                read(occupied) == "existing file",
            "a failed open reports the segment error and preserves the existing file");
    QLockFile probe(occupied + QStringLiteral(".lock"));
    require(probe.tryLock(0), "a failed open releases its segment lock");
    probe.unlock();
    service.record(QtInfoMsg, QStringLiteral("test"), QStringLiteral("after.collision"));
    require(service.flush() && service.status().lastError == initial.lastError &&
                read(service.status().currentFile).contains("after.collision"),
            "a new segment restores the underlying collector error");
}

void fullSegmentDoesNotRepeatMaintenance() {
    QTemporaryDir directory(QDir(QDir::tempPath()).canonicalPath() +
                            QStringLiteral("/snow-diag-XXXXXX"));
    auto options = optionsFor(directory.path());
    auto collector = std::make_shared<FixtureCollector>();
    options.crashCollector = collector;
    options.enableCrashCapture = true;
    options.segmentBytes = 16384;
    options.clock = [] { return QDateTime(QDate(2026, 12, 26), QTime(12, 0)); };
    options.appendFile = [limit = options.segmentBytes](const QString& path,
                                                        const QByteArray& bytes) {
        QFile file(path);
        return file.open(QIODevice::Append) && file.write(bytes) == bytes.size() &&
               file.resize(limit);
    };
    DiagnosticsService service;
    require(service.initialize(options) && service.flush() &&
                QFileInfo(service.status().currentFile).size() == options.segmentBytes,
            "start with a segment exactly at the rotation limit");
    const int scans = collector->scans.load();
    require(scans > 0 && service.flush() && service.flush() && collector->scans.load() == scans,
            "a full segment must not trigger maintenance on every wake");
}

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
void repeatedMessagesStayBounded() {
    using namespace std::chrono_literals;
    detail::MessageBursts bursts;
    const detail::SteadyClock::time_point start{};
    const QDate date(2026, 12, 26);
    const auto observe = [&](int key, QDate day, auto when) -> std::optional<qint64> {
        const auto admission = bursts.observe(detail::MessageStream::QtWarning,
                                              {{QStringLiteral("key"), key}}, day, when);
        if (!admission)
            return std::nullopt;
        return admission->repeats;
    };
    require(observe(-1, date, start) == 0 && observe(-1, date, start) == 0 &&
                !observe(-1, date, start + 1s) && !observe(-1, date, start + 59s) &&
                observe(-1, date, start + 60s) == 2,
            "a new interval includes the previous interval's suppressed count");
    require(observe(-1, date, start + 60s) == 0 && !observe(-1, date, start + 60s) &&
                observe(-1, date.addDays(1), start + 60s) == 1,
            "the first observation of a new date is retained");
    const auto pending =
        bursts.observe(detail::MessageStream::QtWarning, {{QStringLiteral("key"), -1}},
                       date.addDays(1), start + 60s);
    require(pending.has_value(), "a second observation reserves the last slot");
    pending->cancel();
    require(observe(-1, date.addDays(1), start + 60s) == 0,
            "an unwritten observation does not consume the last slot");
    for (int i = 0; i < 64; ++i)
        require(observe(i, date, start + 61s) == 0, "new evidence survives cache pressure");
    require(observe(-1, date.addDays(1), start + 62s) == 0 &&
                observe(-1, date.addDays(1), start + 62s) == 0,
            "the oldest entry was retired");

    QTemporaryDir root(QDir(QDir::tempPath()).canonicalPath() +
                       QStringLiteral("/snow-diag-XXXXXX"));
    auto options = optionsFor(root.path());
    options.installMessageHandler = true;
    std::atomic<int> day{26};
    options.clock = [&] { return QDateTime(QDate(2026, 12, day.load()), QTime(12, 0)); };
    DiagnosticsService service;
    require(service.initialize(options), "initialize burst fixture");
    const auto emitWarning = [] { qWarning("repeated Qt warning"); };
    const auto child = [&](const QString& event, int pid, int duration) {
        service.record(
            QtWarningMsg, QStringLiteral("child"), event, QStringLiteral("stderr line"),
            {{QStringLiteral("child_pid"), pid}, {QStringLiteral("duration_ms"), duration}});
    };
    for (int i = 0; i < 32; ++i) {
        emitWarning();
        child(QStringLiteral("ocr.stderr"), 1, i);
        child(QStringLiteral("updater.stderr"), 2, i);
        child(QStringLiteral("updater.stderr_oversized"), 2, i);
        child(QStringLiteral("ocr.stderr_oversized"), 1, i);
        service.record(QtCriticalMsg, QStringLiteral("child"), QStringLiteral("ocr.process_fatal"));
    }
    child(QStringLiteral("ocr.stderr"), 3, 0);
    qCritical("repeated Qt warning");
    qWarning("distinct Qt warning");
    require(service.flush() && service.flush(), "drain a burst without background summaries");
    const auto path = service.status().currentFile;
    const auto bytes = read(path);
    require(bytes.count("repeated Qt warning") == 3 && bytes.count("distinct Qt warning") == 1 &&
                bytes.count("stderr line") == 9 && bytes.count("ocr.process_fatal") == 32 &&
                service.status().droppedRecords == 0,
            "message bursts retain distinct severity, source, child and every structured fatal");
    day = 27;
    emitWarning();
    require(service.flush() && service.flush(), "rotate a message burst into the next day");
    const auto nextPath = service.status().currentFile;
    require(nextPath != path && read(nextPath).count("\"suppressed_repeats\":30") == 1,
            "the next matching observation carries the suppressed count exactly once");
    service.shutdown();
    require(read(nextPath).contains("\"suppressed_repeats_total\":150"),
            "clean shutdown reports the session total without counting queue drops");
    require(service.initialize(options), "restart the same service");
    emitWarning();
    require(service.flush() && read(service.status().currentFile).count("repeated Qt warning") == 1,
            "the repeat cache does not cross sessions");
}

void lateCancellationReturnsRepeatsAcrossWindows() {
    using namespace std::chrono_literals;
    const detail::SteadyClock::time_point start{};
    const QDate date(2026, 12, 26);
    for (const bool midnight : {false, true}) {
        detail::MessageBursts bursts;
        const auto observe = [&](QDate day, auto when) {
            return bursts.observe(detail::MessageStream::QtInfo, {{QStringLiteral("key"), 1}}, day,
                                  when);
        };
        require(observe(date, start) && observe(date, start) && !observe(date, start),
                "suppress the third occurrence");
        const auto pending = observe(date, start + 60s);
        require(pending && pending->repeats == 1, "queue a record carrying the prior count");
        const auto nextDate = midnight ? date.addDays(1) : date;
        const auto nextStart = start + (midnight ? 61s : 120s);
        const auto first = observe(nextDate, nextStart);
        require(first && first->repeats == 0, "a queued count is already reserved");
        pending->cancel();
        const auto second = observe(nextDate, nextStart);
        require(second && second->repeats == 1 && !observe(nextDate, nextStart),
                "late cancellation restores the count without freeing a new window's slot");
        const auto later = observe(nextDate, nextStart + 60s);
        require(later && later->repeats == 1 && bursts.totalSuppressed() == 2,
                "only new repeats remain after delivery");
    }
}

void changingMessagesHaveIndependentStreamLimits() {
    using namespace std::chrono_literals;
    using detail::MessageBursts;
    using detail::MessageStream;
    const QDate day(2026, 12, 26);
    const detail::SteadyClock::time_point start{};
    MessageBursts bursts;
    for (unsigned i = 0; i < MessageBursts::attemptsPerMinute; ++i) {
        auto token =
            bursts.observe(MessageStream::Ocr, {{QStringLiteral("key"), static_cast<int>(i)}}, day,
                           start + i * 1ms);
        require(token.has_value(), "distinct stderr lines fill the stream allowance");
        token->cancel();
    }
    require(!bursts.observe(MessageStream::Ocr, {}, day.addDays(1), start + 59s) &&
                bursts.observe(MessageStream::Updater, {}, day, start + 59s) &&
                bursts.observe(MessageStream::Ocr, {}, day, start + 60s),
            "refunds and clock jumps cannot refill a stream, and streams are independent");

    QTemporaryDir root(QDir(QDir::tempPath()).canonicalPath() +
                       QStringLiteral("/snow-diag-XXXXXX"));
    auto options = optionsFor(root.path());
    options.installMessageHandler = true;
    options.mirrorToConsole = true;
    snow_shot::test::WarningCounter console(QStringLiteral("noisy Qt source"));
    DiagnosticsService service;
    require(service.initialize(options), "start a high-cardinality message session");
    for (int i = 0; i < 650; ++i) {
        service.record(QtCriticalMsg, QStringLiteral("snow_shot.ffmpeg"),
                       QStringLiteral("ffmpeg.error"), QStringLiteral("timestamp %1").arg(i % 65));
        qWarning("noisy Qt source %d", i);
    }
    service.record(QtCriticalMsg, QStringLiteral("snow_shot.ocr"), QStringLiteral("ocr.stderr"),
                   QStringLiteral("independent child"));
    service.record(QtCriticalMsg, QStringLiteral("test"), QStringLiteral("recording.failed"));
    qCritical("independent Qt critical");
    using Console = DiagnosticsService::ConsoleAction;
    for (int i = 0; i < 4; ++i) {
        const auto action = service.record(QtDebugMsg, QStringLiteral("snow_shot.ffmpeg"),
                                           QStringLiteral("ffmpeg.console"),
                                           QStringLiteral("codec progress token=%1").arg(i));
        require(action == (i < 2 ? Console::Forward : Console::Suppress),
                "native console messages receive an independent forwarding decision");
    }
    service.shutdown();
    const auto log = read(service.status().currentFile);
    require(log.count("ffmpeg.error") == MessageBursts::attemptsPerMinute &&
                log.count("noisy Qt source") == MessageBursts::attemptsPerMinute &&
                console.count() == static_cast<int>(MessageBursts::attemptsPerMinute),
            "cyclic and changing errors are bounded on disk and at the previous Qt handler");
    require(log.contains("independent child") && log.contains("recording.failed") &&
                log.contains("independent Qt critical") && !log.contains("codec progress") &&
                log.contains("\"suppressed_by_rate_limit_total\":1044") &&
                service.status().droppedRecords == 0,
            "stream suppression is counted separately and leaves structured records alone");
}

void persistentWriteFailuresHaveABoundedCost() {
    QTemporaryDir root(QDir(QDir::tempPath()).canonicalPath() +
                       QStringLiteral("/snow-diag-XXXXXX"));
    auto options = optionsFor(root.path());
    std::atomic<int> attempts{0};
    options.appendFile = [&](const QString& path, const QByteArray& bytes) {
        if (bytes.contains("failing sink")) {
            ++attempts;
            return false;
        }
        QFile file(path);
        return file.open(QIODevice::Append) && file.write(bytes) == bytes.size();
    };
    DiagnosticsService service;
    require(service.initialize(options) && service.flush(), "start a failing sink fixture");
    for (int i = 0; i < 40; ++i) {
        service.record(QtCriticalMsg, QStringLiteral("test"), QStringLiteral("ffmpeg.error"),
                       QStringLiteral("failing sink"));
        static_cast<void>(service.flush());
    }
    service.shutdown();
    require(attempts == detail::MessageBursts::attemptsPerMessage &&
                service.status().droppedRecords == static_cast<quint64>(attempts.load()),
            "a permanent write failure cannot retry at the rate of incoming messages");
    const auto shutdown =
        QJsonDocument::fromJson(read(service.status().currentFile).trimmed().split('\n').last())
            .object();
    require(shutdown.value(QStringLiteral("event")) == QStringLiteral("session.clean_shutdown") &&
                shutdown.value(QStringLiteral("unreported_drops")).toInt() == attempts.load(),
            "shutdown preserves pending losses when the failed sink never re-arms reporting");
}

void failedWritesRefundMessageSlots() {
    QTemporaryDir root(QDir(QDir::tempPath()).canonicalPath() +
                       QStringLiteral("/snow-diag-XXXXXX"));
    auto options = optionsFor(root.path());
    std::atomic<int> attempts{0};
    options.appendFile = [&](const QString& path, const QByteArray& bytes) {
        if (bytes.contains("codec failure") && ++attempts <= 2)
            return false;
        QFile file(path);
        return file.open(QIODevice::Append) && file.write(bytes) == bytes.size();
    };
    DiagnosticsService service;
    require(service.initialize(options) && service.flush(), "start a failing stream writer");
    for (int i = 0; i < 5; ++i) {
        service.record(QtCriticalMsg, QStringLiteral("test"), QStringLiteral("ffmpeg.error"),
                       QStringLiteral("codec failure"));
        require(!service.flush(), "the service retains the original append failure");
    }
    require(attempts == 4 && read(service.status().currentFile).count("codec failure") == 2,
            "unwritten errors do not prevent the first successful observations from reaching disk");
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
        backlogDrainsIntoItsOriginalSegment();
        rolloverWhileMaintenanceLocked();
        failedRolloverReportsUnavailableUntilRecovery();
        retentionAndRollover();
        budgetWhileMaintenanceLocked(true);
        budgetWhileMaintenanceLocked(false);
        impossibleRecordPreservesHistory(true);
        impossibleRecordPreservesHistory(false);
        initialInventoryWhileLocked(true);
        initialInventoryWhileLocked(false);
#ifdef Q_OS_WIN
        hiddenLogsRemainInBudget();
#endif
        fallbackPrivacyAndFailures();
        boundedQueueAndRecord();
        liveSessionsAndDeletionFailures();
        simultaneousSessionsAndPersistentSnapshot();
        closedSegmentsAndEmergencyRollover();
        reentrantClockAndFiltering();
        writerFeedbackStopsAtOneGeneration();
        shutdownFollowsTheLastDropSummary();
        blockedDropReportSurvivesRecovery();
        dropsDuringReport(false);
        dropsDuringReport(true);
        retentionCannotEvictItsWayIntoAnotherSummary();
        maintenanceClockDistinguishesSlowWorkFromSuspension();
        segmentCollisionPreservesCollectorError();
        fullSegmentDoesNotRepeatMaintenance();
        collectorLossIsRecorded();
        oversizedDumpAndJunctionExclusion();
        repeatedMessagesStayBounded();
        lateCancellationReturnsRepeatsAcrossWindows();
        changingMessagesHaveIndependentStreamLimits();
        persistentWriteFailuresHaveABoundedCost();
        failedWritesRefundMessageSlots();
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
