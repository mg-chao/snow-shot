#include "diagnosticstorage.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>

#include <algorithm>

#ifdef Q_OS_WIN
#include <Windows.h>
#include "windowssession.h"
#endif

namespace snow_shot::diagnostics::detail {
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

namespace {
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

QJsonObject Artifact::dumpSummary() const {
    QJsonObject context = reportContext;
    context.insert(QStringLiteral("dump_id"), reportId);
    context.insert(QStringLiteral("created"), reportCreated.toUTC().toString(Qt::ISODateWithMs));
    context.insert(QStringLiteral("exception_status"),
                   context.contains(QStringLiteral("exception_code"))
                       ? QStringLiteral("available")
                       : QStringLiteral("unavailable"));
    return context;
}

void CrashReportScan::add(CrashReportListing::Status status) {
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

QJsonObject CrashReportScan::summary() const {
    const auto status = partial || (complete && failed) ? QStringLiteral("partial")
                        : failed                        ? QStringLiteral("read_failed")
                        : complete                      ? QStringLiteral("complete")
                                                        : QStringLiteral("no_database");
    return {{QStringLiteral("status"), status},
            {QStringLiteral("databases_read"), complete},
            {QStringLiteral("databases_partially_read"), partial},
            {QStringLiteral("databases_failed"), failed}};
}

bool DiagnosticsStorage::remove(const QString& path) const {
    return safePath(path) &&
           (!QFileInfo::exists(path) ||
            (options.removeFile ? options.removeFile(path) : QFile::remove(path)));
}

bool DiagnosticsStorage::active(const QString& root, const QString& session) const {
    if (root == locations.directory && session == locations.sessionId) {
        return true;
    }
    const auto path = QDir(root).filePath(QStringLiteral("session-%1.lock").arg(session));
#ifdef Q_OS_WIN
    if (GetFileAttributesW(reinterpret_cast<LPCWSTR>(path.utf16())) == INVALID_FILE_ATTRIBUTES) {
        const auto error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
            return false;
    }
#endif
    QLockFile lock(path);
    lock.setStaleLockTime(0);
    return !lock.tryLock(0);
}

bool DiagnosticsStorage::fileActive(const QString& path) const {
    if (recoverySourceLocks.contains(path))
        return true;
    QLockFile lock(path + QStringLiteral(".lock"));
    lock.setStaleLockTime(0);
    return !lock.tryLock(0);
}

QVector<Artifact> DiagnosticsStorage::managedFiles(ScanMode mode, const QStringList& roots) const {
    QVector<Artifact> result;
    static const QRegularExpression logName(
        QStringLiteral("^snow-shot-([a-f0-9]{32})-[0-9]{6,}\\.log$"));
    static const QRegularExpression emergencyName(
        QStringLiteral("^emergency-([a-f0-9]{32})\\.log$"));
    for (const QString& root : roots) {
        const bool activeRoot = locations.roots.contains(root, Qt::CaseInsensitive);
        const bool checkLocks = activeRoot && mode != ScanMode::Usage;
        if (!safePath(root) || !QFileInfo(root).isDir()) {
            continue;
        }
        for (const QFileInfo& day :
             QDir(root).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden)) {
            const QDate date = QDate::fromString(day.fileName(), Qt::ISODate);
            if (!date.isValid() || date.toString(Qt::ISODate) != day.fileName() ||
                linked(day.absoluteFilePath())) {
                continue;
            }
            for (const QFileInfo& file :
                 QDir(day.absoluteFilePath()).entryInfoList(QDir::Files | QDir::Hidden)) {
                const auto match = logName.match(file.fileName());
                const auto emergency = emergencyName.match(file.fileName());
                if ((match.hasMatch() || emergency.hasMatch()) &&
                    !linked(file.absoluteFilePath())) {
                    const auto path = file.absoluteFilePath();
                    // Windows directory entries may have stale sizes while a log is open.
                    const auto size = output.isOpen() && path == output.fileName()
                                          ? output.size()
                                          : QFileInfo(path).size();
                    result.push_back(
                        {path, date, size, false, true, checkLocks && fileActive(path), {}, {}});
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
        for (const QFileInfo& file :
             QDir(root).entryInfoList(rootPatterns, QDir::Files | QDir::Hidden)) {
            const auto match = emergencyName.match(file.fileName());
            if (match.hasMatch() && !linked(file.absoluteFilePath())) {
                result.push_back({file.absoluteFilePath(),
                                  file.lastModified().date(),
                                  QFileInfo(file.absoluteFilePath()).size(),
                                  false,
                                  true,
                                  checkLocks && active(root, match.captured(1)),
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
            if (activeRoot && mode == ScanMode::Export)
                entry.liveSession = active(root, entry.sessionId);
            result.append(entry);
#endif
        }
        if (!activeRoot)
            continue;
        const QString exports = QDir(root).filePath(QStringLiteral("exports"));
        QString publishedSnapshot;
        const QString publicationPath =
            QDir(root).filePath(QStringLiteral("clipboard-snapshot.json"));
        if (checkLocks && safePath(publicationPath)) {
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
                 QDir(exports).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden)) {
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
                     QDir(folder.absoluteFilePath())
                         .entryInfoList(names, QDir::Files | QDir::Hidden)) {
                    const QString file = snapshot.absoluteFilePath();
                    if (!safePath(file))
                        continue;
                    result.push_back(
                        {file,
                         date,
                         QFileInfo(file).size(),
                         true,
                         false,
                         checkLocks && (file == protectedSnapshot || file == pendingSnapshot ||
                                        QDir(root).relativeFilePath(file) == publishedSnapshot ||
                                        fileActive(file)),
                         {},
                         {}});
                    result.back().modified = snapshot.lastModified();
                }
            }
        }
    }
    return result;
}

QVector<Artifact> DiagnosticsStorage::artifacts(CrashReportScan* scan) {
    auto roots = locations.roots;
    auto databases = locations.crashDatabases;
    // Explicit exports can read earlier fallback sessions. Keep them out of the
    // writer's ownership, lock probes, recovery, usage and retention inventories.
    if (scan) {
        for (const auto& candidate : options.directories) {
            const auto root = QDir::cleanPath(candidate);
            if (!QDir::isAbsolutePath(root) || roots.contains(root, Qt::CaseInsensitive))
                continue;
            roots.append(root);
            const auto database = QDir(root).filePath(QStringLiteral("crashes"));
            if (!databases.contains(database, Qt::CaseInsensitive))
                databases.append(database);
        }
    }
    auto result = managedFiles(scan ? ScanMode::Export : ScanMode::Retention, roots);
    for (const QString& database : std::as_const(databases)) {
#ifdef Q_OS_WIN
        static const QRegularExpression exitName(
            QStringLiteral(R"(^exit-([0-9a-f]{32})\.record$)"));
        if (safePath(database)) {
            for (const auto& file : QDir(database).entryInfoList({QStringLiteral("exit-*.record")},
                                                                 QDir::Files | QDir::Hidden)) {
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
        if (!reportCollector || database != locations.captureDatabase) {
            const bool safeDatabase = safePath(database);
            const QFileInfo info(database);
            if (!safeDatabase || !info.isDir()) {
                archiveCollectors.remove(database);
                // Fallback roots normally have no database. A configured database or an
                // existing, unusable entry is evidence of an incomplete scan.
                if (scan &&
                    (!safeDatabase || info.exists() || database == options.crashCaptureDirectory)) {
                    scan->add(CrashReportListing::Status::Failed);
                }
                continue;
            }
            reportCollector = archiveCollectors.value(database);
            if (!reportCollector &&
                locations.crashDatabases.contains(database, Qt::CaseInsensitive)) {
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
        auto listing =
            reportCollector ? reportCollector->listReports() : readArchivedCrashReports(database);
        for (const CrashReport& report : listing.reports) {
            if (safePath(report.path)) {
                result.push_back({report.path, report.created.toLocalTime().date(), report.bytes,
                                  false, false, false, report.id, reportCollector});
                result.back().reportContext = report.context;
                result.back().reportCreated = report.created;
                result.back().modified = QFileInfo(report.path).lastModified();
#ifdef Q_OS_WIN
                result.back().sessionId =
                    report.context.value(QStringLiteral("crash_session")).toString();
#endif
            } else if (listing.status == CrashReportListing::Status::Complete) {
                listing.status = CrashReportListing::Status::Partial;
            }
        }
        if (scan)
            scan->add(listing.status);
    }
    return result;
}

StorageUsage DiagnosticsStorage::storageUsage(const QVector<Artifact>& files) const {
    StorageUsage usage;
    for (const auto& file : files) {
        // Crash database trees below include both reports and native exit records.
        if (file.collector
#ifdef Q_OS_WIN
            || file.evidence == Artifact::Evidence::ExitRecord
#endif
        )
            continue;
        usage.total += file.bytes;
        if (file.text)
            usage.daily[file.date] += file.bytes;
    }
    for (const QString& database : locations.crashDatabases) {
        if (safePath(database))
            usage.total += treeBytes(database);
    }
    return usage;
}

StorageUsage DiagnosticsStorage::measure() const {
    return storageUsage(managedFiles(ScanMode::Usage, locations.roots));
}

RetentionResult DiagnosticsStorage::prune(QVector<Artifact> files, QDate today,
                                          const QString& emergencyPath, qint64 reservation,
                                          QDate reservationDate) const {
#ifdef Q_OS_WIN
    extendCheckpointRetention(files);
#endif
    auto usage = storageUsage(files);
    const auto oldest = today.addDays(-6);
    const auto eligible = [&](const Artifact& file) {
        if (file.liveSession || (file.protectedFile && file.date >= oldest) ||
            (output.isOpen() && file.path == output.fileName()) || file.path == emergencyPath)
            return false;
#ifdef Q_OS_WIN
        if (file.evidence == Artifact::Evidence::Checkpoint &&
            active(QFileInfo(file.path).absolutePath(), file.sessionId))
            return false;
#endif
        return true;
    };

    // Test both budgets before deleting evidence for a record or export.
    // An impossible reservation still allows ordinary age and size cleanup.
    if (reservation > 0 && !usage.fits(options, reservation, reservationDate)) {
        auto remaining = usage;
        for (const auto& file : std::as_const(files)) {
            // Avoid probing checkpoint locks when only the daily limit is binding.
            if (remaining.fits(options, reservation) &&
                (!file.text || file.date != reservationDate))
                continue;
            if (!eligible(file))
                continue;
            remaining.reclaim(file);
            if (remaining.fits(options, reservation, reservationDate))
                break;
        }
        if (!remaining.fits(options, reservation, reservationDate))
            reservation = 0;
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
    RetentionResult result;
    // Age precedes budget eviction, even when an unexpired snapshot is obsolete.
    std::stable_partition(files.begin(), files.end(),
                          [oldest](const Artifact& file) { return file.date < oldest; });
    for (const auto& file : std::as_const(files)) {
        const bool expired = file.date < oldest;
        const auto dailyReservation = file.date == reservationDate ? reservation : 0;
        if (!expired && reservation <= options.totalBytes - usage.total &&
            (!file.text || dailyReservation <= options.dailyBytes - usage.daily.value(file.date)))
            continue;
        if (!eligible(file))
            continue;
        const bool removed =
            file.collector ? file.collector->removeReport(file.reportId) : remove(file.path);
        if (removed) {
            usage.reclaim(file);
            ++result.removed;
            if (file.collector)
                result.dumps.append({file.reportId, expired});
            const QString parent = QFileInfo(file.path).absolutePath();
            if (!file.collector && safePath(parent))
                QDir().rmdir(parent);
        } else {
            result.deletionFailed = true;
        }
    }
    // Crashpad may also have deleted metadata. Ordinary file sizes were
    // already accounted for when the files were evicted.
    result.usage = result.dumps.isEmpty() ? std::move(usage) : measure();
    return result;
}
} // namespace snow_shot::diagnostics::detail
