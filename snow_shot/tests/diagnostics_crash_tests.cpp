#include "snow_shot/diagnostics/diagnostics.h"
#include "diagnosticsbridge.h"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QDir>
#include <QDirIterator>
#include <QJsonDocument>
#include <QJsonArray>
#include <QFile>
#include <QProcess>
#include <QProcessEnvironment>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QThread>
#include <QUuid>
#include <QtEndian>

#include <array>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#ifdef Q_OS_WIN
#include <Windows.h>
#include <malloc.h>
extern "C" int __cdecl _purecall();
#else
#include <sys/mman.h>
#include <fcntl.h>
#include <unistd.h>
#endif

using namespace snow_shot::diagnostics;
extern "C" void snow_test_rust_panic(void (*callback)(const unsigned char*, size_t));
extern "C" void snow_test_ocr_initialize();
extern "C" void snow_test_ocr_panic();
namespace {
void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}
#ifdef Q_OS_WIN
#define SNOW_NOINLINE __declspec(noinline)
#else
#define SNOW_NOINLINE __attribute__((noinline))
#endif
SNOW_NOINLINE void exhaustStack(unsigned depth) {
    volatile char page[4096]{};
    page[depth % sizeof(page)] = static_cast<char>(depth);
    void (*volatile recurse)(unsigned) = exhaustStack;
    recurse(depth + 1);
    page[0] = page[depth % sizeof(page)];
}
void* inaccessiblePage() {
#ifdef Q_OS_WIN
    return VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_NOACCESS);
#else
    void* page = mmap(nullptr, 4096, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    require(page != MAP_FAILED, "allocate inaccessible page");
    return page;
#endif
}
QByteArray fatalEvent(const QString& kind) {
    if (kind == QStringLiteral("fatal") || kind == QStringLiteral("early-fatal"))
        return QByteArrayLiteral("qt.fatal");
    if (kind == QStringLiteral("terminate") || kind == QStringLiteral("ocr-terminate") ||
        kind == QStringLiteral("ocr-full-stderr"))
        return QByteArrayLiteral("cpp.terminate");
    if (kind == QStringLiteral("panic") || kind == QStringLiteral("ocr-panic"))
        return QByteArrayLiteral("runtime.panic");
#ifdef Q_OS_WIN
    if (kind == QStringLiteral("abort") || kind == QStringLiteral("ocr-abort"))
        return QByteArrayLiteral("runtime.abort");
    if (kind == QStringLiteral("invalid-parameter") ||
        kind == QStringLiteral("ocr-invalid-parameter"))
        return QByteArrayLiteral("crt.invalid_parameter");
    if (kind == QStringLiteral("purecall"))
        return QByteArrayLiteral("crt.pure_virtual_call");
    if (kind == QStringLiteral("unhandled-access"))
        return QByteArrayLiteral("windows.exception.c0000005");
#else
    if (kind == QStringLiteral("unhandled-access"))
        return QByteArrayLiteral("posix.signal.SIGBUS");
#endif
    return {};
}

QByteArray emergencyRecords(const QString& path) {
    QByteArray result;
    QDirIterator files(path, {QStringLiteral("emergency-*.log")}, QDir::Files,
                       QDirIterator::Subdirectories);
    while (files.hasNext()) {
        QFile file(files.next());
        require(file.open(QIODevice::ReadOnly), "emergency log readable");
        result += file.readAll();
    }
    return result;
}

// Replace stderr after registration. Keep the read end open and undrained until the child dies.
void fillStderrPipe() {
#ifdef Q_OS_WIN
    const QString name = QStringLiteral("\\\\.\\pipe\\snow-shot-full-stderr-") +
                         QString::number(QCoreApplication::applicationPid());
    const auto* path = reinterpret_cast<LPCWSTR>(name.utf16());
    const HANDLE reader = CreateNamedPipeW(path, PIPE_ACCESS_INBOUND, PIPE_TYPE_BYTE | PIPE_WAIT, 1,
                                           0, 4096, 0, nullptr);
    require(reader != INVALID_HANDLE_VALUE, "create backpressure pipe");
    const HANDLE writer =
        CreateFileW(path, GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    require(writer != INVALID_HANDLE_VALUE &&
                (ConnectNamedPipe(reader, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED),
            "connect the overlapped stderr writer");
    DWORD mode = PIPE_NOWAIT;
    require(SetNamedPipeHandleState(writer, &mode, nullptr, nullptr), "set nonblocking writer");
    static std::array<char, 512> bytes{};
    static OVERLAPPED operation{};
    operation.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    require(operation.hEvent != nullptr, "create the overlapped writer event");
    DWORD written;
    do {
        require(WriteFile(writer, bytes.data(), static_cast<DWORD>(bytes.size()), nullptr,
                          &operation) ||
                    GetLastError() == ERROR_IO_PENDING,
                "fill the stderr pipe");
        require(GetOverlappedResultEx(writer, &operation, &written, 1000, FALSE),
                "complete the pipe fill without a reader");
    } while (written != 0);
    CloseHandle(operation.hEvent);
    mode = PIPE_WAIT;
    require(SetNamedPipeHandleState(writer, &mode, nullptr, nullptr) &&
                SetStdHandle(STD_ERROR_HANDLE, writer),
            "install the full blocking stderr pipe");
#else
    std::array<char, 512> bytes{};
    int pipeFds[2];
    require(pipe(pipeFds) == 0, "create backpressure pipe");
    const int writer = pipeFds[1];
    const int flags = fcntl(writer, F_GETFL);
    require(flags >= 0 && fcntl(writer, F_SETFL, flags | O_NONBLOCK) == 0,
            "set nonblocking writer");
    while (write(writer, bytes.data(), bytes.size()) > 0) {
    }
    while (write(writer, bytes.data(), 1) > 0) {
    }
    require(errno == EAGAIN && fcntl(writer, F_SETFL, flags) == 0 &&
                dup2(writer, STDERR_FILENO) >= 0,
            "install the full blocking stderr pipe");
#endif
}

int fixture(const QStringList& arguments, bool captureEnabled = true) {
    const QString kind = arguments.at(3);
#ifdef Q_OS_WIN
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
#else
    if (kind == u"ignored-signal")
        std::signal(SIGTERM, SIG_IGN);
#endif
    DiagnosticsOptions options;
    options.directories = {arguments.at(2)};
    options.handlerPath = captureEnabled
                              ? QStringLiteral(SNOW_TEST_CRASHPAD_HANDLER)
                              : QDir(arguments.at(2)).filePath(QStringLiteral("missing-handler"));
    options.mirrorToConsole = false;
    snow_shot::diagnostics::DiagnosticsStartup startup(options);
    if (kind == u"early-fatal") {
        constexpr char breadcrumb[] = "crash.breadcrumb startup";
        snow_diag_breadcrumb(breadcrumb, sizeof(breadcrumb) - 1);
        QMessageLogger("private/source/startup_fixture.cpp", 42, "test")
            .fatal("private fatal message");
    }
    DiagnosticsService service;
    require(service.startPrepared(std::move(startup)), "fixture logger starts");
    require(service.status().crashCaptureAvailable == captureEnabled, "fixture collector status");
    if (captureEnabled) {
        const QByteArray database = service.crashCaptureDirectory().toUtf8();
        const QByteArray otherDatabase =
            QDir(arguments.at(2)).filePath(QStringLiteral("other")).toUtf8();
        require(snow_diag_start(SNOW_TEST_CRASHPAD_HANDLER, otherDatabase.constData(), "rejected",
                                "test", "test") == 0 &&
                    QByteArray(snow_diag_database()) == database,
                "native registration refuses to rebind an active crash database");
    }
    service.record(QtWarningMsg, QStringLiteral("test"), QStringLiteral("crash.breadcrumb"));
    require(service.flush(), "pre-crash flush");
#ifdef Q_OS_WIN
    if (kind == u"force-no-dump")
        TerminateProcess(GetCurrentProcess(), 0xe1234567);
    if (kind == u"clean-quit")
        return 0;
#endif
#ifdef Q_OS_MACOS
    if (kind == u"wait-for-signal") {
        std::fputs("ready\n", stdout);
        std::fflush(stdout);
        return QCoreApplication::exec();
    }
    if (kind == u"ignored-signal")
        return std::raise(SIGTERM);
#endif
    if (kind == QStringLiteral("fatal"))
        QMessageLogger("private/source/fatal_fixture.cpp", 42, "test")
            .fatal("private fatal message");
    if (kind == QStringLiteral("abort"))
        std::abort();
    if (kind == QStringLiteral("terminate"))
        std::terminate();
#ifdef Q_OS_WIN
    if (kind == QStringLiteral("invalid-parameter"))
        _invalid_parameter_noinfo_noreturn();
    if (kind == QStringLiteral("purecall"))
        _purecall();
#endif
    if (kind == QStringLiteral("panic")) {
        snow_test_rust_panic(snow_diag_panic);
    }
    if (kind.startsWith(QStringLiteral("ocr-"))) {
        QProcess child;
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert(QStringLiteral("SNOW_SHOT_CRASHPAD_PIPE"), service.crashPipeName());
        environment.insert(QStringLiteral("SNOW_SHOT_DIAGNOSTICS_SESSION"),
                           service.status().sessionId);
        child.setProcessEnvironment(environment);
        child.start(QCoreApplication::applicationFilePath(),
                    {QStringLiteral("--ocr-fixture"), kind});
        require(child.waitForFinished(20000), "OCR child finishes");
        require(child.readAllStandardOutput() == QByteArrayLiteral("IPC"),
                "child diagnostics preserve stdout IPC");
        require(child.exitCode() != 0, "OCR crash terminates child");
        const auto event = fatalEvent(kind);
        if (!event.isEmpty()) {
            const QByteArray errors = child.readAllStandardError();
            require((kind == u"ocr-full-stderr" ||
                     errors.contains("snow.diagnostics: fatal " + event)) &&
                        !errors.contains("private panic payload"),
                    "child reports a redacted fatal event on stderr");
        }
        return 4;
    }
    if (kind == QStringLiteral("stack"))
        exhaustStack(0);
    if (kind == QStringLiteral("access") || kind == QStringLiteral("unhandled-access")) {
        void* allocation = inaccessiblePage();
        *static_cast<volatile char*>(allocation) = 1;
    }
    return 3;
}
#ifdef Q_OS_WIN
void verifyExitWithoutDump(const QString& kind, bool capture) {
    QTemporaryDir directory(QDir(QDir::tempPath()).canonicalPath() +
                            QStringLiteral("/snow-exit-XXXXXX"));
    QProcess process;
    process.start(QCoreApplication::applicationFilePath(),
                  {capture ? QStringLiteral("--fixture") : QStringLiteral("--no-collector-fixture"),
                   directory.path(), kind});
    require(process.waitForStarted(), "exit fixture started");
    const auto pid = process.processId();
    require(process.waitForFinished(15000), "exit fixture terminated");
    if (capture) {
        const QDir database(directory.filePath(QStringLiteral("crashes")));
        QDeadlineTimer deadline(5000);
        while (database.entryList({QStringLiteral("exit-*.record")}, QDir::Files).isEmpty() &&
               !deadline.hasExpired())
            QThread::msleep(10);
    }
    DiagnosticsOptions options;
    options.directories = {directory.path()};
    options.installMessageHandler = false;
    options.enableCrashCapture = false;
    DiagnosticsService reader;
    require(reader.initialize(options), "read previous exit");
    const auto day = reader.exportDay(QDate::currentDate()).get();
    QFile file(day.path);
    require(day.success && file.open(QIODevice::ReadOnly), "exit snapshot can be read");
    const auto bytes = file.readAll();
    for (const auto& line : bytes.split('\n')) {
        const auto row = QJsonDocument::fromJson(line).object();
        const auto fields = row.value(QStringLiteral("fields")).toObject();
        if (row.value(QStringLiteral("event")).toString() != u"session.summary" ||
            fields.value(QStringLiteral("process_id")).toInteger() != pid)
            continue;
        require(fields.value(QStringLiteral("application_dump_status")).toString() ==
                        u"unavailable" &&
                    fields.value(QStringLiteral("exception_status")).toString() == u"unavailable",
                "no dump or exception is invented");
        const bool clean = kind == u"clean-quit";
        require(fields.value(QStringLiteral("outcome")).toString() ==
                    (clean ? u"expected" : u"unexpected"),
                "exit classification follows completion");
        require(capture ? fields.value(QStringLiteral("exit_code")).toInteger(-1) ==
                                  (clean ? 0 : 0xe1234567LL) &&
                              fields.value(QStringLiteral("exit_code_hex")).toString() ==
                                  (clean ? u"0x00000000" : u"0xe1234567")
                        : fields.value(QStringLiteral("exit_code_status")).toString() ==
                                  u"unavailable" &&
                              !fields.contains(QStringLiteral("exit_code")),
                "native code includes all 32 bits only when observed");
        return;
    }
    require(false, "missing summary for fixture process");
}
#endif
void verifyEmergencyLogging() {
    QTemporaryDir directory(QDir(QDir::tempPath()).canonicalPath() +
                            QStringLiteral("/snow-diag-XXXXXX"));
    const QString first = directory.filePath(QStringLiteral("first.log"));
    const QString second = directory.filePath(QStringLiteral("second.log"));
    snow_diag_prepare("emergency-test", "1.0", "test");
    snow_diag_open_emergency(first.toUtf8().constData());
    const QByteArray large(16384, 'x');
    for (int i = 0; i < 10; ++i)
        snow_diag_emergency(large.constData(), static_cast<size_t>(large.size()));
    require(QFileInfo(first).size() == 64 * 1024, "ordinary emergency writes are bounded");
    snow_diag_fatal("test.fatal");
    require(QFileInfo(first).size() > 64 * 1024, "fatal evidence survives the emergency limit");
    snow_diag_open_emergency(second.toUtf8().constData());
    snow_diag_fatal("test.rotated");
    snow_diag_shutdown();
    QFile file(second);
    require(file.open(QIODevice::ReadOnly), "rotated emergency file opens");
    const auto object = QJsonDocument::fromJson(file.readAll()).object();
    require(object.value(QStringLiteral("event")) == QStringLiteral("test.rotated") &&
                object.value(QStringLiteral("session")) == QStringLiteral("emergency-test"),
            "fatal emergency record retains event and session as valid JSON");
    const auto size = file.size();
    snow_diag_fatal("test.closed");
    require(file.size() == size, "shutdown retires emergency handle");
#ifdef Q_OS_MACOS
    const QString link = directory.filePath(QStringLiteral("link.log"));
    require(QFile::link(second, link), "create emergency symlink fixture");
    snow_diag_open_emergency(link.toUtf8().constData());
    snow_diag_fatal("test.symlink");
    require(file.size() == size, "emergency writer refuses symlinks");
    snow_diag_shutdown();
#endif
    DiagnosticsOptions options;
    options.directories = {directory.path()};
    options.handlerPath = directory.filePath(QStringLiteral("missing-handler"));
    options.mirrorToConsole = false;
    DiagnosticsService service;
    require(service.initialize(options), "missing collector does not disable ordinary logging");
    require(!service.status().crashCaptureAvailable, "missing collector is reported accurately");
    service.record(QtWarningMsg, QStringLiteral("test"), QStringLiteral("collector.unavailable"));
    require(service.flush(), "logging remains usable without collector");
}

int failedStartupFixture(const QString& directory) {
    const QByteArray missing = QDir(directory).filePath(QStringLiteral("missing-handler")).toUtf8();
    const QByteArray database = QDir(directory).filePath(QStringLiteral("crashes")).toUtf8();
    require(snow_diag_start(missing.constData(), database.constData(), "first", "test", "test") ==
                0,
            "missing native handler fails startup");
    require(snow_diag_start(SNOW_TEST_CRASHPAD_HANDLER, database.constData(), "second", "test",
                            "test") == 0,
            "failed native registration cannot initialize process resources again");
    require(QByteArray(snow_diag_database()).isEmpty() && QByteArray(snow_diag_pipe()).isEmpty(),
            "failed native registration never publishes a database or endpoint");
    return 0;
}

void verifyFailedStartup() {
    QTemporaryDir directory;
    require(directory.isValid(), "failed-start fixture directory");
    QProcess process;
    process.start(QCoreApplication::applicationFilePath(),
                  {QStringLiteral("--failed-start-fixture"), directory.path()});
    require(process.waitForStarted(5000) && process.waitForFinished(15000) &&
                process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0,
            "failed native startup remains safe on subsequent initialization");
}

#ifdef SNOW_TEST_UPDATER_EXECUTABLE
int updaterFixture(const QString& directory, const QString& executable, bool expectPanicDump) {
    DiagnosticsOptions options;
    options.directories = {directory};
    options.handlerPath = QStringLiteral(SNOW_TEST_CRASHPAD_HANDLER);
    options.mirrorToConsole = false;
    DiagnosticsService service;
    require(service.initialize(options) && service.status().crashCaptureAvailable,
            "updater fixture starts its parent collector");
    QProcess child;
    child.setProcessEnvironment(service.childProcessEnvironment());
    child.start(executable,
                {QStringLiteral("--transaction-state"), QStringLiteral("--target"), directory});
    require(child.waitForFinished(15000) && child.exitCode() == 0 &&
                child.readAllStandardOutput().trimmed() == "clean" &&
                child.readAllStandardError().contains("snow.diagnostics: crash capture registered"),
            "the installed updater attaches and preserves the transaction reply");

    // Rust's Unicode argument iterator encounters this invalid Windows UTF-16 argument after
    // native registration. Exercise the production panic path without adding a crash switch.
    child.start(executable, {QStringLiteral("--transaction-state"), QStringLiteral("--target"),
                             QString(1, QChar(0xD800))});
    require(child.waitForStarted(5000), "start real updater panic fixture");
    const auto pid = child.processId();
    require(child.waitForFinished(15000) && child.exitCode() != 0 &&
                child.readAllStandardOutput().isEmpty(),
            "the real updater exits on a panic without writing protocol data");
    const auto error = child.readAllStandardError();
    const bool redactedPanic = error.contains("snow.diagnostics: crash capture registered") &&
                               !error.contains("OsString") &&
                               (expectPanicDump || error.contains("updater.runtime_panic"));
    auto collector = makeCrashCollector();
    QString collectorError;
    require(collector->initialize(service.crashCaptureDirectory(), {}, {}, &collectorError),
            "open the database shared with the updater");
    const auto reports = collector->reports();
    if (!redactedPanic || (expectPanicDump && reports.size() != 1)) {
        std::fprintf(stderr, "Updater panic exit 0x%08x, %lld reports:\n%s\n",
                     static_cast<unsigned>(child.exitCode()),
                     static_cast<long long>(reports.size()), error.constData());
    }
    require(redactedPanic, "the real updater keeps only redacted panic context");
    if (expectPanicDump) {
        require(reports.size() == 1 &&
                    reports.front().context.value(QStringLiteral("process_id")).toInteger() == pid,
                "the production updater produces one dump in the parent database");
        const auto context = reports.front().context;
        require(context.value(QStringLiteral("process_role")) == QStringLiteral("updater") &&
                    context.value(QStringLiteral("crash_session")) == service.status().sessionId &&
                    context.value(QStringLiteral("stage")) == QStringLiteral("transaction_state"),
                "the updater summary identifies its role, phase and parent session");
        QFile dump(reports.front().path);
        require(dump.open(QIODevice::ReadOnly), "read the updater panic dump");
        const auto dumpBytes = dump.readAll();
        // Native stderr writes are best effort in the abort path. The dump retains the location.
        require(dumpBytes.contains("transaction_state") && dumpBytes.contains("rust.panic "),
                "the updater dump identifies the active phase and panic location");
    } else {
        require(reports.isEmpty(), "an unwinding updater keeps its normal panic exit behavior");
    }
    return 0;
}

void verifyUpdaterAttachment() {
    QTemporaryDir directory;
    QProcess process;
    process.start(QCoreApplication::applicationFilePath(),
                  {QStringLiteral("--updater-fixture"), directory.path()});
    require(process.waitForFinished(40000), "real updater diagnostics fixture finishes");
    if (process.exitCode() != 0)
        std::fputs(process.readAllStandardError().constData(), stderr);
    require(process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0,
            "real updater diagnostics fixture passes");
}

void verifyUpdaterWithStalledCollector(const QString& executable) {
    QTemporaryDir directory;
    require(directory.isValid(), "create installation fixture");
    {
        QFile record(directory.filePath(QStringLiteral("snow-shot-installation.json")));
#ifdef Q_PROCESSOR_ARM_64
        constexpr auto platform = "windows-arm64";
#else
        constexpr auto platform = "windows-x64";
#endif
        const auto metadata =
            QByteArrayLiteral(R"({"schema":1,"version":"1.0.0","variant":"online","platform":")") +
            platform + R"(","files":[{"path":"bin/snow_shot.exe","size":1,"sha256":")" +
            QByteArray(64, '0') + R"("}]})";
        require(record.open(QIODevice::WriteOnly) && record.write(metadata) == metadata.size(),
                "write installation fixture");
    }

    const QString session = QUuid::createUuid().toString(QUuid::Id128);
    const QString pipeName = QStringLiteral("\\\\.\\pipe\\snow-shot-stalled-collector-") + session;
    const HANDLE pipe =
        CreateNamedPipeW(reinterpret_cast<LPCWSTR>(pipeName.utf16()), PIPE_ACCESS_DUPLEX,
                         PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE, 1, 512, 512, 0, nullptr);
    require(pipe != INVALID_HANDLE_VALUE, "create the stalled collector pipe");
    const auto closePipe = qScopeGuard([pipe] { CloseHandle(pipe); });

    QProcess child;
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("SNOW_SHOT_DIAGNOSTICS_SESSION"), session);
    environment.insert(QStringLiteral("SNOW_SHOT_CRASHPAD_PIPE"), pipeName);
    child.setProcessEnvironment(environment);
    const auto loopback = QStringLiteral("http://127.0.0.1");
    child.start(executable,
                {QStringLiteral("--service"), QStringLiteral("--target"), directory.path(),
                 QStringLiteral("--cache"), directory.filePath(QStringLiteral("cache")),
                 QStringLiteral("--github-api-url"), loopback, QStringLiteral("--gitee-api-url"),
                 loopback, QStringLiteral("--allow-local-http"), QStringLiteral("--parent"),
                 QString::number(QCoreApplication::applicationPid())});
    require(child.waitForStarted(5000), "start updater with stalled collector");
    QDeadlineTimer deadline(5000);
    while (!child.canReadLine() && !deadline.hasExpired()) {
        if (!child.waitForReadyRead(static_cast<int>(deadline.remainingTime())))
            break;
    }
    const auto hello = QJsonDocument::fromJson(child.readLine()).object();
    require(hello.value(QStringLiteral("type")) == QStringLiteral("hello"),
            "updater sends its handshake without a collector reply");
    DWORD bytesWaiting = 0;
    require(PeekNamedPipe(pipe, nullptr, 0, nullptr, &bytesWaiting, nullptr) && bytesWaiting > 0,
            "a Crashpad registration request is still waiting for a reply");

    child.closeWriteChannel();
    require(child.waitForFinished(5000) && child.exitStatus() == QProcess::NormalExit &&
                child.exitCode() == 0 &&
                child.readAllStandardError().contains("crash capture registration timed out"),
            "updater can exit while registration is still stalled");
}
#endif

void verifyFallbackFatal(const QString& kind, bool child) {
    QTemporaryDir directory(QDir(QDir::tempPath()).canonicalPath() +
                            QStringLiteral("/snow-diag-XXXXXX"));
    QProcess process;
    if (child) {
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert(QStringLiteral("SNOW_SHOT_CRASHPAD_PIPE"), QString());
        environment.insert(QStringLiteral("SNOW_SHOT_DIAGNOSTICS_SESSION"),
                           QStringLiteral("fallback-ocr-test"));
        process.setProcessEnvironment(environment);
        process.start(QCoreApplication::applicationFilePath(),
                      {QStringLiteral("--ocr-fixture"), kind});
    } else {
        process.start(QCoreApplication::applicationFilePath(),
                      {QStringLiteral("--no-collector-fixture"), directory.path(), kind});
    }
    require(process.waitForStarted(5000) && process.waitForFinished(15000) &&
                (process.exitCode() != 0 || process.exitStatus() == QProcess::CrashExit),
            "runtime failure terminates when no collector is available");
    const QByteArray records =
        child ? process.readAllStandardError() : emergencyRecords(directory.path());
    auto event = fatalEvent(kind);
#ifdef Q_OS_MACOS
    if (kind == u"abort") {
        event = QByteArrayLiteral("posix.signal.SIGABRT");
        require(process.exitStatus() == QProcess::CrashExit && process.exitCode() == SIGABRT,
                "abort retains its native exit status with fallback enabled");
    } else if (kind == u"unhandled-access") {
        const int signal = process.exitCode();
        require(process.exitStatus() == QProcess::CrashExit &&
                    (signal == SIGBUS || signal == SIGSEGV),
                "the access fault keeps its native signal with fallback enabled");
        if (signal == SIGSEGV)
            event = QByteArrayLiteral("posix.signal.SIGSEGV");
    } else if (!child) {
        require(records.count("\"level\":\"FATAL\"") == 1,
                "explicit fatal callbacks and the abort signal leave one record");
    }
#endif
    require(!event.isEmpty() && records.contains(event) &&
                !records.contains("private panic payload"),
            "fallback preserves a redacted fatal event");
    if (child) {
        require(records.contains("crash capture registration failed") &&
                    records.contains("snow.diagnostics: fatal " + event) &&
                    process.readAllStandardOutput() == QByteArrayLiteral("IPC"),
                "child fallback reports stderr diagnostics and preserves stdout IPC");
    }
}

#ifdef Q_OS_MACOS
void verifyExternalTermination() {
    QTemporaryDir directory(QDir(QDir::tempPath()).canonicalPath() +
                            QStringLiteral("/snow-diag-XXXXXX"));
    QProcess process;
    process.start(
        QCoreApplication::applicationFilePath(),
        {QStringLiteral("--fixture"), directory.path(), QStringLiteral("wait-for-signal")});
    require(process.waitForStarted(5000) && process.waitForReadyRead(5000) &&
                process.readAllStandardOutput().trimmed() == "ready",
            "fixture is ready to receive a termination signal with Crashpad running");
    const qint64 pid = process.processId();
    process.terminate();
    require(process.waitForFinished(15000) && process.exitStatus() == QProcess::CrashExit &&
                process.exitCode() == SIGTERM,
            "logging preserves the operating system's termination behavior");

    DiagnosticsService recovery;
    DiagnosticsOptions options;
    options.directories = {directory.path()};
    options.enableCrashCapture = false;
    options.installMessageHandler = false;
    require(recovery.initialize(options) && recovery.flush(), "recover the terminated session");
    QFile log(recovery.status().currentFile);
    require(log.open(QIODevice::ReadOnly), "read the recovered termination reason");
    const QByteArray records = log.readAll();
    require(records.contains("\"last_fatal_event\":\"posix.signal.SIGTERM\"") &&
                records.contains("\"last_fatal_time\":") &&
                records.contains("\"previous_pid\":" + QByteArray::number(pid)),
            "recovery correlates the termination signal and time with the ended session");

    process.start(QCoreApplication::applicationFilePath(),
                  {QStringLiteral("--no-collector-fixture"), directory.path(),
                   QStringLiteral("ignored-signal")});
    require(process.waitForStarted(5000) && process.waitForFinished(15000) &&
                process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0,
            "a previously ignored signal stays ignored");
}
#endif

void verifyCrash(const QString& kind) {
    std::fprintf(stderr, "Testing crash fixture: %s\n", qPrintable(kind));
    QTemporaryDir directory(QDir(QDir::tempPath()).canonicalPath() +
                            QStringLiteral("/snow-diag-XXXXXX"));
    QProcess process;
    process.start(QCoreApplication::applicationFilePath(),
                  {QStringLiteral("--fixture"), directory.path(), kind});
    require(process.waitForStarted(5000), "fixture starts");
    const qint64 pid = process.processId();
    if (!process.waitForFinished(25000)) {
        process.kill();
        process.waitForFinished(5000);
        throw std::runtime_error("crash fixture timed out");
    }
    require(process.exitCode() != 0 || process.exitStatus() == QProcess::CrashExit,
            "fixture terminates abnormally");
    auto collector = makeCrashCollector();
    QString error;
    require(collector->initialize(QDir(directory.path()).filePath(QStringLiteral("crashes")), {},
                                  {}, &error),
            "open crash database");
    auto reports = collector->reports();
    // macOS writes the report after the kernel delivers EXC_CRASH at process exit.
    for (int attempt = 0; reports.isEmpty() && attempt < 100; ++attempt) {
        QThread::msleep(50);
        reports = collector->reports();
    }
    if (reports.isEmpty()) {
        std::fprintf(stderr, "fixture %s: %s\n", qPrintable(kind),
                     process.readAllStandardError().constData());
    }
    require(reports.size() == 1, "exactly one dump per crash");
    QFile dump(reports.front().path);
    require(dump.open(QIODevice::ReadOnly), "dump readable");
    const QByteArray data = dump.readAll();
    dump.close();
    require(data.startsWith("MDMP") && data.size() > 32, "valid minidump header");
    const auto* bytes = reinterpret_cast<const uchar*>(data.constData());
    const quint32 count = qFromLittleEndian<quint32>(bytes + 8);
    const quint32 offset = qFromLittleEndian<quint32>(bytes + 12);
    bool exception = false;
    quint32 crashpadInfo = 0;
    for (quint32 i = 0; i < count; ++i) {
        const quint64 position = static_cast<quint64>(offset) + i * 12ULL;
        require(position + 12 <= static_cast<quint64>(data.size()), "valid stream directory");
        const auto streamType = qFromLittleEndian<quint32>(bytes + position);
        if (streamType == 6)
            exception = true;
        if (streamType == 0x43500001)
            crashpadInfo = qFromLittleEndian<quint32>(bytes + position + 8);
    }
    require(exception, "dump contains an exception stream");
    require(reports.front().context.contains(QStringLiteral("exception_code")),
            "readable crash exception summary");
    const auto crashPid = reports.front().context.value(QStringLiteral("process_id")).toInteger();
    require(kind.startsWith(u"ocr-") ? crashPid > 0 && crashPid != pid : crashPid == pid,
            "dump summary identifies the crashed process");
    const auto role =
        kind.startsWith(u"ocr-") ? QStringLiteral("ocr") : QStringLiteral("application");
    const auto crashedSession = reports.front().context.value(QStringLiteral("crash_session"));
    require(reports.front().context.value(QStringLiteral("process_role")) == role &&
                crashedSession.toString().size() == 32 &&
                data.contains(crashedSession.toString().toLatin1()),
            "dump summary correlates the process role and the original logging session");
    require(data.contains("Snow Shot") && data.contains("crash.breadcrumb"),
            "build identity and recent event survive");
    const QByteArray event = fatalEvent(kind);
    if (!event.isEmpty() && event != QByteArrayLiteral("runtime.panic"))
        require(data.contains(event), "dump identifies the fatal runtime callback");
    if (kind == u"fatal" || kind == u"early-fatal") {
        const QByteArray location =
            kind == u"fatal" ? "fatal_fixture.cpp:42" : "startup_fixture.cpp:42";
        require(data.contains("qt.fatal " + location),
                "dump contains only the fatal call-site basename");
    }
    QByteArray emergencyEvent = event;
#ifdef Q_OS_WIN
    if (kind == u"access")
        emergencyEvent = QByteArrayLiteral("windows.exception.c0000005");
#endif
    if (!emergencyEvent.isEmpty() && !kind.startsWith(u"ocr-")) {
        const QByteArray emergency = emergencyRecords(directory.path());
        require(emergency.contains(emergencyEvent),
                "fatal evidence persisted independently of queue and collector");
        require(!emergency.contains("private panic payload"), "panic payload excluded from logs");
        if (kind == u"fatal" || kind == u"early-fatal") {
            require(emergency.count("\"level\":\"FATAL\"") == 1 &&
                        !emergency.contains("private fatal message"),
                    "Qt fatal writes one emergency record without the message");
        }
    }
    DiagnosticsOptions recoveryOptions;
    recoveryOptions.directories = {directory.path()};
    recoveryOptions.mirrorToConsole = false;
    DiagnosticsService recovery;
    require(recovery.initialize(recoveryOptions), "logger recovers after crash");
#ifdef Q_OS_WIN
    QDeadlineTimer deadline(5000);
    const auto observed =
        directory.filePath(QStringLiteral("crashes/exit-%1.record").arg(crashedSession.toString()));
    while (!QFileInfo::exists(observed) && !deadline.hasExpired())
        QThread::msleep(10);
#endif
    const auto exported = recovery.exportDay(QDate::currentDate()).get();
    require(exported.success, "crash day can be exported");
    QFile snapshot(exported.path);
    require(snapshot.open(QIODevice::ReadOnly), "crash day export readable");
    const auto exportedRecords = snapshot.readAll();
    QJsonObject summary;
#ifdef Q_OS_WIN
    QJsonObject processSummary;
#endif
    for (const auto& line : exportedRecords.split('\n')) {
        const auto record = QJsonDocument::fromJson(line).object();
        if (record.value(QStringLiteral("event")) == QStringLiteral("crash.summary"))
            summary = record.value(QStringLiteral("fields")).toObject();
#ifdef Q_OS_WIN
        const auto fields = record.value(QStringLiteral("fields")).toObject();
        if (record.value(QStringLiteral("event")).toString() == u"session.summary" &&
            fields.value(QStringLiteral("session")) == crashedSession)
            processSummary = fields;
#endif
    }
#ifdef Q_OS_WIN
    require(processSummary.value(QStringLiteral("exit_code")).toInteger(-1) ==
                static_cast<quint32>(process.exitCode()),
            "observed primary exit matches the process handle");
    require(processSummary.value(QStringLiteral("application_dump_status")).toString() ==
                (kind.startsWith(u"ocr-") ? u"unavailable" : u"available"),
            "child dump is identified separately from application exit");
#endif
    require(summary.value(QStringLiteral("process_role")) == role &&
                summary.value(QStringLiteral("crash_session")) == crashedSession,
            "the daily export keeps the process and session correlation");
    if (!emergencyEvent.isEmpty() && !kind.startsWith(u"ocr-"))
        require(exportedRecords.contains("\"last_fatal_event\":\"" + emergencyEvent + '"'),
                "next startup recovers the last emergency reason");
    recovery.shutdown();
    if (kind == u"access") {
        // Break the module-list RVA in a real dump, with the exception stream still intact.
        const quint32 invalidRva = qToLittleEndian<quint32>(0xffffffffu);
        require(crashpadInfo > 0 && dump.open(QIODevice::ReadWrite) &&
                    dump.seek(static_cast<qint64>(crashpadInfo) + 48) &&
                    dump.write(reinterpret_cast<const char*>(&invalidRva), 4) == 4,
                "corrupt the annotation directory for the parser fixture");
        dump.close();
        require(collector->reports().front().context == reports.front().context,
                "maintenance reuses the captured context for a known dump UUID");
        collector = makeCrashCollector();
        require(
            collector->initialize(directory.filePath(QStringLiteral("crashes")), {}, {}, &error),
            "open a fresh reader for the damaged dump");
        const auto corrupted = collector->reports();
        require(corrupted.size() == 1 &&
                    corrupted.front().context.contains(QStringLiteral("exception_code")) &&
                    !corrupted.front().context.contains(QStringLiteral("process_role")),
                "a broken annotation stream leaves the exception details readable");
    }
    require(collector->removeReport(reports.front().id), "database API deletes report");
    require(collector->reports().isEmpty(), "report metadata removed with dump");
}
} // namespace
int main(int argc, char** argv) {
    try {
        if (argc == 4 && QByteArray(argv[1]) == "--fixture" &&
            QByteArray(argv[3]) == "early-fatal") {
            return fixture({QString::fromLocal8Bit(argv[0]), QString::fromLocal8Bit(argv[1]),
                            QString::fromLocal8Bit(argv[2]), QString::fromLocal8Bit(argv[3])});
        }
        QCoreApplication app(argc, argv);
        if (app.arguments().value(1) == QStringLiteral("--ocr-fixture")) {
#ifdef Q_OS_WIN
            SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
#endif
            snow_test_ocr_initialize();
            const QByteArray endpoint = qgetenv("SNOW_SHOT_CRASHPAD_PIPE");
            if (!endpoint.isEmpty()) {
                require(snow_diag_attach(endpoint.constData(), "other-session", "test", "updater",
                                         "Snow Shot Mini", "launch") == 1,
                        "repeat attachment keeps the original registration and dump identity");
            }
            constexpr char breadcrumb[] = "crash.breadcrumb OCR";
            snow_diag_breadcrumb(breadcrumb, sizeof(breadcrumb) - 1);
            std::fwrite("IPC", 1, 3, stdout);
            std::fflush(stdout);
#ifdef Q_OS_WIN
            if (app.arguments().value(2) == QStringLiteral("ocr-invalid-parameter"))
                _invalid_parameter_noinfo_noreturn();
            if (app.arguments().value(2) == QStringLiteral("ocr-abort"))
                std::abort();
#endif
            if (app.arguments().value(2) == u"ocr-full-stderr") {
                fillStderrPipe();
                std::terminate();
            }
            if (app.arguments().value(2) == QStringLiteral("ocr-terminate"))
                std::terminate();
            if (app.arguments().value(2) == QStringLiteral("ocr-panic"))
                snow_test_ocr_panic();
            if (app.arguments().value(2) == QStringLiteral("ocr-stack"))
                exhaustStack(0);
            void* allocation = inaccessiblePage();
            *static_cast<volatile char*>(allocation) = 1;
            return 5;
        }
        if (app.arguments().value(1) == QStringLiteral("--fixture"))
            return fixture(app.arguments());
        if (app.arguments().value(1) == QStringLiteral("--no-collector-fixture"))
            return fixture(app.arguments(), false);
        if (app.arguments().value(1) == QStringLiteral("--failed-start-fixture"))
            return failedStartupFixture(app.arguments().at(2));
#ifdef SNOW_TEST_UPDATER_EXECUTABLE
        if (app.arguments().value(1) == QStringLiteral("--updater-fixture")) {
#ifdef SNOW_TEST_UPDATER_PANIC_DUMP
            constexpr bool production = true;
#else
            constexpr bool production = false;
#endif
            const auto executable =
                app.arguments().value(3, QStringLiteral(SNOW_TEST_UPDATER_EXECUTABLE));
            verifyUpdaterWithStalledCollector(executable);
            const bool expectDump =
                production || app.arguments().contains(QStringLiteral("--expect-dump"));
            return updaterFixture(app.arguments().at(2), executable, expectDump);
        }
        verifyUpdaterAttachment();
#endif
        verifyEmergencyLogging();
        verifyFailedStartup();
        verifyFallbackFatal(QStringLiteral("fatal"), false);
        verifyFallbackFatal(QStringLiteral("terminate"), false);
        verifyFallbackFatal(QStringLiteral("ocr-panic"), true);
        verifyFallbackFatal(QStringLiteral("abort"), false);
        verifyFallbackFatal(QStringLiteral("unhandled-access"), false);
#ifdef Q_OS_MACOS
        verifyExternalTermination();
#elif defined(Q_OS_WIN)
        verifyExitWithoutDump(QStringLiteral("force-no-dump"), true);
        verifyExitWithoutDump(QStringLiteral("force-no-dump"), false);
        verifyExitWithoutDump(QStringLiteral("clean-quit"), true);
        verifyFallbackFatal(QStringLiteral("invalid-parameter"), false);
        verifyFallbackFatal(QStringLiteral("ocr-invalid-parameter"), true);
        verifyCrash(QStringLiteral("invalid-parameter"));
        verifyCrash(QStringLiteral("purecall"));
        verifyCrash(QStringLiteral("ocr-invalid-parameter"));
        verifyCrash(QStringLiteral("ocr-abort"));
        verifyCrash(QStringLiteral("ocr-stack"));
#endif
        for (const QString& kind :
             {QStringLiteral("access"), QStringLiteral("stack"), QStringLiteral("fatal"),
              QStringLiteral("early-fatal"), QStringLiteral("abort"), QStringLiteral("terminate"),
              QStringLiteral("panic"), QStringLiteral("ocr-access"),
              QStringLiteral("ocr-terminate"), QStringLiteral("ocr-full-stderr"),
              QStringLiteral("ocr-panic")}) {
            verifyCrash(kind);
        }
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
    return 0;
}
