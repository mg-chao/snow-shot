#include "snow_shot/diagnostics/diagnosticspaths.h"
#include "snow_shot/platform/minizippath.h"

#include <QCoreApplication>
#include <QDirIterator>
#include <QFile>
#include <QJsonDocument>
#include <QJsonArray>
#include <QMap>
#include <QProcess>
#include <QLockFile>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QtEndian>

#include <mz.h>
#include <mz_strm.h>
#include <mz_zip.h>
#include <mz_zip_rw.h>

#include <cstdio>
#include <atomic>
#include <stdexcept>
#include <thread>

using namespace snow_shot::diagnostics;
namespace {
QString temporaryTemplate() {
    return QDir(QDir::tempPath()).canonicalPath() + QStringLiteral("/snow-diag-export-XXXXXX");
}

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}
void put(const QString& path, const QByteArray& contents) {
    require(QDir().mkpath(QFileInfo(path).absolutePath()), "create fixture directory");
    QFile file(path);
    require(file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size(),
            "write fixture");
}
QByteArray read(const QString& path) {
    QFile file(path);
    require(file.open(QIODevice::ReadOnly), "read file");
    return file.readAll();
}
QMap<QString, QByteArray> unzip(const QString& path) {
    void* reader = mz_zip_reader_create();
    const auto cleanup = qScopeGuard([&] { mz_zip_reader_delete(&reader); });
    require(reader && mz_zip_reader_open_file(
                          reader, snow_shot::platform::minizipPath(path).constData()) == MZ_OK,
            "export is a readable ZIP");
    QMap<QString, QByteArray> result;
    int32_t code = mz_zip_reader_goto_first_entry(reader);
    while (code == MZ_OK) {
        mz_zip_file* entry = nullptr;
        require(mz_zip_reader_entry_get_info(reader, &entry) == MZ_OK && entry,
                "read archive entry metadata");
        const QString name = QString::fromUtf8(entry->filename);
        require(!result.contains(name), "archive filenames are unique");
        require(mz_zip_reader_entry_open(reader) == MZ_OK, "open archive entry");
        QByteArray contents;
        char buffer[4096];
        int32_t count = 0;
        while ((count = mz_zip_reader_entry_read(reader, buffer, sizeof(buffer))) > 0)
            contents.append(buffer, count);
        require(count == 0 && mz_zip_reader_entry_close(reader) == MZ_OK,
                "entry contents and CRC are valid");
        result.insert(name, contents);
        code = mz_zip_reader_goto_next_entry(reader);
    }
    require(code == MZ_END_OF_LIST && mz_zip_reader_close(reader) == MZ_OK, "close ZIP");
    return result;
}
DiagnosticsOptions optionsFor(const QString& root) {
    DiagnosticsOptions options;
    options.directories = {root};
    options.installMessageHandler = false;
    options.enableCrashCapture = false;
    options.mirrorToConsole = false;
    return options;
}
class FixtureCollector final : public CrashCollector {
  public:
    QString directory;
    QString dump;
    QJsonObject reportContext{{QStringLiteral("exception_code"), QStringLiteral("0xc0000005")}};
    std::atomic<CrashReportListing::Status> readStatus{CrashReportListing::Status::Complete};
    bool initialize(const QString& path, const QString&, const QString&, QString*) override {
        directory = path;
        return true;
    }
    CrashReportListing listReports() override {
        const auto status = readStatus.load();
        if (dump.isEmpty() || status == CrashReportListing::Status::Failed)
            return {{}, status};
        // total_size may include attachments/metadata, rather than just the dump.
        return {{{QStringLiteral("report-id"), dump, QDateTime::currentDateTimeUtc(),
                  QFileInfo(dump).size() + 100, reportContext}},
                status};
    }
    bool removeReport(const QString&) override {
        return false;
    }
    QString pipeName() const override {
        return {};
    }
};

void pathSelection() {
    QTemporaryDir directory(temporaryTemplate());
    DiagnosticsPathOptions paths{directory.filePath(QStringLiteral("custom")),
                                 directory.filePath(QStringLiteral("roaming")),
                                 directory.filePath(QStringLiteral("temp")),
                                 QStringLiteral("snow_shot"),
                                 {}};
    const auto custom = diagnosticsOptionsForPaths(paths);
    require(
        custom.directories ==
                QStringList{QDir(paths.selectedDirectory).filePath("logs"),
                            QDir(paths.stableDirectory).filePath("logs"),
                            QDir(paths.temporaryDirectory).filePath("SnowShot/snow_shot/logs")} &&
            custom.crashCaptureDirectory.isEmpty(),
        "custom storage takes precedence and capture follows the chosen writable log root");
    for (const auto& unavailable : {QString(), QStringLiteral("relative")}) {
        paths.stableDirectory = unavailable;
        const auto options = diagnosticsOptionsForPaths(paths);
        require(options.directories.size() == 2 &&
                    options.directories.front() == custom.directories.front() &&
                    options.crashCaptureDirectory.isEmpty(),
                "portable/custom logs remain available without AppData");
    }
    paths.selectedDirectory.clear();
    paths.temporaryDirectory.clear();
    require(diagnosticsOptionsForPaths(paths).directories.isEmpty(),
            "missing and relative roots never resolve into the working directory");
    paths.selectedDirectory = directory.filePath(QStringLiteral("custom"));
    paths.temporaryDirectory = directory.filePath(QStringLiteral("temp"));
    paths.stableDirectory = directory.filePath(QStringLiteral("LocalState"));
    paths.packageFamily = QStringLiteral("Package_family");
    const auto store = diagnosticsOptionsForPaths(paths);
    require(store.directories.size() == 3 &&
                store.directories.at(0) == QDir(paths.selectedDirectory).filePath("logs") &&
                store.directories.at(1) == QDir(paths.stableDirectory).filePath("logs") &&
                store.directories.at(2).contains(QStringLiteral("Package_family/logs")),
            "Store retains its selected, package-owned, and isolated fallback paths");
    paths.stableDirectory.clear();
    require(diagnosticsOptionsForPaths(paths).directories.isEmpty(),
            "missing Store storage remains unavailable");

    const QString organization = QCoreApplication::organizationName();
    const QString application = QCoreApplication::applicationName();
    const auto restore = qScopeGuard([&] {
        QCoreApplication::setOrganizationName(organization);
        QCoreApplication::setApplicationName(application);
    });
    QCoreApplication::setOrganizationName(QStringLiteral("SnowShot"));
    QCoreApplication::setApplicationName(QStringLiteral("snow_shot"));
    paths.stableDirectory = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    paths.selectedDirectory.clear();
    paths.packageFamily.clear();
    const auto full = diagnosticsOptionsForPaths(paths);
    QCoreApplication::setOrganizationName(QStringLiteral("SnowShotMini"));
    QCoreApplication::setApplicationName(QStringLiteral("snow_shot_mini"));
    paths.stableDirectory = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    const auto mini = diagnosticsOptionsForPaths(paths);
    require(full.directories != mini.directories &&
                full.directories.front().contains(QStringLiteral("snow_shot")) &&
                mini.directories.front().contains(QStringLiteral("snow_shot_mini")),
            "standalone and Mini keep separate roaming diagnostics roots");
}

void captureFollowsWritableLogDirectory() {
    QTemporaryDir directory(temporaryTemplate());
    DiagnosticsPathOptions paths{directory.filePath(QStringLiteral("portable/data")),
                                 directory.filePath(QStringLiteral("appdata")),
                                 directory.filePath(QStringLiteral("temp")),
                                 QStringLiteral("snow_shot"),
                                 {}};
    auto verify = [&](const QString& expected) {
        auto options = diagnosticsOptionsForPaths(paths);
        auto collector = std::make_shared<FixtureCollector>();
        options.crashCollector = collector;
        options.installMessageHandler = false;
        options.mirrorToConsole = false;
        DiagnosticsService service;
        require(service.initialize(options) && service.status().crashCaptureAvailable,
                "logger and crash capture initialize");
        service.record(QtWarningMsg, QStringLiteral("test"), QStringLiteral("shared.directory"));
        require(service.flush() && service.status().directory == expected &&
                    QFileInfo(service.status().currentFile)
                        .absolutePath()
                        .startsWith(expected + u'/') &&
                    collector->directory == QDir(expected).filePath(QStringLiteral("crashes")) &&
                    service.crashCaptureDirectory() == collector->directory,
                "application logs and crash capture share the actual writable log directory");
        require(service.status().fallbackReason.isEmpty() ==
                    (expected == options.directories.front()),
                "fallback is reported only when the preferred log directory is blocked");
    };
    verify(QDir(paths.selectedDirectory).filePath(QStringLiteral("logs")));
    require(!QFileInfo::exists(paths.stableDirectory) &&
                !QFileInfo::exists(paths.temporaryDirectory),
            "portable mode does not create AppData or temporary log directories");
    const auto inactive =
        QDir(paths.stableDirectory)
            .filePath(QStringLiteral("logs/session-00000000000000000000000000000001.open"));
    put(inactive, "previous session");
    paths.selectedDirectory = directory.filePath(QStringLiteral("custom"));
    verify(QDir(paths.selectedDirectory).filePath(QStringLiteral("logs")));
    require(QFileInfo::exists(inactive), "recovery leaves inactive log directories untouched");
    paths.selectedDirectory = directory.filePath(QStringLiteral("blocked-custom"));
    put(paths.selectedDirectory, "blocked");
    verify(QDir(paths.stableDirectory).filePath(QStringLiteral("logs")));
    paths.stableDirectory = directory.filePath(QStringLiteral("blocked-appdata"));
    put(paths.stableDirectory, "blocked");
    verify(QDir(paths.temporaryDirectory).filePath(QStringLiteral("SnowShot/snow_shot/logs")));
    paths.selectedDirectory = directory.filePath(QStringLiteral("standard"));
    paths.stableDirectory = paths.selectedDirectory;
    require(diagnosticsOptionsForPaths(paths).directories.size() == 2,
            "standard storage does not duplicate its AppData log root");
    verify(QDir(paths.selectedDirectory).filePath(QStringLiteral("logs")));
}

void archiveIncludesRetainedEvidenceAndSurvivesPublication() {
    QTemporaryDir directory(temporaryTemplate());
    QTemporaryDir fallback(temporaryTemplate());
    const QString yesterday = QDate::currentDate().addDays(-1).toString(Qt::ISODate);
    const QString log =
        yesterday + QStringLiteral("/snow-shot-aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa-000001.log");
    const QString emergency =
        yesterday + QStringLiteral("/emergency-bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb.log");
    put(directory.filePath(log), "previous day\n");
    const QString rotated =
        yesterday + QStringLiteral("/snow-shot-aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa-000002.log");
    put(directory.filePath(rotated), "rotated segment\n");
    put(fallback.filePath(log), "fallback evidence\n");
    put(directory.filePath(emergency), "emergency evidence\n");
    put(directory.filePath(QStringLiteral("internal.json")), "excluded control");
    auto collector = std::make_shared<FixtureCollector>();
    collector->dump = directory.filePath(QStringLiteral("crashes/reports/crash.dmp"));
    put(collector->dump, "MDMP fixture");
    put(directory.filePath(QStringLiteral("crashes/metadata")), "excluded live database");
    auto options = optionsFor(directory.path());
    options.directories.append(fallback.path());
    options.enableCrashCapture = true;
    options.crashCollector = collector;
    DiagnosticsService service;
    require(service.initialize(options), "archive logger initializes");
    service.record(QtWarningMsg, QStringLiteral("test"), QStringLiteral("current.evidence"));
    const auto snapshot = service.exportDay(QDate::currentDate()).get();
    require(snapshot.success, "create old daily snapshot to exclude");
    const auto exported = service.exportLogs().get();
    require(exported.success && exported.path.endsWith(QStringLiteral(".zip")),
            "all-log export succeeds");
    const auto entries = unzip(exported.path);
    require(entries.values().contains("previous day\n") &&
                entries.values().contains("fallback evidence\n") && entries.contains(log) &&
                entries.contains(log + QStringLiteral("-2")) &&
                entries.value(emergency) == "emergency evidence\n",
            "all dates, rotated logs, fallback collisions, and emergency bytes are preserved");
    require(entries.value(rotated) == "rotated segment\n", "every rotated segment is included");
    require(entries.value(QStringLiteral("crashes/crash.dmp")) == "MDMP fixture" &&
                QJsonDocument::fromJson(entries.value(QStringLiteral("crashes/crash.dmp.json")))
                        .object()
                        .value(QStringLiteral("exception_code"))
                        .toString() == QStringLiteral("0xc0000005"),
            "dump bytes and crash context are exported");
    bool current = false;
    for (auto it = entries.cbegin(); it != entries.cend(); ++it) {
        current = current || it.value().contains("current.evidence");
        require(!it.key().contains(QStringLiteral("exports/")) &&
                    !it.key().contains(QStringLiteral("metadata")) &&
                    !it.key().endsWith(QStringLiteral(".lock")) &&
                    !it.key().endsWith(QStringLiteral(".open")) &&
                    !it.key().endsWith(QStringLiteral(".state")) &&
                    !it.key().endsWith(QStringLiteral(".record")) && it.key() != u"internal.json",
                "archives and runtime control/database files are excluded");
    }
    require(current, "queued current-session records are flushed into ZIP");
    const QByteArray published = read(exported.path);
    service.protectSnapshot(exported.path);
    service.record(QtWarningMsg, QStringLiteral("test"), QStringLiteral("after.export"));
    require(service.flush() && read(exported.path) == published, "export is immutable");
    service.shutdown();
    DiagnosticsService other;
    require(other.initialize(options), "second session initializes");
    other.requestMaintenance();
    require(other.flush() && read(exported.path) == published,
            "clipboard archive survives publishing session shutdown and maintenance");
}

void concurrentRequestsAndFailedArchives() {
    QTemporaryDir directory(temporaryTemplate());
    DiagnosticsService service;
    auto options = optionsFor(directory.path());
    std::promise<void> entered;
    auto blocked = entered.get_future();
    std::promise<void> release;
    auto resumed = release.get_future().share();
    std::atomic_bool armed{false};
    options.appendFile = [&](const QString& path, const QByteArray& bytes) {
        if (armed.exchange(false)) {
            entered.set_value();
            resumed.wait();
        }
        QFile file(path);
        return file.open(QIODevice::WriteOnly | QIODevice::Append) &&
               file.write(bytes) == bytes.size();
    };
    require(service.initialize(options) && service.flush(), "concurrency logger initializes");
    armed = true;
    service.record(QtWarningMsg, QStringLiteral("test"), QStringLiteral("blocked"));
    require(blocked.wait_for(std::chrono::seconds(5)) == std::future_status::ready,
            "writer blocks deterministically");
    const auto exported = service.exportLogs();
    const auto repeated = service.exportLogs();
    const bool rejected = !repeated.get().success;
    release.set_value();
    require(rejected && exported.get().success, "concurrent export is rejected");
    service.discardSnapshot(exported.get().path);
    require(service.flush() && !QFileInfo::exists(exported.get().path),
            "unpublished archive can be discarded");
    service.shutdown();

    QTemporaryDir unavailable(temporaryTemplate());
    put(unavailable.filePath(QStringLiteral("exports")), "block export directory");
    options = optionsFor(unavailable.path());
    require(service.initialize(options), "failure logger initializes");
    require(!service.exportLogs().get().success && !service.status().exporting,
            "directory failure reports failure and clears busy state");
    service.shutdown();

    QTemporaryDir unreadable(temporaryTemplate());
    options = optionsFor(unreadable.path());
    auto missing = std::make_shared<FixtureCollector>();
    missing->dump = unreadable.filePath(QStringLiteral("crashes/reports/missing.dmp"));
    options.crashCollector = missing;
    options.enableCrashCapture = true;
    require(service.initialize(options), "unreadable-source fixture initializes");
    require(!service.exportLogs().get().success, "unreadable evidence fails the whole export");
    QDirIterator partials(unreadable.path(), {QStringLiteral("*.zip"), QStringLiteral("*.tmp")},
                          QDir::Files, QDirIterator::Subdirectories);
    require(!partials.hasNext(), "read failure removes the partial archive");
    service.shutdown();

    QTemporaryDir budget(temporaryTemplate());
    options = optionsFor(budget.path());
    options.totalBytes = 1;
    require(service.initialize(options), "budget logger initializes");
    require(!service.exportLogs().get().success, "insufficient budget rejects export");
    QDirIterator files(budget.path(), {QStringLiteral("*.zip"), QStringLiteral("*.tmp")},
                       QDir::Files, QDirIterator::Subdirectories);
    require(!files.hasNext(), "failed export leaves no final or partial ZIP");
}

void exportsWhileMaintenanceLocked() {
    QTemporaryDir root(temporaryTemplate());
    auto options = optionsFor(root.path());
    options.totalBytes = 32768;
    options.clock = [] { return QDateTime(QDate(2026, 12, 26), QTime(12, 0)); };
#ifdef Q_OS_WIN
    options.windowsEventReader = [](const QDateTime&, const QDateTime&,
                                    const WindowsEventVisitor&) { return quint32{0}; };
#endif
    DiagnosticsService service;
    require(service.initialize(options), "initialize export budget fixture");
    QLockFile lock(root.filePath(QStringLiteral("maintenance.lock")));
    require(lock.tryLock(0), "hold maintenance lock while exporting");
    const auto before = service.status().bytes;
    const auto archive = service.exportLogs().get();
    require(archive.success && service.status().bytes == before + QFileInfo(archive.path).size(),
            "account for a ZIP even when cleanup cannot refresh the inventory");
    const auto afterArchive = service.status().bytes;
    const auto date = options.clock().date();
    const auto snapshot = service.exportDay(date).get();
    require(snapshot.success &&
                service.status().bytes >= afterArchive + QFileInfo(snapshot.path).size(),
            "account for the day snapshot during contention");
    for (int i = 0; i < 3; ++i)
        service.record(QtInfoMsg, QStringLiteral("test"), QStringLiteral("large"),
                       QString(6000, u'x'));
    require(service.flush() && !service.exportDay(date).get().success &&
                service.status().bytes <= options.totalBytes,
            "an export requiring reclaimed space cannot bypass the limit");
}

void rejectedExportPreservesLogging(bool contend) {
    QTemporaryDir root(temporaryTemplate());
    auto options = optionsFor(root.path());
    options.totalBytes = 32768;
    options.clock = [] { return QDateTime(QDate(2026, 12, 26), QTime(12, 0)); };
#ifdef Q_OS_WIN
    options.windowsEventReader = [](const QDateTime&, const QDateTime&,
                                    const WindowsEventVisitor&) { return quint32{0}; };
#endif
    DiagnosticsService service;
    require(service.initialize(options), "initialize the export reservation fixture");
    QLockFile lock(root.filePath(QStringLiteral("maintenance.lock")));
    if (contend)
        require(lock.tryLock(0), "block reclamation during the failed reservation");
    for (int i = 0; i < 3; ++i)
        service.record(QtInfoMsg, QStringLiteral("test"), QStringLiteral("large"),
                       QString(6000, u'x'));
    const auto history = root.filePath(
        QStringLiteral("2026-12-25/snow-shot-aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa-000001.log"));
    put(history, QByteArray(2048, 'h'));
    require(service.flush() && !service.exportDay(options.clock().date()).get().success,
            "the current segment cannot be copied within the remaining budget");
    const auto status = service.status();
    require(QFileInfo::exists(history), "an impossible export must not evict unrelated evidence");
    require(status.bytes + 1024 < options.totalBytes && status.lastError.isEmpty(),
            "a refused copy leaves a healthy log with room for smaller records");
    service.record(QtCriticalMsg, QStringLiteral("test"), QStringLiteral("small.critical"));
    require(service.flush() && service.status().droppedRecords == 0 &&
                read(status.currentFile).contains("small.critical"),
            "a failed export does not suppress subsequent diagnostics");
    service.shutdown();
    require(read(status.currentFile).contains("session.clean_shutdown"),
            "the shutdown marker fits after a failed reservation");
}

void lockedExportsIncludeExistingAndNewFiles() {
    QTemporaryDir root(temporaryTemplate());
    auto options = optionsFor(root.path());
    options.totalBytes = 32768;
    options.clock = [] { return QDateTime(QDate(2026, 12, 26), QTime(12, 0)); };
#ifdef Q_OS_WIN
    options.windowsEventReader = [](const QDateTime&, const QDateTime&,
                                    const WindowsEventVisitor&) { return quint32{0}; };
#endif
    QLockFile lock(root.filePath(QStringLiteral("maintenance.lock")));
    require(lock.tryLock(0), "prevent pruning from the start of the export session");
    const auto old = root.filePath(
        QStringLiteral("2026-12-26/snow-shot-aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa-000001.log"));
    const auto row = QJsonDocument(QJsonObject{{QStringLiteral("message"), QString(6000, u'x')}})
                         .toJson(QJsonDocument::Compact);
    put(old, (row + '\n').repeated(3));
    DiagnosticsService service;
    require(service.initialize(options) && service.flush(), "start a locked export fixture");
    require(!service.exportDay(options.clock().date()).get().success && QFileInfo::exists(old),
            "a day snapshot cannot reserve space already occupied at startup");
    put(root.filePath(
            QStringLiteral("2026-12-26/snow-shot-bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb-000001.log")),
        QByteArray(15000, 'y'));
    require(!service.exportLogs().get().success && service.status().bytes >= 33000,
            "the archive reservation refreshes usage even when another writer holds retention");
}

void exportsDoNotFollowLinks() {
    QTemporaryDir root(temporaryTemplate());
    QTemporaryDir external(temporaryTemplate());
    const QString day = QDate::currentDate().addDays(-1).toString(Qt::ISODate);
    const QString link = root.filePath(day);
    const QString filename =
        QStringLiteral("snow-shot-cccccccccccccccccccccccccccccccc-000001.log");
    put(external.filePath(filename), "external evidence");
#ifdef Q_OS_WIN
    require(QProcess::execute(QStringLiteral("cmd.exe"),
                              {QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"),
                               QDir::toNativeSeparators(link),
                               QDir::toNativeSeparators(external.path())}) == 0,
            "create junction fixture");
#else
    require(QFile::link(external.path(), link), "create directory-link fixture");
#endif
    DiagnosticsService service;
    require(service.initialize(optionsFor(root.path())), "linked-root logger starts");
    const auto exported = service.exportLogs().get();
    require(exported.success && !unzip(exported.path).contains(day + u'/' + filename) &&
                read(external.filePath(filename)) == "external evidence",
            "export and retention exclude linked evidence");
}

void crashOnlyExport() {
    QTemporaryDir directory(temporaryTemplate());
    auto collector = std::make_shared<FixtureCollector>();
    collector->dump = directory.filePath(QStringLiteral("crashes/reports/only.dmp"));
    put(collector->dump, "MDMP crash-only");
    auto options = optionsFor(directory.path());
    options.crashCollector = collector;
    options.enableCrashCapture = true;
    options.appendFile = [](const QString&, const QByteArray&) { return false; };
    DiagnosticsService service;
    require(service.initialize(options), "crash-only service initializes");
    const auto exported = service.exportLogs().get();
    require(exported.success &&
                unzip(exported.path).value(QStringLiteral("crashes/only.dmp")) == "MDMP crash-only",
            "available crash evidence exports even when text logging fails");
}

#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
void exportReadsFallbackCrashEvidenceWithoutOwningIt() {
    QTemporaryDir active(temporaryTemplate());
    QTemporaryDir fallback(temporaryTemplate());
    const auto id = QStringLiteral("01234567-89ab-4cde-8012-3456789abcde");
#ifdef Q_OS_WIN
    const auto folder = QStringLiteral("crashes/reports/");
#else
    const auto folder = QStringLiteral("crashes/completed/");
#endif
    // A minidump containing one MiscInfoStream with a process ID.
    QByteArray dump(56, '\0');
    dump.replace(0, 4, "MDMP");
    const auto field = [&](int offset, quint32 value) {
        qToLittleEndian(value, dump.data() + offset);
    };
    field(8, 1);
    field(12, 32);
    field(32, 15);
    field(36, 12);
    field(40, 44);
    field(44, 12);
    field(48, 1);
    field(52, 1234);
    const auto name = id + QStringLiteral(".dmp");
    const auto path = fallback.filePath(folder + name);
    put(path, dump);
    put(fallback.filePath(folder + QStringLiteral("unrelated.dmp")), dump);
    put(fallback.filePath(folder + QStringLiteral("aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee.dmp")),
        "truncated");
    const auto now = QFileInfo(path).lastModified();
    const auto oldLog =
        fallback.filePath(now.date().addDays(-10).toString(Qt::ISODate) +
                          QStringLiteral("/snow-shot-aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa-000001.log"));
    put(oldLog, "older fallback log\n");
    auto options = optionsFor(active.path());
    options.directories.append(fallback.path());
    options.clock = [now] { return now; };
#ifdef Q_OS_WIN
    const QString run(32, u'a');
    const QString session(32, u'b');
    const QJsonObject checkpoint{
        {QStringLiteral("run_id"), run},
        {QStringLiteral("started"), now.toUTC().toString(Qt::ISODateWithMs)},
        {QStringLiteral("process_id"), 1234}};
    put(fallback.filePath(QStringLiteral("session-%1.state").arg(session)),
        QJsonDocument(checkpoint).toJson());
    put(fallback.filePath(QStringLiteral("crashes/exit-%1.record").arg(run)),
        "1234 0 " + QByteArray::number(now.toMSecsSinceEpoch()) + " 3758096385\n");
    options.windowsEventReader = [](const QDateTime&, const QDateTime&,
                                    const WindowsEventVisitor&) { return quint32{0}; };
#endif
    const auto inventory = [&] {
        QMap<QString, QByteArray> entries;
        QDirIterator files(fallback.path(), QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden,
                           QDirIterator::Subdirectories);
        while (files.hasNext()) {
            const auto item = files.nextFileInfo();
            entries.insert(item.filePath(), item.isFile() ? read(item.filePath()) : QByteArray());
        }
        return entries;
    };
    const auto original = inventory();
    DiagnosticsService service;
    require(service.initialize(options) && !service.directories().contains(fallback.path()),
            "fallback evidence is outside the active inventory");
    const auto daily = service.exportDay(now.date()).get();
    require(daily.success && read(daily.path).contains(id.toUtf8()),
            "a day export includes the previous fallback dump summary");
    const auto archive = service.exportLogs().get();
    require(archive.success, "export fallback evidence after the preferred directory recovers");
    const auto entries = unzip(archive.path);
    const auto archived = QStringLiteral("crashes/") + name;
    require(entries.value(archived) == dump &&
                QJsonDocument::fromJson(entries.value(archived + QStringLiteral(".json")))
                        .object()
                        .value(QStringLiteral("process_id"))
                        .toInt() == 1234 &&
                entries.keys().filter(QStringLiteral(".dmp")).size() == 2,
            "only a valid Crashpad dump and its decoded context enter the archive");
#ifdef Q_OS_WIN
    const auto summary =
        QJsonDocument::fromJson(entries.value(QStringLiteral("diagnostics-summary.json"))).object();
    bool foundExit = false;
    for (const auto& item : summary.value(QStringLiteral("sessions")).toArray()) {
        const auto fields = item.toObject();
        if (fields.value(QStringLiteral("session")).toString() == session)
            foundExit = fields.value(QStringLiteral("exit_code_hex")).toString() == u"0xe0000001";
    }
    require(foundExit, "the fallback checkpoint joins a migrated session to its process exit");
#endif
    service.requestMaintenance();
    require(service.flush(), "finish maintenance after export");
    service.shutdown();
    require(inventory() == original, "fallback files and Crashpad metadata remain untouched");
}
#endif

#ifdef Q_OS_WIN
void checkpointStoresSessionMetadata() {
    QTemporaryDir root(temporaryTemplate());
    DiagnosticsService service;
    require(service.initialize(optionsFor(root.path())) && service.flush(),
            "the writer saves initial session metadata");
    const auto session = service.status().sessionId;
    const auto checkpoint = root.filePath(QStringLiteral("session-%1.state").arg(session));
    const auto before = read(checkpoint);
    const auto initial = QJsonDocument::fromJson(before).object();
    require(initial.value(QStringLiteral("run_id")).toString() == session &&
                initial.value(QStringLiteral("process_id")).toInteger() ==
                    QCoreApplication::applicationPid() &&
                !initial.value(QStringLiteral("shutdown_completed")).toBool(),
            "initial metadata identifies the live process");
    service.record(QtInfoMsg, QStringLiteral("snow_shot.app"), QStringLiteral("action.dispatched"),
                   {}, {{QStringLiteral("action"), QStringLiteral("screenshot")}});
    service.record(QtInfoMsg, QStringLiteral("snow_shot.app"),
                   QStringLiteral("session.shutdown_requested"), {},
                   {{QStringLiteral("reason"), QStringLiteral("user_quit")}});
    require(service.flush() && read(checkpoint) == before,
            "activity and exit intent do not change session metadata");
    service.shutdown();
    const auto completed = QJsonDocument::fromJson(read(checkpoint)).object();
    require(completed.value(QStringLiteral("shutdown_completed")).toBool() &&
                completed.contains(QStringLiteral("session_ended")) &&
                !completed.contains(QStringLiteral("activity")) &&
                !completed.contains(QStringLiteral("shutdown_intent")),
            "normal shutdown adds completion metadata");
}

void crashReportReadStatus() {
    using Status = CrashReportListing::Status;
    QTemporaryDir root(temporaryTemplate());
    auto options = optionsFor(root.path());
    options.windowsEventReader = [](const QDateTime&, const QDateTime&,
                                    const WindowsEventVisitor&) { return quint32{0}; };
    auto collector = std::make_shared<FixtureCollector>();
    collector->dump = root.filePath(QStringLiteral("crashes/reports/unassigned.dmp"));
    put(collector->dump, "MDMP");
    options.crashCollector = collector;
    options.enableCrashCapture = true;
    DiagnosticsService service;
    require(service.initialize(options), "crash database scan fixture starts");
    for (const auto status : {Status::Complete, Status::Partial, Status::Failed}) {
        collector->readStatus = status;
        const auto exported = service.exportLogs().get();
        require(exported.success, "crash database status preserves the export");
        const auto files = unzip(exported.path);
        const auto summary =
            QJsonDocument::fromJson(files.value(QStringLiteral("diagnostics-summary.json")))
                .object();
        const auto scan = summary.value(QStringLiteral("crash_reports")).toObject();
        const auto session = summary.value(QStringLiteral("sessions")).toArray().first().toObject();
        const auto expected = status == Status::Complete  ? u"complete"
                              : status == Status::Partial ? u"partial"
                                                          : u"read_failed";
        require(scan.value(QStringLiteral("status")).toString() == expected &&
                    session.value(QStringLiteral("application_dump_reason")).toString() ==
                        (status == Status::Complete ? u"no_matching_report" : expected),
                "report absence distinguishes a complete scan, a partial scan and a read failure");
        require(files.contains(QStringLiteral("crashes/unassigned.dmp")) ==
                    (status != Status::Failed),
                "a partial scan retains readable crash reports");
    }
}

void stalledEventQuery() {
    using namespace std::chrono_literals;
    QTemporaryDir root(temporaryTemplate());
    auto options = optionsFor(root.path());
    auto entered = std::make_shared<std::promise<void>>();
    const auto started = entered->get_future();
    std::promise<void> release;
    const auto gate = release.get_future().share();
    options.windowsEventReader = [entered, gate](const QDateTime&, const QDateTime&,
                                                 const WindowsEventVisitor& visit) {
        entered->set_value();
        gate.wait();
        visit(QStringLiteral("<Event/>"));
        return quint32{0};
    };
    DiagnosticsService service;
    require(service.initialize(options), "stalled reader fixture starts");
    const auto releaseOnError = qScopeGuard([&] { release.set_value(); });
    const auto archive = service.exportLogs();
    require(started.wait_for(5s) == std::future_status::ready, "event provider is blocked");
    service.record(QtInfoMsg, QStringLiteral("test"), QStringLiteral("during_event_query"));
    require(service.flush(1s) && archive.wait_for(0s) == std::future_status::timeout,
            "logs flush while export is waiting on the event provider");
    const bool completed = archive.wait_for(8s) == std::future_status::ready;
    const auto result = archive.get();
    require(completed && result.success, "a stalled event provider cannot block log export");
    const auto summary = QJsonDocument::fromJson(
                             unzip(result.path).value(QStringLiteral("diagnostics-summary.json")))
                             .object();
    require(summary.value(QStringLiteral("windows_events"))
                    .toObject()
                    .value(QStringLiteral("reason"))
                    .toString() == u"timeout",
            "a stalled provider is reported in the archive");
}

void shutdownCancelsEventCollection() {
    using namespace std::chrono_literals;
    QTemporaryDir root(temporaryTemplate());
    auto options = optionsFor(root.path());
    auto entered = std::make_shared<std::promise<void>>();
    const auto started = entered->get_future();
    std::promise<void> release;
    const auto gate = release.get_future().share();
    options.windowsEventReader = [entered, gate](const QDateTime&, const QDateTime&,
                                                 const WindowsEventVisitor&) {
        entered->set_value();
        gate.wait();
        return quint32{0};
    };
    DiagnosticsService service;
    require(service.initialize(options), "shutdown fixture starts");
    const auto releaseOnError = qScopeGuard([&] { release.set_value(); });
    const auto snapshot = service.exportDay(QDate::currentDate());
    require(started.wait_for(5s) == std::future_status::ready,
            "day export starts event collection");
    service.shutdown();
    require(snapshot.wait_for(0s) == std::future_status::ready && !snapshot.get().success &&
                !service.status().exporting,
            "shutdown completes the pending export while the event provider is blocked");
}

void legacySessionExportUsesExitDay() {
    QTemporaryDir root(temporaryTemplate());
    const auto logDay = QDate::currentDate().addDays(-2);
    const auto exitDay = logDay.addDays(1);
    const auto session = QStringLiteral("0123456789abcdef0123456789abcdef");
    const auto unrelated = QStringLiteral("fedcba9876543210fedcba9876543210");
    for (const auto& id : {session, unrelated}) {
        const QJsonObject event{
            {QStringLiteral("session"), id},
            {QStringLiteral("event"), QStringLiteral("capture.started")},
            {QStringLiteral("pid"), 1234},
            {QStringLiteral("time"), logDay.startOfDay().toString(Qt::ISODateWithMs)}};
        const auto path = root.filePath(
            QStringLiteral("%1/snow-shot-%2-000001.log").arg(logDay.toString(Qt::ISODate), id));
        put(path, QJsonDocument(event).toJson(QJsonDocument::Compact) + '\n');
    }
    const auto ended = exitDay.startOfDay().addSecs(3600).toMSecsSinceEpoch();
    put(root.filePath(QStringLiteral("crashes/exit-%1.record").arg(session)),
        "1234 0 " + QByteArray::number(ended) + " 0\n");

    DiagnosticsService service;
    require(service.initialize(optionsFor(root.path())), "legacy export fixture starts");
    const auto result = service.exportDay(exitDay).get();
    require(result.success, "exit-day export succeeds with older legacy logs");
    const auto rows = read(result.path).split('\n');
    bool foundLegacy = false;
    for (const auto& row : rows) {
        const auto event = QJsonDocument::fromJson(row).object();
        if (event.value(QStringLiteral("event")).toString() != u"session.summary")
            continue;
        const auto fields = event.value(QStringLiteral("fields")).toObject();
        const auto id = fields.value(QStringLiteral("session")).toString();
        require(id != unrelated, "out-of-range legacy sessions are excluded");
        if (id == session)
            foundLegacy =
                fields.value(QStringLiteral("process_id")).toInteger() == 1234 &&
                !fields.contains(QStringLiteral("last_event")) &&
                fields.value(QStringLiteral("exit_code_status")).toString() == u"available";
    }
    require(foundLegacy, "an in-range exit correlates with a legacy process from an earlier day");
}

void setModified(const QString& path, const QDateTime& modified) {
    QFile file(path);
    require(file.open(QIODevice::ReadWrite) &&
                file.setFileTime(modified, QFileDevice::FileModificationTime),
            "set fixture modification time");
}

void checkpointRetentionProtectsActiveSession() {
    QTemporaryDir root(temporaryTemplate());
    const auto prefix = root.filePath(QStringLiteral("session-0123456789abcdef0123456789abcdef"));
    const auto path = prefix + QStringLiteral(".state");
    put(path, "{}");
    setModified(path, QDateTime::currentDateTime().addDays(-8));
    QLockFile lock(prefix + QStringLiteral(".lock"));
    require(lock.tryLock(0), "hold the live session lock");
    DiagnosticsService service;
    require(service.initialize(optionsFor(root.path())) && QFileInfo::exists(path),
            "retention keeps a locked checkpoint even when expired");
    lock.unlock();
    service.requestMaintenance();
    require(service.flush() && !QFileInfo::exists(path),
            "retention removes the expired checkpoint once the session is unlocked");
}

void checkpointRetentionFollowsSessionEvidence() {
    QTemporaryDir root(temporaryTemplate());
    const auto now = QDate::currentDate().startOfDay().addSecs(3600);
    const auto started = now.addDays(-8);
    const QString runId(32, u'a');
    const QString migratedSession(32, u'b');
    const QString loggedSession(32, u'c');
    const QString dumpedSession(32, u'd');
    const auto checkpoint = [&](const QString& session, const QString& run) {
        const auto path = root.filePath(QStringLiteral("session-%1.state").arg(session));
        const QJsonObject state{
            {QStringLiteral("run_id"), run},
            {QStringLiteral("session_ordinal"), 2},
            {QStringLiteral("process_id"), 1234},
            {QStringLiteral("started"), started.toUTC().toString(Qt::ISODateWithMs)}};
        put(path, QJsonDocument(state).toJson(QJsonDocument::Compact));
        setModified(path, started);
        return path;
    };
    const auto migratedCheckpoint = checkpoint(migratedSession, runId);
    const auto loggedCheckpoint = checkpoint(loggedSession, loggedSession);
    const auto dumpedCheckpoint = checkpoint(dumpedSession, dumpedSession);
    const auto exitPath = root.filePath(QStringLiteral("crashes/exit-%1.record").arg(runId));
    put(exitPath, "1234 0 " + QByteArray::number(now.toMSecsSinceEpoch()) + " 3758096385\n");
    setModified(exitPath, now);
    const auto logPath = root.filePath(QStringLiteral("%1/snow-shot-%2-000001.log")
                                           .arg(now.date().toString(Qt::ISODate), loggedSession));
    put(logPath, "{}\n");
    setModified(logPath, now);
    const auto dumpPath = root.filePath(QStringLiteral("crashes/reports/fresh.dmp"));
    put(dumpPath, "MDMP");
    setModified(dumpPath, now);
    auto collector = std::make_shared<FixtureCollector>();
    collector->dump = dumpPath;
    collector->reportContext.insert(QStringLiteral("crash_session"), dumpedSession);

    auto options = optionsFor(root.path());
    options.crashCollector = collector;
    options.enableCrashCapture = true;
    options.clock = [now] { return now; };
    options.windowsEventReader = [](const QDateTime&, const QDateTime&,
                                    const WindowsEventVisitor&) { return quint32{0}; };
    DiagnosticsService service;
    require(service.initialize(options), "recovery starts after a long-running session exits");
    require(QFileInfo::exists(migratedCheckpoint), "a recent exit keeps its checkpoint");
    require(QFileInfo::exists(loggedCheckpoint), "a recent log keeps its checkpoint");
    require(QFileInfo::exists(dumpedCheckpoint), "a recent dump keeps its checkpoint");
    const auto archive = service.exportLogs().get();
    require(archive.success, "archive with a long-running migrated session exports");
    const auto summary = QJsonDocument::fromJson(
                             unzip(archive.path).value(QStringLiteral("diagnostics-summary.json")))
                             .object();
    QJsonObject migratedSummary;
    for (const auto entry : summary.value(QStringLiteral("sessions")).toArray()) {
        const auto session = entry.toObject();
        const auto id = session.value(QStringLiteral("session")).toString();
        require(id != runId, "the migrated session's exit does not create a second session");
        if (id == migratedSession)
            migratedSummary = session;
    }
    require(migratedSummary.value(QStringLiteral("exit_code_hex")).toString() == u"0xe0000001" &&
                migratedSummary.value(QStringLiteral("outcome")).toString() == u"unexpected",
            "the fresh exit is associated with the retained migrated session");

    service.shutdown();
    require(QFile::remove(dumpPath), "the crash database no longer has the dump");
    QStringList removed;
    options.enableCrashCapture = false;
    options.clock = [now] { return now.addDays(7); };
    options.removeFile = [&removed](const QString& path) {
        if (!QFile::remove(path))
            return false;
        removed.append(path);
        return true;
    };
    DiagnosticsService expired;
    require(expired.initialize(options), "recovery starts after evidence expires");
    expired.shutdown();
    require(!QFileInfo::exists(migratedCheckpoint) && !QFileInfo::exists(loggedCheckpoint) &&
                !QFileInfo::exists(dumpedCheckpoint) && !QFileInfo::exists(exitPath) &&
                !QFileInfo::exists(logPath),
            "checkpoints expire with their last related evidence");
    const auto exitRemoval = removed.indexOf(exitPath);
    require(exitRemoval >= 0 && exitRemoval < removed.indexOf(migratedCheckpoint),
            "retention removes the exit before its checkpoint at the same retention age");
}

void windowsEventExports() {
    const auto today = QDate::currentDate();
    const auto now = QDateTime(today, QTime(12, 0), QTimeZone::LocalTime).toUTC();
    const auto xml = [&](QString provider, int id, QString data) {
        return QStringLiteral(
                   "<Event><System><Provider Name='%1'/><EventID>%2</EventID><TimeCreated "
                   "SystemTime='%3'/>"
                   "<Computer>PRIVATE</Computer></System><EventData>%4</EventData></Event>")
            .arg(provider)
            .arg(id)
            .arg(now.toString(Qt::ISODateWithMs), data);
    };
    const auto crash =
        xml(QStringLiteral("Application Error"), 1000,
            QStringLiteral(
                "<Data Name='AppName'>snow_shot.exe</Data><Data "
                "Name='ModuleName'>C:\\PRIVATE\\sample.dll</Data>"
                "<Data Name='ModuleVersion'>10.0.19041.1</Data>"
                "<Data Name='FaultingOffset'>0000000000012345</Data>"
                "<Data Name='ExceptionCode'>c0000005</Data><Data Name='ProcessId'>0x42</Data>"));
    const auto hang =
        xml(QStringLiteral("Application Hang"), 1002,
            QStringLiteral("<Data Name='AppName'>snow-ocr-process-1.5.8-windows-x64.exe</Data>"
                           "<Data Name='HangType'>Unknown</Data>"));
    const auto wer =
        xml(QStringLiteral("Windows Error Reporting"), 1001,
            QStringLiteral(
                "<Data Name='EventName'>APPCRASH</Data><Data Name='P1'>snow-shot-updater.exe</Data>"
                "<Data Name='P9'>PRIVATE</Data><Data Name='AttachedFiles'>PRIVATE</Data>"));
    const auto handler = xml(QStringLiteral("Application Error"), 1000,
                             QStringLiteral("<Data Name='AppName'>crashpad_handler.exe</Data><Data "
                                            "Name='AppPath'>%1/crashpad_handler.exe</Data>")
                                 .arg(QCoreApplication::applicationDirPath().toHtmlEscaped()));
    const auto unrelated = xml(
        QStringLiteral("Application Error"), 1000,
        QStringLiteral(
            "<Data Name='AppName'>other.exe</Data><Data Name='ModuleName'>snow_shot.exe</Data>"));
    const auto otherHandler =
        xml(QStringLiteral("Application Error"), 1000,
            QStringLiteral("<Data Name='AppName'>crashpad_handler.exe</Data><Data "
                           "Name='AppPath'>C:/PRIVATE/crashpad_handler.exe</Data>"));
    const QString correlationId =
        QStringLiteral("<Data Name='ReportId'>23d77af4-fc7d-4cf1-88ec-abd8b993898e</Data>");
    QString matchedHandler = handler;
    matchedHandler.replace(
        QStringLiteral("</EventData>"),
        QString(correlationId)
                .replace(QStringLiteral("ReportId"), QStringLiteral("IntegratorReportId")) +
            QStringLiteral("</EventData>"));
    QString handlerWer = wer;
    handlerWer.replace(QStringLiteral("snow-shot-updater.exe"),
                       QStringLiteral("crashpad_handler.exe"));
    handlerWer.replace(QStringLiteral("</EventData>"),
                       correlationId + QStringLiteral("</EventData>"));
    QStringList records{crash, hang, wer, handlerWer, matchedHandler, unrelated, otherHandler};
    quint32 error = 0;
    QTemporaryDir root(temporaryTemplate());
    auto options = optionsFor(root.path());
    options.clock = [now] { return now.toLocalTime(); };
    options.windowsEventReader = [&](const QDateTime& first, const QDateTime& last,
                                     const WindowsEventVisitor& visit) {
        require(first <= now && last > now, "event query includes export time");
        for (const auto& record : records)
            if (!visit(record))
                break;
        return error;
    };
    DiagnosticsService service;
    require(service.initialize(options), "event fixture starts");
    const auto archiveCollection = [&] {
        const auto archive = service.exportLogs().get();
        require(archive.success, "event collection always completes export");
        const auto summary = unzip(archive.path).value(QStringLiteral("diagnostics-summary.json"));
        require(!summary.isEmpty() && !summary.contains("PRIVATE"),
                "summary contains only allowlisted event details");
        const auto sessions =
            QJsonDocument::fromJson(summary).object().value(QStringLiteral("sessions")).toArray();
        require(sessions.size() == 1, "export contains the active session");
        return QJsonDocument::fromJson(summary)
            .object()
            .value(QStringLiteral("windows_events"))
            .toObject();
    };
    auto collection = archiveCollection();
    require(collection.value(QStringLiteral("status")).toString() == u"collected" &&
                collection.value(QStringLiteral("events")).toArray().size() == 5,
            "only Snow Shot event subjects are collected");
    const auto fault = collection.value(QStringLiteral("events")).toArray().first().toObject();
    require(fault.value(QStringLiteral("exception_code")).toString() == u"0xc0000005" &&
                fault.value(QStringLiteral("fault_module")).toString() == u"sample.dll" &&
                fault.value(QStringLiteral("fault_module_version")).toString() == u"10.0.19041.1" &&
                fault.value(QStringLiteral("fault_offset")).toString() == u"0x12345" &&
                fault.value(QStringLiteral("process_id")).toInteger() == 66,
            "structured error details survive normalization");
    const auto day = service.exportDay(today).get();
    require(day.success && read(day.path).contains("windows_events.collection") &&
                read(day.path).count("windows_events.event") == 5 &&
                !read(day.path).contains("PRIVATE"),
            "daily log has equivalent redacted evidence");
    records = {otherHandler, unrelated, handlerWer};
    require(archiveCollection().value(QStringLiteral("status")).toString() == u"no_matches",
            "empty query is distinct from failure");
    error = 5; // ERROR_ACCESS_DENIED
    require(archiveCollection().value(QStringLiteral("reason")).toString() == u"access_denied",
            "denied collection reports why");
    error = 0;
    records = {crash, QStringLiteral("<Event><")};
    require(archiveCollection().value(QStringLiteral("status")).toString() == u"partial",
            "malformed events preserve other evidence");
    records = QStringList(257, wer);
    collection = archiveCollection();
    require(collection.value(QStringLiteral("reason")).toString() == u"record_limit" &&
                collection.value(QStringLiteral("events")).toArray().size() == 256,
            "bounded event collection reports truncation");

    const QString previous(32, u'f');
    const QString current(32, u'a');
    const auto processStart = now.addSecs(-120);
    for (const auto& id : {previous, current}) {
        const auto started = id == previous ? now.addSecs(-90) : now.addSecs(-45);
        const QJsonObject activity{{QStringLiteral("event"), QStringLiteral("capture.started")},
                                   {QStringLiteral("sequence"), 1},
                                   {QStringLiteral("time"), started.toString(Qt::ISODateWithMs)}};
        const QJsonObject checkpoint{
            {QStringLiteral("run_id"), previous},
            {QStringLiteral("process_id"), 66},
            {QStringLiteral("process_started"), processStart.toString(Qt::ISODateWithMs)},
            {QStringLiteral("started"), started.toString(Qt::ISODateWithMs)},
            {QStringLiteral("session_ordinal"), id == previous ? 1 : 2},
            {QStringLiteral("app_phase"), QStringLiteral("ready")},
            {QStringLiteral("shutdown_intent"), QStringLiteral("user_quit")},
            {QStringLiteral("activity"), QJsonArray{activity}}};
        put(root.filePath(QStringLiteral("session-%1.state").arg(id)),
            QJsonDocument(checkpoint).toJson(QJsonDocument::Compact));
    }
    const auto oldTicks = (processStart.toMSecsSinceEpoch() + 11644473600000LL) * 10000;
    QString currentFault = crash;
    currentFault.replace(QStringLiteral("</EventData>"),
                         QStringLiteral("<Data Name='ProcessCreationTime'>0x%1</Data></EventData>")
                             .arg(oldTicks, 0, 16));
    QString previousFault = currentFault;
    previousFault.replace(now.toString(Qt::ISODateWithMs),
                          now.addSecs(-60).toString(Qt::ISODateWithMs));
    records = {previousFault, currentFault};
    const auto archived = service.exportLogs().get();
    require(archived.success, "closed session events export without a native exit record");
    const auto historical =
        QJsonDocument::fromJson(
            unzip(archived.path).value(QStringLiteral("diagnostics-summary.json")))
            .object();
    const auto historicalSessions = historical.value(QStringLiteral("sessions")).toArray();
    require(historicalSessions.size() == 3, "older checkpoints still supply session metadata");
    for (const auto entry : historicalSessions) {
        const auto session = entry.toObject();
        require(!session.contains(QStringLiteral("activity")) &&
                    !session.contains(QStringLiteral("shutdown_intent")) &&
                    !session.contains(QStringLiteral("app_phase")),
                "obsolete activity fields in older checkpoints are omitted from the summary");
    }
    const auto historicalEvents = historical.value(QStringLiteral("windows_events"))
                                      .toObject()
                                      .value(QStringLiteral("events"))
                                      .toArray();
    require(historicalEvents.size() == 2, "both Windows fault events are exported");
    for (const auto entry : historicalEvents) {
        const auto event = entry.toObject();
        require(event.value(QStringLiteral("process_id")).toInteger() == 66 &&
                    event.value(QStringLiteral("process_started")).toString() ==
                        processStart.toString(Qt::ISODateWithMs) &&
                    !event.contains(QStringLiteral("session")),
                "Windows events retain process evidence without a log session assignment");
    }
}
#endif

void archiveSnapshotsAnActivelyGrowingLog() {
    QTemporaryDir root(temporaryTemplate());
    const QString relative =
        QDate::currentDate().toString(Qt::ISODate) +
        QStringLiteral("/snow-shot-dddddddddddddddddddddddddddddddd-000001.log");
    const QString path = root.filePath(relative);
    QByteArray initial(1024 * 1024, Qt::Uninitialized);
    quint32 value = 12345;
    for (char& byte : initial) {
        value ^= value << 13;
        value ^= value >> 17;
        value ^= value << 5;
        byte = static_cast<char>(value & 0xff);
    }
    put(path, initial);
    QLockFile lock(path + QStringLiteral(".lock"));
    require(lock.tryLock(0), "hold the other session's log lock");
    DiagnosticsService service;
    require(service.initialize(optionsFor(root.path())), "snapshot logger initializes");
    std::promise<bool> opened;
    auto ready = opened.get_future();
    std::jthread writer([&](std::stop_token stop) {
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Append)) {
            opened.set_value(false);
            return;
        }
        const QByteArray extra(4096, 'a');
        const bool first = file.write(extra) == extra.size() && file.flush();
        opened.set_value(first);
        while (first && !stop.stop_requested()) {
            if (file.write(extra) != extra.size() || !file.flush())
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });
    require(ready.get(), "other session starts appending");
    const auto exported = service.exportLogs().get();
    writer.request_stop();
    writer.join();
    require(exported.success, "ZIP finalizes while another session keeps appending");
    const QByteArray snapshot = unzip(exported.path).value(relative);
    require(snapshot.startsWith(initial) && snapshot.size() > initial.size() &&
                snapshot.size() <= QFileInfo(path).size() &&
                snapshot.mid(initial.size()) == QByteArray(snapshot.size() - initial.size(), 'a'),
            "active file is a valid immutable prefix with a bounded snapshot size");
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    try {
#ifdef Q_OS_WIN
        checkpointStoresSessionMetadata();
        crashReportReadStatus();
        legacySessionExportUsesExitDay();
        checkpointRetentionProtectsActiveSession();
        checkpointRetentionFollowsSessionEvidence();
        windowsEventExports();
        stalledEventQuery();
#endif
        pathSelection();
        captureFollowsWritableLogDirectory();
        archiveIncludesRetainedEvidenceAndSurvivesPublication();
        concurrentRequestsAndFailedArchives();
        exportsWhileMaintenanceLocked();
        rejectedExportPreservesLogging(false);
        rejectedExportPreservesLogging(true);
        lockedExportsIncludeExistingAndNewFiles();
        crashOnlyExport();
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
        exportReadsFallbackCrashEvidenceWithoutOwningIt();
#endif
        archiveSnapshotsAnActivelyGrowingLog();
        exportsDoNotFollowLinks();
#ifdef Q_OS_WIN
        shutdownCancelsEventCollection();
#endif
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
    return 0;
}
