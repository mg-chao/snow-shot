#pragma once

#include "snow_shot/diagnostics/diagnostics.h"

#include <QFile>
#include <QHash>
#include <QLockFile>
#include <QMap>

#include <map>
#include <utility>

namespace snow_shot::diagnostics::detail {
bool linked(const QString& path);
bool safePath(const QString& path);
bool prepareDirectory(const QString& path);
CrashReportListing readArchivedCrashReports(const QString& database);

struct Artifact {
    QString path;
    QDate date;
    qint64 bytes = 0;
    bool snapshot = false;
    bool text = false;
    bool protectedFile = false;
    QString reportId;
    // Only managed reports have a collector that can remove them.
    std::shared_ptr<CrashCollector> collector;
    bool liveSession = false;
    QJsonObject reportContext = {};
    QDateTime reportCreated = {};
    QDateTime modified = {};

    bool isDump() const {
        return !reportId.isEmpty();
    }
    QJsonObject dumpSummary() const;
#ifdef Q_OS_WIN
    enum class Evidence { None, Checkpoint, ExitRecord };
    Evidence evidence = Evidence::None;
    QString sessionId = {};
#endif
};

struct CrashReportScan {
    void add(CrashReportListing::Status status);

    QJsonObject summary() const;

    int complete = 0;
    int partial = 0;
    int failed = 0;
};

struct StorageUsage {
    qint64 total = 0;
    QMap<QDate, qint64> daily;

    bool fits(const DiagnosticsOptions& limits, qint64 bytes, QDate date = {}) const {
        return bytes <= limits.totalBytes - total &&
               (!date.isValid() || bytes <= limits.dailyBytes - daily.value(date));
    }

    void reclaim(const Artifact& file) {
        total -= file.bytes;
        if (file.text)
            daily[file.date] -= file.bytes;
    }
};

struct RetentionResult {
    StorageUsage usage;
    quint64 removed = 0;
    bool deletionFailed = false;
    struct RemovedDump {
        QString id;
        bool expired;
    };
    QVector<RemovedDump> dumps;
};

// Writer-owned inventory. Reports discoveries to the writer as data so scanning
// and pruning never enqueue work or enter the message handler themselves.
class DiagnosticsStorage final {
  public:
    struct Locations {
        QString directory;
        QString sessionId;
        QStringList roots;
        QStringList crashDatabases;
        QString captureDatabase;
    };

    DiagnosticsStorage(const DiagnosticsOptions& config, Locations paths,
                       const std::shared_ptr<CrashCollector>& crashCollector, const QFile& segment)
        : options(config), locations(std::move(paths)), collector(crashCollector), output(segment) {
    }

    bool remove(const QString& path) const;
    QVector<Artifact> artifacts(CrashReportScan* scan = nullptr);
    StorageUsage measure() const;
    RetentionResult prune(QVector<Artifact> files, QDate today, const QString& emergencyPath,
                          qint64 reservation, QDate reservationDate) const;

    QString protectedSnapshot;
    QString pendingSnapshot;
    std::map<QString, std::unique_ptr<QLockFile>> recoverySourceLocks;

  private:
    enum class ScanMode { Usage, Retention, Export };
    bool active(const QString& root, const QString& session) const;
    bool fileActive(const QString& path) const;
    QVector<Artifact> managedFiles(ScanMode mode, const QStringList& roots) const;
    StorageUsage storageUsage(const QVector<Artifact>& files) const;

    const DiagnosticsOptions& options;
    const Locations locations;
    const std::shared_ptr<CrashCollector>& collector;
    const QFile& output;
    QHash<QString, std::shared_ptr<CrashCollector>> archiveCollectors;
};
} // namespace snow_shot::diagnostics::detail
