#include "snow_shot/runtime/runtimeactivitytracker.h"
#include "snow_shot/platform/applicationqos.h"
#include "snow_shot/storage/storageusagetracker.h"

#include "snow_shot/storage/storagelogging.h"
#include "pinnedwindowstorageconstants_p.h"

#include <QDir>
#include <QDirListing>
#include <QFile>
#include <QFileInfo>

#include <algorithm>
#include <utility>

#include "storagedirectoryutils_p.h"

namespace snow_shot::storage {
namespace {
// Keep in sync with the directory names used by the owning repositories and
// services: capturehistoryrepository.cpp, pinnedwindowrepository.cpp, and the
// OCR asset cache root (configurationDirectory()/assets).
constexpr auto kHistoryDirectoryName = "capture_history";
constexpr auto kAssetDirectoryName = "assets";

QString cleanDirectory(const QString& path) {
    return path.isEmpty() ? QString() : QDir::cleanPath(path);
}

#ifdef Q_OS_WIN
constexpr auto pathCase = Qt::CaseInsensitive;
#else
constexpr auto pathCase = Qt::CaseSensitive;
#endif

bool containsDirectory(const QString& parent, const QString& path) {
    return !parent.isEmpty() &&
           (parent.compare(path, pathCase) == 0 || path.startsWith(parent + u'/', pathCase));
}

// Account for dedicated roots first. When a parent is visited later, prune
// those subtrees before listing them, including caches nested in device state.
struct UsageScan {
    const std::function<void(const QString&)>& observed;
    QStringList excluded{};

    qint64 bytes(const QFileInfo& entry) const {
        if (storageLink(entry))
            return 0;
        if (!entry.isDir())
            return entry.size();
        const auto path = entry.absoluteFilePath();
        if (excluded.contains(path, pathCase))
            return 0;
        if (observed)
            observed(path);
        qint64 total = 0;
        for (const auto& child : QDirListing(path, QDirListing::IteratorFlag::IncludeHidden))
            total += bytes(child.fileInfo());
        return total;
    }

    qint64 separateRoot(const QString& path) {
        if (path.isEmpty())
            return 0;
        const auto size = bytes(QFileInfo(path));
        excluded.append(path);
        return size;
    }
};

QString failureMessage(StorageCacheKind kind) {
    return kind == StorageCacheKind::ThumbnailCache
               ? QStringLiteral("Some thumbnail-cache files could not be removed")
               : QStringLiteral("Some recording temporary files could not be removed");
}
} // namespace

StorageUsageTracker::StorageUsageTracker(StorageUsageTrackerOptions options)
    : m_appDataDirectory(cleanDirectory(options.appDataDirectory)),
      m_deviceStateDirectory(cleanDirectory(options.deviceStateDirectory)),
      m_thumbnailCacheDirectory(cleanDirectory(options.thumbnailCacheDirectory)),
      m_recordingTempDirectory(cleanDirectory(options.recordingTempDirectory)),
      m_diagnosticsDirectories(std::move(options.diagnosticsDirectories)),
      m_activeFileCutoff(options.activeFileCutoff),
      m_historyBytesProvider(std::move(options.historyBytesProvider)),
      m_directoryScanObserved(std::move(options.directoryScanObserved)),
      m_callbacks(std::move(options.callbacks)) {}

StorageUsageTracker::~StorageUsageTracker() {
    drain();
    {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        m_stopping = true;
    }
    if (m_worker.joinable()) {
        m_worker.join();
    }
}

AppStorageUsage StorageUsageTracker::usage() const {
    std::lock_guard<std::mutex> lock(m_stateMutex);
    return m_usage;
}

void StorageUsageTracker::requestRefresh() {
    {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        m_refreshPending = true;
        ensureWorkerLocked();
    }
}

void StorageUsageTracker::requestRefreshIfStale(std::chrono::milliseconds maxAge) {
    {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        if (m_lastScanFinished != std::chrono::steady_clock::time_point{} &&
            std::chrono::steady_clock::now() - m_lastScanFinished < maxAge) {
            return;
        }
        m_refreshPending = true;
        ensureWorkerLocked();
    }
}

std::shared_future<StorageResult> StorageUsageTracker::requestClear(StorageCacheKind kind) {
    auto promise = std::make_shared<std::promise<StorageResult>>();
    std::shared_future<StorageResult> future = promise->get_future().share();
    {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        Command command;
        command.kind = kind;
        command.resultPromise = std::move(promise);
        m_queue.push_back(std::move(command));
        ensureWorkerLocked();
    }
    return future;
}

void StorageUsageTracker::drain() {
    std::unique_lock<std::mutex> lock(m_queueMutex);
    m_drainCondition.wait(
        lock, [this]() { return !m_workerLive && m_queue.empty() && !m_refreshPending; });
}

void StorageUsageTracker::ensureWorkerLocked() {
    if (m_workerLive || m_stopping) {
        return;
    }
    if (m_worker.joinable()) {
        m_worker.join();
    }
    m_worker = std::thread(snow_shot::runtime::trackRuntimeWork([this]() {
        snow_shot::platform::applyApplicationQoSToCurrentThread();
        workerLoop();
    }));
    m_workerLive = true;
}

void StorageUsageTracker::workerLoop() {
    // The worker is only ever spawned with work already queued, so the loop
    // never waits: it processes whatever arrived and exits once the queue is
    // empty again.
    for (;;) {
        Command command;
        bool hasCommand = false;
        bool refresh = false;
        {
            std::lock_guard<std::mutex> lock(m_queueMutex);
            if (!m_queue.empty()) {
                command = std::move(m_queue.front());
                m_queue.pop_front();
                hasCommand = true;
            } else if (m_refreshPending) {
                m_refreshPending = false;
                refresh = true;
            } else {
                m_workerLive = false;
                m_drainCondition.notify_all();
                return;
            }
        }

        if (hasCommand) {
            const StorageResult result = clearNow(command.kind);
            if (command.resultPromise != nullptr) {
                command.resultPromise->set_value(result);
            }
            // The clear changed disk usage, so rescan before reporting idle.
            static_cast<void>(scanNow());
            if (m_callbacks.clearFinished) {
                m_callbacks.clearFinished(command.kind, result);
            }
        } else if (refresh) {
            static_cast<void>(scanNow());
        }
    }
}

AppStorageUsage StorageUsageTracker::scanNow() {
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        m_usage.scanning = true;
    }
    if (m_callbacks.usageChanged) {
        m_callbacks.usageChanged(usage());
    }

    AppStorageUsage scanned;
    // The capture-history repository maintains its byte total incrementally, so
    // walking its directories again would duplicate a scan on every refresh.
    if (m_historyBytesProvider)
        scanned.historyBytes = std::max<qint64>(0, m_historyBytesProvider());

    UsageScan scan{m_directoryScanObserved};
    const auto cacheBytes = [&scan](const QString& path) {
        return path.isEmpty() || linkedPath(path) ? 0 : scan.separateRoot(path);
    };
    scanned.thumbnailCacheBytes = cacheBytes(m_thumbnailCacheDirectory);
    scanned.recordingTempBytes = cacheBytes(m_recordingTempDirectory);

    // Only configured diagnostic roots are active. A relocated profile can
    // contain old logs, and a crash folder can be nested under a log root.
    QStringList roots;
    for (const auto& directory : m_diagnosticsDirectories) {
        if (!directory.isEmpty())
            roots.append(cleanDirectory(directory));
    }
    std::sort(roots.begin(), roots.end(),
              [](const QString& a, const QString& b) { return a.size() < b.size(); });
    QStringList counted;
    scan.excluded.append(m_appDataDirectory);
    for (const auto& root : std::as_const(roots)) {
        if (std::any_of(counted.cbegin(), counted.cend(),
                        [&](const QString& parent) { return containsDirectory(parent, root); }))
            continue;
        scanned.diagnosticsBytes += scan.separateRoot(root);
        counted.append(root);
    }
    if (!containsDirectory(m_appDataDirectory, m_deviceStateDirectory))
        scanned.otherBytes += scan.separateRoot(m_deviceStateDirectory);

    if (!m_appDataDirectory.isEmpty()) {
        for (const auto& entry :
             QDirListing(m_appDataDirectory, QDirListing::IteratorFlag::IncludeHidden)) {
            const auto name = entry.fileName();
            if (name == QLatin1String(kHistoryDirectoryName)) {
                if (!m_historyBytesProvider)
                    scanned.historyBytes += scan.bytes(entry.fileInfo());
            } else if (name == QLatin1String(pinned_window_storage::kDirectoryName)) {
                scanned.pinnedWindowBytes += scan.bytes(entry.fileInfo());
            } else if (name == QLatin1String(kAssetDirectoryName)) {
                scanned.ocrAssetBytes += scan.bytes(entry.fileInfo());
            } else if (name != QLatin1String("logs")) {
                scanned.otherBytes += scan.bytes(entry.fileInfo());
            }
        }
    }

    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        m_usage = scanned;
    }
    {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        m_lastScanFinished = std::chrono::steady_clock::now();
    }
    if (m_callbacks.usageChanged) {
        m_callbacks.usageChanged(scanned);
    }
    return scanned;
}

StorageResult StorageUsageTracker::clearNow(StorageCacheKind kind) {
    const QString& path = kind == StorageCacheKind::ThumbnailCache ? m_thumbnailCacheDirectory
                                                                   : m_recordingTempDirectory;
    // The worker may run long after layout selection or a previous scan.
    if (path.isEmpty() || linkedPath(path))
        return StorageResult::ok();
    if (kind == StorageCacheKind::ThumbnailCache) {
        QDir directory(m_thumbnailCacheDirectory);
        const QFileInfo root(m_thumbnailCacheDirectory);
        if (!root.exists()) {
            return StorageResult::ok();
        }
        if (!root.isDir() || !directory.isReadable()) {
            return StorageResult::failure(failureMessage(kind));
        }
        const QFileInfoList entries = directory.entryInfoList(QDir::Files | QDir::NoDotAndDotDot |
                                                              QDir::Hidden | QDir::System);
        int failures = 0;
        for (const QFileInfo& entry : entries) {
            if (storageLink(entry) ||
                (!entry.fileName().endsWith(QLatin1String(".png"), Qt::CaseInsensitive) &&
                 !entry.fileName().endsWith(QLatin1String(".png.size"), Qt::CaseInsensitive))) {
                continue;
            }
            if (!QFile::remove(entry.absoluteFilePath())) {
                ++failures;
            }
        }
        if (directory.isEmpty(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden |
                              QDir::System) &&
            !QDir().rmdir(m_thumbnailCacheDirectory)) {
            ++failures;
        }
        return failures == 0 ? StorageResult::ok() : StorageResult::failure(failureMessage(kind));
    }

    QDir directory(m_recordingTempDirectory);
    if (!directory.exists()) {
        return StorageResult::ok();
    }
    const QFileInfoList entries = directory.entryInfoList(
        QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
    int failures = 0;
    for (const QFileInfo& entry : entries) {
        if (storageLink(entry)) {
            continue;
        }
        if (m_activeFileCutoff.isValid() && entry.lastModified() >= m_activeFileCutoff) {
            continue;
        }
        const bool removed = entry.isDir() ? QDir(entry.absoluteFilePath()).removeRecursively()
                                           : QFile::remove(entry.absoluteFilePath());
        if (!removed) {
            ++failures;
        }
    }
    return failures == 0 ? StorageResult::ok() : StorageResult::failure(failureMessage(kind));
}
} // namespace snow_shot::storage
