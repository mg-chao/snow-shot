#include "snow_shot/diagnostics/diagnostics.h"
#include "diagnosticsbridge.h"

#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QJsonDocument>
#include <QFile>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <QThread>
#include <QtEndian>

#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#ifdef Q_OS_WIN
#include <Windows.h>
#include <malloc.h>
extern "C" int __cdecl _purecall();
#else
#include <sys/mman.h>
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
    if (kind == QStringLiteral("terminate") || kind == QStringLiteral("ocr-terminate"))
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

int fixture(const QStringList& arguments, bool captureEnabled = true) {
#ifdef Q_OS_WIN
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
#endif
    DiagnosticsOptions options;
    options.directories = {arguments.at(2)};
    options.handlerPath = captureEnabled
                              ? QStringLiteral(SNOW_TEST_CRASHPAD_HANDLER)
                              : QDir(arguments.at(2)).filePath(QStringLiteral("missing-handler"));
    options.mirrorToConsole = false;
    DiagnosticsService service;
    require(service.initialize(options), "fixture logger starts");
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
    const QString kind = arguments.at(3);
    if (kind == QStringLiteral("fatal"))
        QMessageLogger("private/source/fatal_fixture.cpp", 42, "test")
            .fatal("private fatal message");
    if (kind == QStringLiteral("early-fatal"))
        QMessageLogger("private/source/startup_fixture.cpp", 42, "test")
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
            require(errors.contains("snow.diagnostics: fatal " + event) &&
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
    require(error.contains("snow.diagnostics: crash capture registered") &&
                error.contains("updater.runtime_panic") && !error.contains("OsString"),
            "the real updater keeps only redacted panic context");
    auto collector = makeCrashCollector();
    QString collectorError;
    require(collector->initialize(service.crashCaptureDirectory(), {}, {}, &collectorError),
            "open the database shared with the updater");
    const auto reports = collector->reports();
    if (expectPanicDump) {
        require(error.contains("snow.diagnostics: fatal runtime.panic") && reports.size() == 1 &&
                    reports.front().context.value(QStringLiteral("process_id")).toInteger() == pid,
                "the production updater produces one dump in the parent database");
        QFile dump(reports.front().path);
        require(dump.open(QIODevice::ReadOnly) && dump.readAll().contains("transaction_state"),
                "the updater dump identifies the active phase");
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
    const QByteArray event = fatalEvent(kind);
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
    for (quint32 i = 0; i < count; ++i) {
        const quint64 position = static_cast<quint64>(offset) + i * 12ULL;
        require(position + 12 <= static_cast<quint64>(data.size()), "valid stream directory");
        if (qFromLittleEndian<quint32>(bytes + position) == 6)
            exception = true;
    }
    require(exception, "dump contains an exception stream");
    require(reports.front().context.contains(QStringLiteral("exception_code")),
            "readable crash exception summary");
    const auto crashPid = reports.front().context.value(QStringLiteral("process_id")).toInteger();
    require(kind.startsWith(u"ocr-") ? crashPid > 0 && crashPid != pid : crashPid == pid,
            "dump summary identifies the crashed process");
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
    if (!event.isEmpty() && !kind.startsWith(u"ocr-")) {
        const QByteArray emergency = emergencyRecords(directory.path());
        require(emergency.contains(event), "fatal evidence persisted independently of queue");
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
    const auto exported = recovery.exportDay(QDate::currentDate()).get();
    require(exported.success, "crash day can be exported");
    QFile snapshot(exported.path);
    require(snapshot.open(QIODevice::ReadOnly), "crash day export readable");
    const auto exportedRecords = snapshot.readAll();
    require(exportedRecords.contains("crash.summary"), "crash summary included in daily export");
    if (!event.isEmpty() && !kind.startsWith(u"ocr-"))
        require(exportedRecords.contains("\"last_fatal_event\":\"" + event + '"'),
                "next startup recovers the last emergency reason");
    recovery.shutdown();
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
            const QByteArray session = qgetenv("SNOW_SHOT_DIAGNOSTICS_SESSION");
            if (!endpoint.isEmpty()) {
                require(snow_diag_attach(endpoint.constData(), session.constData(), "test") == 1,
                        "repeated OCR attachment preserves the registered client");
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
            return updaterFixture(
                app.arguments().at(2),
                app.arguments().value(3, QStringLiteral(SNOW_TEST_UPDATER_EXECUTABLE)),
                production || app.arguments().contains(QStringLiteral("--expect-dump")));
        }
        verifyUpdaterAttachment();
#endif
        verifyEmergencyLogging();
        verifyFailedStartup();
        verifyFallbackFatal(QStringLiteral("fatal"), false);
        verifyFallbackFatal(QStringLiteral("terminate"), false);
        verifyFallbackFatal(QStringLiteral("ocr-panic"), true);
#ifdef Q_OS_WIN
        verifyFallbackFatal(QStringLiteral("abort"), false);
        verifyFallbackFatal(QStringLiteral("invalid-parameter"), false);
        verifyFallbackFatal(QStringLiteral("unhandled-access"), false);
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
              QStringLiteral("ocr-terminate"), QStringLiteral("ocr-panic")}) {
            verifyCrash(kind);
        }
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
    return 0;
}
