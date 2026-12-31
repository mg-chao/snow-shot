#include "snow_shot/storage/storagemigration.h"
#include "snow_shot/storage/internalpaths.h"
#include "snow_shot/runtime/runtimeactivitytracker.h"
#include "snow_shot/platform/applicationqos.h"
#include "snow_shot/storage/applicationstorage.h"
#include <QThread>
#include <QTimer>

#include "snow_shot/storage/capturehistoryrepository.h"
#include "snow_shot/storage/pinnedwindowrepository.h"
#include "snow_shot/storage/configurationschema.h"
#include "snow_shot/storage/storagelogging.h"
#include "snow_shot/storage/storageusagetracker.h"

#include "capturehistorypolicy_p.h"
#include "storagedirectoryutils_p.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMetaObject>
#include <QSet>
#include <QScopeGuard>

#include <chrono>
#include <optional>
#include <utility>

namespace snow_shot::storage {
namespace {
// A completed usage scan stays authoritative for this long, so settings-page
// show events inside the window reuse the cached snapshot instead of rescanning.
constexpr std::chrono::seconds kUsageRefreshStaleAfter{10};

StorageMode selectedMode(const StorageLayout& paths, const QString& directory) {
    if (!paths.isDefault(directory))
        return StorageMode::Custom;
    return paths.portable() ? StorageMode::Portable : StorageMode::ApplicationData;
}

template <typename Result> std::shared_future<Result> readyFuture(Result result) {
    auto promise = std::make_shared<std::promise<Result>>();
    auto future = promise->get_future().share();
    promise->set_value(std::move(result));
    return future;
}

// Progress is a UI snapshot, not a transaction event log. Retain the latest snapshot while
// the owner thread is busy, with at most one queued delivery for this operation.
class DirectoryChangeProgressMailbox {
  public:
    bool publish(const StorageDirectoryProgress& progress) {
        const std::lock_guard lock(m_mutex);
        if (m_closed)
            return false;
        m_latest = progress;
        return !std::exchange(m_queued, true);
    }

    std::optional<StorageDirectoryProgress> take() {
        const std::lock_guard lock(m_mutex);
        m_queued = false;
        return m_closed ? std::nullopt : std::exchange(m_latest, std::nullopt);
    }

    std::optional<StorageDirectoryProgress> close() {
        const std::lock_guard lock(m_mutex);
        m_closed = true;
        return std::exchange(m_latest, std::nullopt);
    }

  private:
    std::mutex m_mutex;
    std::optional<StorageDirectoryProgress> m_latest;
    bool m_queued = false;
    bool m_closed = false;
};

} // namespace

struct ApplicationStorage::DirectoryChange {
    StorageStatus before;
    QString destination;
    // Published before the executor's future becomes ready. This retains the transaction's
    // authoritative outcome even if transferring its result through the future throws.
    std::optional<StorageDirectoryChangeResult> outcome;
    std::future<StorageDirectoryChangeResult> worker;
    std::unique_ptr<QTimer> poll;
    std::shared_ptr<DirectoryChangeProgressMailbox> progress =
        std::make_shared<DirectoryChangeProgressMailbox>();
};

ApplicationStorage::ApplicationStorage(QObject* parent) : QObject(parent) {
    m_pinnedPreviewPool.setMaxThreadCount(2);
    m_pinnedFullImagePool.setMaxThreadCount(1);
    m_pinnedMaintenancePool.setMaxThreadCount(1);
    qRegisterMetaType<CaptureHistoryUsage>();
    qRegisterMetaType<AppStorageUsage>();
    qRegisterMetaType<StorageStatus>();
    connect(&diagnostics::DiagnosticsService::instance(),
            &diagnostics::DiagnosticsService::statusChanged, this,
            &ApplicationStorage::emitStatusChanged, Qt::QueuedConnection);
}

ApplicationStorage::~ApplicationStorage() {
    shutdown();
}

ApplicationStorage& ApplicationStorage::instance() {
    static ApplicationStorage storage;
    return storage;
}

StorageDirectorySelection
ApplicationStorage::resolveDirectory(const StorageInitializationOptions& options) {
    if (options.resolvedDirectory) {
        return *options.resolvedDirectory;
    }
    StorageDirectorySelection selection;
    auto& paths = selection.paths;
    const auto& launch = storageLayout();
    if (launch.executableDirectory.isEmpty() || !options.executableDirectory.isEmpty() ||
        !options.appDataDirectory.isEmpty()) {
        paths = prepareStorageLayout(
            inspectStorageLayout({options.executableDirectory, options.appDataDirectory}));
        // Explicit repository roots in standalone hosts do not change the host's caches.
        if (!paths.portable() && !options.appDataDirectory.isEmpty() &&
            !options.isolateAuxiliaryStorage)
            paths.cache = platformStorageLayout().cache;
    } else {
        paths = launch;
    }
    auto warn = [&](StorageDirectoryIssue issue) {
        if (issue != StorageDirectoryIssue::None)
            selection.fallbackReasons.append(issue);
    };
    warn(paths.fallbackIssue);
    if (paths.defaultDirectory.isEmpty()) {
        warn(StorageDirectoryIssue::EmptyPath);
        return selection;
    }

    SavedStorageDirectory saved;
#ifdef Q_OS_WIN
    saved = startupStorageDirectory(paths, selection.fallbackReasons);
    if (paths.portable())
        selection.legacyPortableProfileIdentity = saved.legacyPortableProfileIdentity(paths);
    warn(saved.issue);
#endif
    selection.requestedDirectory = !saved.directory.isEmpty()           ? saved.directory
                                   : !paths.requestedPortable.isEmpty() ? paths.requestedPortable
                                                                        : paths.defaultDirectory;
    if (!saved.directory.isEmpty() && !paths.isDefault(saved.directory)) {
        const auto error = ensureWritableDirectory(saved.directory);
        if (error == StorageDirectoryIssue::None) {
            selection.effectiveDirectory = saved.directory;
            selection.mode = saved.directory == paths.systemData ? StorageMode::ApplicationData
                                                                 : StorageMode::Custom;
            return selection;
        }
        warn(error);
    }
    // Windows account keys include the exact saved spelling, even when the
    // directory is a case alias of AppData. Only portable defaults follow the marker.
    const auto& defaultDirectory = !paths.portable() && paths.isDefault(saved.directory)
                                       ? saved.directory
                                       : paths.defaultDirectory;
    const auto error =
        paths.portable() ? StorageDirectoryIssue::None : ensureWritableDirectory(defaultDirectory);
    if (error == StorageDirectoryIssue::None) {
        selection.effectiveDirectory = defaultDirectory;
        selection.mode = selectedMode(paths, defaultDirectory);
        if (saved.issue == StorageDirectoryIssue::None && !saved.directory.isEmpty() &&
            !paths.isDefault(saved.directory))
            selection.unavailableSelector = saved.state;
    } else {
        warn(error);
    }
    return selection;
}

StorageResult ApplicationStorage::initialize(const StorageInitializationOptions& options) {
    if (m_initialized) {
        shutdown();
    }
    ++m_storageGeneration;
    m_usageTracker.reset();
    m_captureHistory.reset();
    m_pinnedWindows.reset();
    m_pinnedChangeQueued.store(false);
    {
        std::lock_guard lock(m_pinnedMaintenanceMutex);
        m_pinnedMaintenancePending = false;
        m_pinnedMaintenanceRunning = false;
    }
    m_lastPinnedNotifiedRevision = 0;
    m_configuration.reset();
    m_isolateAuxiliaryStorage = options.isolateAuxiliaryStorage;
    const auto selection = resolveDirectory(options);
    const QString effectiveDirectory = selection.effectiveDirectory;
    m_status = {};
    m_status.paths = selection.paths;
    if (!m_isolateAuxiliaryStorage && selection.paths.portable()) {
        if (!migration::importDevicePreferences(selection.paths))
            qCWarning(storageLog) << "Could not import device preferences";
        if (!migration::importUpdateState(selection.paths))
            qCWarning(storageLog) << "Could not import the previous update state";
    }
    m_status.requestedDirectory = selection.requestedDirectory;
    m_status.effectiveDirectory = effectiveDirectory;
    m_legacyPortableProfileIdentity = selection.legacyPortableProfileIdentity;
    m_status.fallbackReasons = selection.fallbackReasons;
    m_status.unavailableSelector = selection.unavailableSelector;
    m_status.readAvailable = !effectiveDirectory.isEmpty();
    m_status.writeAvailable = !effectiveDirectory.isEmpty();
    m_status.effectiveMode = selection.mode;
    const QString configurationFile =
        effectiveDirectory.isEmpty()
            ? QString()
            : QDir(effectiveDirectory).filePath(QStringLiteral("config.json"));
    m_configuration = std::make_unique<ConfigurationStore>(
        configurationFile, m_status.readAvailable, m_status.writeAvailable,
        options.debounceMilliseconds, this,
        !selection.paths.requestedPortable.isEmpty() ? ConfigurationDefaults::Portable
                                                     : ConfigurationDefaults::Standard);
#ifdef Q_OS_MACOS
    platform::initializeApplicationQoS(
        platform::applicationQoSForValue(
            m_configuration->value(QStringLiteral("system/application_qos")).toString())
            .value_or(platform::ApplicationQoS::Responsive));
#endif
    m_status.configurationCompatibility = m_configuration->compatibility();
    m_status.lastConfigurationError = m_configuration->lastError();
    if (m_configuration->compatibility() == ConfigurationCompatibility::FutureVersion) {
        m_status.writeAvailable = false;
        m_status.effectiveMode = StorageMode::FutureVersionReadOnly;
    }

    CaptureHistoryRepositoryOptions historyOptions;
    historyOptions.writeAvailable = m_status.writeAvailable;
    historyOptions.policy = captureHistoryPolicyFromConfiguration(*m_configuration);
    historyOptions.callbacks.recordsChanged = [this]() {
        QMetaObject::invokeMethod(
            this, snow_shot::runtime::trackRuntimeWork([this]() { emit captureHistoryChanged(); }),
            Qt::QueuedConnection);
    };
    historyOptions.callbacks.usageChanged = [this](const CaptureHistoryUsage& usage) {
        QMetaObject::invokeMethod(this, snow_shot::runtime::trackRuntimeWork([this, usage]() {
                                      updateHistoryUsage(usage);
                                  }),
                                  Qt::QueuedConnection);
    };
    historyOptions.callbacks.errorChanged = [this](const QString& error) {
        QMetaObject::invokeMethod(this, snow_shot::runtime::trackRuntimeWork([this, error]() {
                                      updateHistoryError(error);
                                  }),
                                  Qt::QueuedConnection);
    };
    historyOptions.callbacks.policyFinished = [this](bool success, const QString& error) {
        QMetaObject::invokeMethod(this,
                                  snow_shot::runtime::trackRuntimeWork([this, success, error]() {
                                      finishHistoryPolicy(success, error);
                                  }),
                                  Qt::QueuedConnection);
    };
    historyOptions.callbacks.clearFinished = [this](bool success, const QString& error) {
        QMetaObject::invokeMethod(this,
                                  snow_shot::runtime::trackRuntimeWork([this, success, error]() {
                                      finishHistoryClear(success, error);
                                  }),
                                  Qt::QueuedConnection);
    };
    m_captureHistory = makeCaptureHistoryRepository(effectiveDirectory, std::move(historyOptions));
    m_pinnedWindows = std::make_unique<PinnedWindowRepository>(
        effectiveDirectory, m_status.writeAvailable, options.debounceMilliseconds);
    m_pinnedWindows->setChangedCallback([this]() {
        if (m_pinnedChangeQueued.exchange(true))
            return;
        QMetaObject::invokeMethod(
            this, snow_shot::runtime::trackRuntimeWork([this]() {
                m_pinnedChangeQueued.store(false);
                if (m_status.directoryChanging || !m_initialized || !m_pinnedWindows)
                    return;
                const bool recordsChanged =
                    m_pinnedWindows->revision() != m_lastPinnedNotifiedRevision;
                const auto error = m_pinnedWindows->lastError();
                if (m_status.lastPinnedError != error) {
                    m_status.lastPinnedError = error;
                    emitStatusChanged();
                }
                if (recordsChanged) {
                    m_lastPinnedNotifiedRevision = m_pinnedWindows->revision();
                    emit pinnedWindowsChanged();
                }
            }),
            Qt::QueuedConnection);
    });
    static_cast<void>(m_pinnedWindows->setPolicy(pinnedWindowPolicy(), false));
    m_pinnedWindows->setCompressionLevel(
        m_configuration->value(QStringLiteral("pinned_history/compression_level")).toString());
    m_retentionCleanupTimer = std::make_unique<QTimer>(this);
    m_retentionCleanupTimer->setInterval(std::chrono::seconds{360});
    connect(m_retentionCleanupTimer.get(), &QTimer::timeout, this, [this] {
        requestPinnedWindowRetentionCleanup(false);
        if (m_captureHistory && !directoryChangeBlocksWork())
            m_captureHistory->requestExpiryCleanup();
    });
    m_retentionCleanupTimer->start();
    connect(
        m_configuration.get(), &ConfigurationStore::valueChanged, this,
        [this](const QString& key, const QJsonValue&) {
            if (key.startsWith(QStringLiteral("pinned_history/")) && m_pinnedWindows) {
                if (key == QStringLiteral("pinned_history/compression_level")) {
                    m_pinnedWindows->setCompressionLevel(
                        m_configuration->value(QStringLiteral("pinned_history/compression_level"))
                            .toString());
                    return;
                }
                const auto requestedPolicy = pinnedWindowPolicy();
                if (m_pinnedWindows->policy() != requestedPolicy) {
                    static_cast<void>(m_pinnedWindows->setPolicy(requestedPolicy, false));
                    requestPinnedWindowRetentionCleanup();
                }
            }
        });
    m_status.historyUsage = m_captureHistory->usage();
    m_status.lastHistoryError = m_captureHistory->lastError();

    createUsageTracker();
    m_initialized = true;

    connect(m_configuration.get(), &ConfigurationStore::errorChanged, this,
            &ApplicationStorage::updateConfigurationError);
    connect(m_configuration.get(), &ConfigurationStore::mutationRejected, this,
            [this](const QString&, const QString& error) { updateConfigurationError(error); });
    connect(m_configuration.get(), &ConfigurationStore::valueChanged, this,
            [this](const QString& key, const QJsonValue& value) {
                if (key == QStringLiteral("screenshot_selection/smart_selection")) {
                    emit smartSelectionModeChanged(smartSelectionModeFromId(value.toString()));
                }
            });
    if (QCoreApplication::instance() != nullptr) {
        // Post routines also run for hosts that return without entering exec(), before
        // Qt destroys its dispatcher. Repository consumers can still finish destruction.
        qAddPostRoutine(&ApplicationStorage::releaseApplicationResources);
        m_aboutToQuitConnection =
            connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, this, [this]() {
                // Consumers still hold repository pointers while their destructors run.
                // Keep storage initialized until its owner calls shutdown after them;
                // otherwise a settings read can reinitialize and replace those repositories.
                static_cast<void>(flushNow());
            });
    }

    qCInfo(storageLog) << "Storage initialized at" << effectiveDirectory
                       << "write available:" << m_status.writeAvailable;
    emitStatusChanged();
    requestPinnedWindowRetentionCleanup();
    // These pages now generate thumbnails only in memory. Reclaim files left by
    // older versions on the usage worker without delaying application startup.
    const auto legacyThumbnails =
        m_isolateAuxiliaryStorage ? QString() : m_status.paths.thumbnailDirectory();
    if (!legacyThumbnails.isEmpty() && !linkedPath(legacyThumbnails) &&
        QFileInfo::exists(legacyThumbnails)) {
        static_cast<void>(requestThumbnailCacheClearAsync());
    }
    if (effectiveDirectory.isEmpty()) {
        return StorageResult::failure(storageDirectoryMessages(m_status.fallbackReasons));
    }
    return StorageResult::ok();
}

void ApplicationStorage::createUsageTracker() {
    const auto generation = ++m_usageGeneration;
    StorageUsageTrackerOptions usageOptions;
    usageOptions.appDataDirectory = m_status.effectiveDirectory;
    if (!m_isolateAuxiliaryStorage) {
        if (m_status.paths.portable())
            usageOptions.deviceStateDirectory = m_status.paths.deviceStateDirectory;
        usageOptions.thumbnailCacheDirectory = m_status.paths.thumbnailDirectory();
        usageOptions.recordingTempDirectory = m_status.paths.recordingDirectory();
        usageOptions.diagnosticsDirectories =
            diagnostics::DiagnosticsService::instance().directories();
    }
    usageOptions.activeFileCutoff = QDateTime::currentDateTime();
    usageOptions.historyBytesProvider = [this]() {
        return m_captureHistory != nullptr ? m_captureHistory->usage().totalBytes : 0;
    };
    usageOptions.callbacks.usageChanged = [this, generation](const AppStorageUsage& usage) {
        QMetaObject::invokeMethod(this,
                                  snow_shot::runtime::trackRuntimeWork([this, generation, usage]() {
                                      if (generation == m_usageGeneration)
                                          updateAppUsage(usage);
                                  }),
                                  Qt::QueuedConnection);
    };
    usageOptions.callbacks.clearFinished = [this, generation](StorageCacheKind kind,
                                                              const StorageResult& result) {
        QMetaObject::invokeMethod(
            this, snow_shot::runtime::trackRuntimeWork([this, generation, kind, result]() {
                if (generation == m_usageGeneration)
                    finishCacheClear(kind, result);
            }),
            Qt::QueuedConnection);
    };
    m_usageTracker = std::make_unique<StorageUsageTracker>(std::move(usageOptions));
    m_status.appUsage = m_usageTracker->usage();
}

bool ApplicationStorage::isInitialized() const {
    return m_initialized;
}

StorageCheckpointResult ApplicationStorage::checkpoint() {
    Q_ASSERT(QThread::currentThread() == thread());
    if (directoryChangeBlocksWork() || m_checkpointInProgress || !m_initialized ||
        m_configuration == nullptr) {
        const auto unavailable =
            StorageResult::failure(QStringLiteral("Application storage is not initialized"));
        return {unavailable, unavailable, {}};
    }
    m_checkpointInProgress = true;
    auto clearCheckpoint = qScopeGuard([this] { m_checkpointInProgress = false; });
    const auto storageGeneration = m_storageGeneration;
    const auto snapshotRoot = m_status.effectiveDirectory;
    emit checkpointRequested();
    if (!m_initialized || m_configuration == nullptr || m_storageGeneration != storageGeneration ||
        m_status.effectiveDirectory != snapshotRoot) {
        const auto unavailable =
            StorageResult::failure(QStringLiteral("Application storage is not initialized"));
        return {unavailable, unavailable, {}};
    }
    StorageCheckpointResult checkpoint{StorageResult::ok(), StorageResult::ok(), {}};
    if (m_captureHistory != nullptr) {
        m_captureHistory->drain();
        checkpoint.historyError = m_captureHistory->lastError();
        updateHistoryError(checkpoint.historyError);
        updateHistoryUsage(m_captureHistory->usage());
    }
    if (m_pinnedWindows != nullptr) {
        checkpoint.pinnedWindows = m_pinnedWindows->flush();
        const auto error = checkpoint.pinnedWindows.success ? m_pinnedWindows->lastError()
                                                            : checkpoint.pinnedWindows.error;
        if (m_status.lastPinnedError != error) {
            m_status.lastPinnedError = error;
            emitStatusChanged();
        }
    }
    if (m_usageTracker != nullptr) {
        m_usageTracker->drain();
        m_status.appUsage = m_usageTracker->usage();
    }
    checkpoint.configuration = m_configuration->flushNow();
    updateConfigurationError(m_configuration->lastError());
    return checkpoint;
}

StorageResult ApplicationStorage::flushNow() {
    return checkpoint().result();
}

bool ApplicationStorage::directoryChangeBlocksWork() const {
    // Preparation closes storage admission before application suspension can reenter.
    // Restoration keeps it closed until all participants and usage state are consistent.
    return m_preparingDirectoryChange || m_status.directoryChanging || m_finishingDirectoryChange;
}

void ApplicationStorage::shutdown() {
    qRemovePostRoutine(&ApplicationStorage::releaseApplicationResources);
    disconnect(m_aboutToQuitConnection);
    m_aboutToQuitConnection = {};
    drainRuntimeWork();
    m_initialized = false;
}

void ApplicationStorage::releaseApplicationResources() {
    // Unlike explicit shutdown, application teardown must not make settings reads
    // reinitialize and replace repositories still held by consumer destructors.
    instance().drainRuntimeWork();
}

void ApplicationStorage::drainRuntimeWork() {
    // Periodic admission ends with storage, while repositories remain available to consumers.
    // An active timer must not survive until this singleton's post-application destruction.
    m_retentionCleanupTimer.reset();
    waitForDirectoryChange();
    if (!m_initialized) {
        return;
    }
    m_pinnedPreviewPool.clear();
    m_pinnedFullImagePool.clear();
    m_pinnedPreviewPool.waitForDone();
    m_pinnedFullImagePool.waitForDone();
    m_pinnedMaintenancePool.waitForDone();
    {
        std::lock_guard lock(m_pinnedMaintenanceMutex);
        m_pinnedMaintenancePending = false;
        m_pinnedMaintenanceRunning = false;
    }
    if (m_captureHistory != nullptr) {
        m_captureHistory->drain();
        m_status.lastHistoryError = m_captureHistory->lastError();
        m_status.historyUsage = m_captureHistory->usage();
    }
    if (m_configuration != nullptr) {
        static_cast<void>(m_configuration->flushNow());
        m_status.lastConfigurationError = m_configuration->lastError();
    }
    if (m_pinnedWindows != nullptr) {
        static_cast<void>(m_pinnedWindows->flush());
    }
    if (m_usageTracker != nullptr) {
        m_usageTracker->drain();
        m_status.appUsage = m_usageTracker->usage();
        m_usageTracker.reset();
    }
}

ConfigurationStore& ApplicationStorage::configuration() {
    Q_ASSERT(m_configuration != nullptr);
    return *m_configuration;
}

CaptureHistoryRepository& ApplicationStorage::captureHistory() {
    Q_ASSERT(m_captureHistory != nullptr);
    return *m_captureHistory;
}

PinnedWindowRepository& ApplicationStorage::pinnedWindows() {
    Q_ASSERT(m_pinnedWindows != nullptr);
    return *m_pinnedWindows;
}

StorageStatus ApplicationStorage::status() const {
    StorageStatus current = m_status;
    if (!current.directoryChanging)
        current.diagnostics = diagnostics::DiagnosticsService::instance().status();
    if (current.directoryChanging)
        return current;
    if (m_configuration != nullptr) {
        current.lastConfigurationError = m_configuration->lastError();
    }
    if (m_captureHistory != nullptr) {
        current.historyUsage = m_captureHistory->usage();
        current.lastHistoryError = m_captureHistory->lastError();
    }
    if (m_usageTracker != nullptr) {
        current.appUsage = m_usageTracker->usage();
    }
    return current;
}

CaptureHistoryPolicy ApplicationStorage::captureHistoryPolicy() const {
    return m_configuration != nullptr ? captureHistoryPolicyFromConfiguration(*m_configuration)
                                      : CaptureHistoryPolicy{};
}

QString ApplicationStorage::configurationDirectory() const {
    return m_status.effectiveDirectory;
}

AccountProfileIdentity ApplicationStorage::accountProfileIdentity() const {
#ifdef Q_OS_WIN
    // Only the default follows a portable installation across moves. Custom
    // profiles retain their own absolute identity, even in a portable layout.
    if (m_status.paths.portable() && m_status.paths.isDefault(m_status.effectiveDirectory))
        return {QStringLiteral("portable-default"), m_legacyPortableProfileIdentity};
#endif
    return {m_status.effectiveDirectory, {}};
}

SmartSelectionMode ApplicationStorage::smartSelectionMode() const {
    return smartSelectionModeFromId(
        (m_configuration != nullptr
             ? m_configuration->value(QStringLiteral("screenshot_selection/smart_selection"))
             : ConfigurationSchema::defaultValue(
                   QStringLiteral("screenshot_selection/smart_selection")))
            .toString());
}

bool ApplicationStorage::requestCaptureHistoryPolicy(const CaptureHistoryPolicy& policy) {
    const auto result = requestCaptureHistoryPolicyAsync(policy);
    return result.valid() &&
           (result.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready ||
            result.get().success);
}

std::shared_future<StorageResult>
ApplicationStorage::requestCaptureHistoryPolicyAsync(const CaptureHistoryPolicy& policy) {
    if (directoryChangeBlocksWork() || !m_initialized || m_configuration == nullptr ||
        m_captureHistory == nullptr || !policy.isValid()) {
        updateHistoryError(QStringLiteral("The capture-history policy is invalid"));
        return readyFuture(
            StorageResult::failure(QStringLiteral("The capture-history policy is invalid")));
    }
    const QMap<QString, QJsonValue> values = captureHistoryPolicyConfigurationValues(policy);
    if (!m_configuration->setValues(values)) {
        updateConfigurationError(m_configuration->lastError());
        return readyFuture(StorageResult::failure(m_configuration->lastError()));
    }
    m_status.historyPolicyUpdating = true;
    const auto result = m_captureHistory->updatePolicy(policy);
    if (result.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready &&
        !result.get().success) {
        m_status.historyPolicyUpdating = false;
    }
    emitStatusChanged();
    return result;
}

bool ApplicationStorage::requestSmartSelectionMode(SmartSelectionMode mode,
                                                   ConfigurationWriteOrigin origin) {
    const auto result = requestSmartSelectionModeAsync(mode, origin);
    return result.valid() && result.get().success;
}

std::shared_future<StorageResult>
ApplicationStorage::requestSmartSelectionModeAsync(SmartSelectionMode mode,
                                                   ConfigurationWriteOrigin origin) {
    if (directoryChangeBlocksWork() || !m_initialized || m_configuration == nullptr ||
        !m_status.writeAvailable) {
        return readyFuture(
            StorageResult::failure(QStringLiteral("Configuration storage is not writable")));
    }
    if (!m_configuration->setValue(QStringLiteral("screenshot_selection/smart_selection"),
                                   smartSelectionModeId(mode), origin)) {
        updateConfigurationError(m_configuration->lastError());
        return readyFuture(StorageResult::failure(m_configuration->lastError()));
    }
    return readyFuture(StorageResult::ok());
}

PinnedWindowPolicy ApplicationStorage::pinnedWindowPolicy() const {
    if (!m_configuration)
        return {};
    return {
        {m_configuration->value(QStringLiteral("pinned_history/retention_days")).toInt(7),
         m_configuration->value(QStringLiteral("pinned_history/max_entries")).toInt(100),
         m_configuration->value(QStringLiteral("pinned_history/max_disk_mib")).toInt(1024),
         m_configuration->value(QStringLiteral("pinned_history/keep_permanently")).toBool(false)},
        m_configuration->value(QStringLiteral("pinned_history/enabled")).toBool(true)};
}

bool ApplicationStorage::requestPinnedWindowPolicy(const PinnedWindowPolicy& policy) {
    if (directoryChangeBlocksWork() || !m_initialized || !m_status.writeAvailable ||
        !policy.isValid())
        return false;
    m_status.pinnedPolicyUpdating = true;
    emitStatusChanged();
    const auto result = m_configuration->setValues(
        {{QStringLiteral("pinned_history/enabled"), policy.enabled},
         {QStringLiteral("pinned_history/keep_permanently"), policy.keepPermanently},
         {QStringLiteral("pinned_history/retention_days"), policy.retentionDays},
         {QStringLiteral("pinned_history/max_entries"), policy.maxEntries},
         {QStringLiteral("pinned_history/max_disk_mib"), policy.maxDiskMiB}});
    m_status.pinnedPolicyUpdating = false;
    m_status.lastPinnedError = result ? QString() : m_configuration->lastError();
    emitStatusChanged();
    return result;
}

bool ApplicationStorage::requestPinnedWindowClear() {
    if (directoryChangeBlocksWork() || !m_initialized || !m_status.writeAvailable)
        return false;
    m_status.pinnedClearing = true;
    emitStatusChanged();
    const auto result = m_pinnedWindows->clearClosed();
    m_status.pinnedClearing = false;
    m_status.lastPinnedError = result.error;
    emitStatusChanged();
    return result.success;
}

void ApplicationStorage::requestPinnedWindowRetentionCleanup(bool restartsQuiet) {
    if (directoryChangeBlocksWork() || !m_initialized || !m_pinnedWindows)
        return;
    // Preserve requests that arrive during a sweep, including late source commits.
    {
        std::lock_guard lock(m_pinnedMaintenanceMutex);
        m_pinnedMaintenancePending = true;
        if (m_pinnedMaintenanceRunning) {
            if (restartsQuiet)
                snow_shot::runtime::RuntimeActivityTracker::shared().markActivity();
            return;
        }
        m_pinnedMaintenanceRunning = true;
    }
    auto* repository = m_pinnedWindows.get();
    m_pinnedMaintenancePool.start(snow_shot::runtime::trackRuntimeWork(
        [this, repository]() {
            snow_shot::platform::applyApplicationQoSToCurrentThread();
            for (;;) {
                {
                    std::lock_guard lock(m_pinnedMaintenanceMutex);
                    if (!m_pinnedMaintenancePending) {
                        m_pinnedMaintenanceRunning = false;
                        return;
                    }
                    m_pinnedMaintenancePending = false;
                }
                static_cast<void>(repository->enforcePolicy());
            }
        },
        restartsQuiet));
}

bool ApplicationStorage::requestCaptureHistoryClear() {
    const auto result = requestCaptureHistoryClearAsync();
    return result.valid() &&
           (result.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready ||
            result.get().success);
}

std::shared_future<StorageResult>
ApplicationStorage::requestCaptureHistoryClearAsync(std::optional<quint64> expectedRevision) {
    if (directoryChangeBlocksWork() || !m_initialized || m_captureHistory == nullptr ||
        m_status.historyClearing || !m_status.writeAvailable) {
        return readyFuture(
            StorageResult::failure(QStringLiteral("Capture-history storage is not writable")));
    }
    m_status.historyClearing = true;
    emitStatusChanged();
    const auto result = m_captureHistory->requestClear(expectedRevision);
    if (result.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready &&
        !result.get().success) {
        m_status.historyClearing = false;
        emitStatusChanged();
    }
    return result;
}

void ApplicationStorage::requestStorageUsageRefresh() {
    if (directoryChangeBlocksWork())
        return;
    refreshStorageUsage();
}

void ApplicationStorage::refreshStorageUsage() {
    if (!m_isolateAuxiliaryStorage)
        diagnostics::DiagnosticsService::instance().requestMaintenance();
    if (m_usageTracker != nullptr) {
        m_usageTracker->requestRefresh();
    }
}

void ApplicationStorage::requestStorageUsageRefreshIfStale() {
    if (directoryChangeBlocksWork())
        return;
    if (m_usageTracker != nullptr) {
        m_usageTracker->requestRefreshIfStale(kUsageRefreshStaleAfter);
    }
}

bool ApplicationStorage::requestThumbnailCacheClear() {
    const auto result = requestThumbnailCacheClearAsync();
    return result.valid() && result.get().success;
}

std::shared_future<StorageResult> ApplicationStorage::requestThumbnailCacheClearAsync() {
    if (directoryChangeBlocksWork() || !m_initialized || m_usageTracker == nullptr ||
        m_status.cacheClearing) {
        return readyFuture(StorageResult::failure(
            QStringLiteral("A cache cleanup is already running or storage is unavailable")));
    }
    m_status.cacheClearing = true;
    emitStatusChanged();
    const auto result = m_usageTracker->requestClear(StorageCacheKind::ThumbnailCache);
    if (result.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready &&
        !result.get().success) {
        m_status.cacheClearing = false;
        emitStatusChanged();
    }
    return result;
}

bool ApplicationStorage::requestRecordingTempClear() {
    const auto result = requestRecordingTempClearAsync();
    return result.valid() && result.get().success;
}

std::shared_future<StorageResult> ApplicationStorage::requestRecordingTempClearAsync() {
    if (directoryChangeBlocksWork() || !m_initialized || m_usageTracker == nullptr ||
        m_status.cacheClearing) {
        return readyFuture(StorageResult::failure(
            QStringLiteral("A cache cleanup is already running or storage is unavailable")));
    }
    m_status.cacheClearing = true;
    emitStatusChanged();
    const auto result = m_usageTracker->requestClear(StorageCacheKind::RecordingTemp);
    if (result.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready &&
        !result.get().success) {
        m_status.cacheClearing = false;
        emitStatusChanged();
    }
    return result;
}

void ApplicationStorage::updateConfigurationError(const QString& error) {
    if (m_status.lastConfigurationError == error) {
        return;
    }
    m_status.lastConfigurationError = error;
    emitStatusChanged();
}

void ApplicationStorage::updateHistoryError(const QString& error) {
    if (m_status.lastHistoryError == error) {
        return;
    }
    m_status.lastHistoryError = error;
    emitStatusChanged();
}

void ApplicationStorage::updateHistoryUsage(const CaptureHistoryUsage& usage) {
    if (m_status.historyUsage == usage) {
        return;
    }
    m_status.historyUsage = usage;
    emitStatusChanged();
}

void ApplicationStorage::updateAppUsage(const AppStorageUsage& usage) {
    if (m_status.appUsage == usage) {
        return;
    }
    m_status.appUsage = usage;
    emitStatusChanged();
}

void ApplicationStorage::finishHistoryClear(bool success, const QString& error) {
    m_status.historyClearing = false;
    m_status.lastHistoryError = success ? QString() : error;
    if (m_captureHistory != nullptr) {
        m_status.historyUsage = m_captureHistory->usage();
    }
    if (m_usageTracker != nullptr) {
        m_usageTracker->requestRefresh();
    }
    emit captureHistoryClearFinished(success, error);
    emit captureHistoryChanged();
    emitStatusChanged();
}

void ApplicationStorage::finishCacheClear(StorageCacheKind kind, const StorageResult& result) {
    qCInfo(storageLog) << "Cache clear finished, kind:" << static_cast<int>(kind)
                       << "success:" << result.success;
    if (!result.success) {
        qCWarning(storageLog) << "Cache cleanup failed:" << result.error;
    }
    m_status.cacheClearing = false;
    if (m_usageTracker != nullptr) {
        m_status.appUsage = m_usageTracker->usage();
    }
    emit cacheClearFinished(kind, result.success);
    emitStatusChanged();
}

void ApplicationStorage::finishHistoryPolicy(bool success, const QString& error) {
    m_status.historyPolicyUpdating = false;
    if (!success) {
        updateHistoryError(error);
    }
    emitStatusChanged();
}

void ApplicationStorage::emitStatusChanged() {
    emit storageStatusChanged(status());
}
void ApplicationStorage::setDirectoryChangeHooks(std::function<StorageResult()> suspend,
                                                 std::function<void(const QString&)> resume,
                                                 std::function<void()> drain,
                                                 DirectoryChangeExecutor executor) {
    Q_ASSERT(!m_directoryChange && !m_preparingDirectoryChange && !m_finishingDirectoryChange);
    m_suspendForDirectoryChange = std::move(suspend);
    m_drainForDirectoryChange = std::move(drain);
    m_resumeAfterDirectoryChange = std::move(resume);
    m_directoryChangeExecutor = std::move(executor);
}

StorageResult ApplicationStorage::requestDirectoryChange(const QString& directory, bool migrate) {
#ifndef Q_OS_WIN
    Q_UNUSED(directory);
    Q_UNUSED(migrate);
    return StorageResult::failure(tr("Custom storage directories are only supported on Windows"));
#else
    const auto storageAvailable = [this] {
        return m_initialized && m_status.writeAvailable && !m_status.directoryChanging &&
               !m_status.historyClearing && !m_status.cacheClearing && !m_status.pinnedClearing &&
               !m_status.historyPolicyUpdating && !m_status.pinnedPolicyUpdating;
    };
    if (m_preparingDirectoryChange || m_finishingDirectoryChange || m_checkpointInProgress ||
        !storageAvailable())
        return StorageResult::failure(
            tr("Storage is busy or unavailable. Try again when current operations finish"));
    const QString destination = QDir::cleanPath(QDir::fromNativeSeparators(directory.trimmed()));
    const auto validation = m_status.validateDirectoryChange(destination);
    if (!validation.success)
        return validation;
    // Reserve this admission before external suspension callbacks can reenter. Keep public
    // directoryChanging false until application admission has inspected its own policy.
    m_preparingDirectoryChange = true;
    auto clearPreparing = qScopeGuard([this] { m_preparingDirectoryChange = false; });
    auto operation = std::make_unique<DirectoryChange>();
    operation->before = status();
    operation->destination = m_status.resetsUnavailableDirectory(destination)
                                 ? m_status.effectiveDirectory
                                 : destination;
    operation->poll = std::make_unique<QTimer>(this);
    operation->poll->setInterval(25);
    connect(operation->poll.get(), &QTimer::timeout, this, [this] {
        if (m_directoryChange->worker.wait_for(std::chrono::milliseconds(0)) ==
            std::future_status::ready)
            finishDirectoryChange();
    });
    const StorageStatus before = operation->before;
    const auto diagnosticOptions = m_isolateAuxiliaryStorage
                                       ? diagnostics::DiagnosticsOptions{}
                                       : diagnostics::DiagnosticsService::instance().options();
    const auto storageGeneration = m_storageGeneration;
    if (m_suspendForDirectoryChange) {
        const auto suspended = m_suspendForDirectoryChange();
        if (!suspended.success)
            return suspended;
    }
    // External suspension may run nested lifecycle code. Revalidate the live state before
    // committing to these repositories; never overwrite a changed root with the old snapshot.
    if (!storageAvailable() || m_storageGeneration != storageGeneration ||
        m_status.effectiveDirectory != before.effectiveDirectory) {
        if (m_suspendForDirectoryChange && m_resumeAfterDirectoryChange)
            m_resumeAfterDirectoryChange(m_status.effectiveDirectory);
        return StorageResult::failure(
            tr("Storage is busy or unavailable. Try again when current operations finish"));
    }
    m_status = before;
    m_status.directoryChanging = true;
    m_status.writeAvailable = false;
    m_configuration->suspendWrites(true);
    m_captureHistory->suspendWrites(true);
    auto* active = operation.get();
    m_directoryChange = std::move(operation);
    auto work = [this, before, destination = active->destination, migrate, diagnosticOptions,
                 active] {
        bool loggingPaused = false;
        auto resumeLogging = [&] {
            if (!loggingPaused)
                return;
            loggingPaused = false;
            auto next = diagnosticOptions;
            if (active->outcome && active->outcome->success) {
                const QString oldRoot = QDir::cleanPath(before.effectiveDirectory) + u'/';
                for (auto& path : next.directories) {
                    if (QDir::cleanPath(path).startsWith(oldRoot, Qt::CaseInsensitive))
                        path =
                            QDir(destination)
                                .filePath(QDir(before.effectiveDirectory).relativeFilePath(path));
                }
            }
            if (!diagnostics::DiagnosticsService::instance().initialize(next)) {
                if (!active->outcome)
                    active->outcome = StorageDirectoryChangeResult{};
                active->outcome->warning += tr("File logging could not be restarted");
            }
        };
        try {
            snow_shot::platform::applyApplicationQoSToCurrentThread();
            StorageDirectoryChangeResult outcome;
            if (m_drainForDirectoryChange)
                m_drainForDirectoryChange();
            m_pinnedPreviewPool.waitForDone();
            m_pinnedFullImagePool.waitForDone();
            m_pinnedMaintenancePool.waitForDone();
            m_pinnedWindows->suspendWrites(true);
            m_captureHistory->drain();
            if (m_usageTracker)
                m_usageTracker->drain();
            auto flush = m_configuration->flushNow();
            if (flush.success)
                flush = m_pinnedWindows->flush();
            if (!flush.success)
                return StorageDirectoryChangeResult{false, flush.error, {}};
            StorageDirectoryChangeOptions options;
            options.source = before.effectiveDirectory;
            options.destination = destination;
            options.paths = before.paths;
            options.unavailableSelector = before.unavailableSelector;
            options.migrate = migrate;
            if (before.resetsUnavailableDirectory(destination)) {
                active->outcome = changeStorageDirectory(options);
                return *active->outcome;
            }
            auto& diagnostics = diagnostics::DiagnosticsService::instance();
            const bool hadDiagnostics = !diagnosticOptions.directories.isEmpty();
            // Standalone logs stay with the startup-selected crash database for this process.
            // The next startup resolves the newly selected data directory for both kinds of log.
            const bool fixedDiagnostics = !before.paths.packaged();
            const QString captureDatabase = diagnostics.crashCaptureDirectory();
            if (hadDiagnostics && !fixedDiagnostics) {
                diagnostics.shutdown();
                loggingPaused = true;
            }
            std::unique_ptr<PinnedWindowRepository> prepared;
            bool exchanged = false;
            QSet<QString> expectedPins;
            for (const auto& pin : m_pinnedWindows->summaries()) {
                if (migrate || !pin.ignored)
                    expectedPins.insert(pin.id);
            }
            // The native handler keeps writing to its process-lifetime database even
            // while the log writer is stopped. Never copy or remove that live database.
            options.includePath = [expectedPins, migrate, source = before.effectiveDirectory,
                                   captureDatabase, fixedDiagnostics](const QString& path) {
                if (fixedDiagnostics && (path == u"logs" || path.startsWith(u"logs/")))
                    return false;
                const QString absolute = QDir::cleanPath(QDir(source).filePath(path));
                if (!captureDatabase.isEmpty() &&
                    (absolute.compare(captureDatabase, Qt::CaseInsensitive) == 0 ||
                     absolute.startsWith(captureDatabase + u'/', Qt::CaseInsensitive)))
                    return false;
                const QString prefix = QStringLiteral("pinned_windows_v2/pins/");
                return migrate || !path.startsWith(prefix) ||
                       expectedPins.contains(path.mid(prefix.size()).section(u'/', 0, 0));
            };
            options.preparedFiles = {QStringLiteral("pinned_windows_v2/index.json")};
            options.progress = [this, mailbox = active->progress](const auto& progress) {
                if (!mailbox->publish(progress))
                    return;
                QMetaObject::invokeMethod(this,
                                          snow_shot::runtime::trackRuntimeWork([this, mailbox] {
                                              if (const auto latest = mailbox->take())
                                                  emit directoryChangeProgress(*latest);
                                          }),
                                          Qt::QueuedConnection);
            };
            options.prepare = [&](const QString& root) {
                prepared = std::make_unique<PinnedWindowRepository>(root, true, 60000);
                if (!prepared->lastError().isEmpty())
                    return StorageResult::failure(prepared->lastError());
                if (!migrate) {
                    const auto cleared = prepared->clearClosed();
                    if (!cleared.success)
                        return cleared;
                }
                QSet<QString> actualPins;
                for (const auto& pin : prepared->summaries())
                    actualPins.insert(pin.id);
                if (actualPins != expectedPins)
                    return StorageResult::failure(
                        tr("Some pinned windows could not be prepared in the new directory"));
                return prepared->flush();
            };
            options.activate = [&](const QString& root) {
                const auto history = m_captureHistory->relocate(root);
                if (!history.success)
                    return history;
                m_pinnedWindows->exchangeStorage(*prepared);
                exchanged = true;
                m_configuration->relocate(root);
                return StorageResult::ok();
            };
            options.rollback = [&] {
                m_configuration->relocate(before.effectiveDirectory);
                static_cast<void>(m_captureHistory->relocate(before.effectiveDirectory));
                if (exchanged) {
                    m_pinnedWindows->exchangeStorage(*prepared);
                    exchanged = false;
                }
                prepared.reset();
            };
            outcome = changeStorageDirectory(options);
            active->outcome = outcome;
            prepared.reset();
            resumeLogging();
            return *active->outcome;
        } catch (...) {
            try {
                resumeLogging();
            } catch (...) {
                // Logging is best effort; storage outcome and producer restoration remain valid.
            }
            const auto error = QCoreApplication::translate(
                "StorageDirectoryChange", "Could not change the storage directory");
            auto outcome = active->outcome.value_or(StorageDirectoryChangeResult{});
            if (outcome.success)
                outcome.warning +=
                    (outcome.warning.isEmpty() ? QString() : QStringLiteral("\n")) + error;
            else
                outcome.error = error;
            active->outcome = outcome;
            return outcome;
        }
    };
    try {
        auto trackedWork = snow_shot::runtime::trackRuntimeWork(std::move(work));
        active->worker = m_directoryChangeExecutor
                             ? m_directoryChangeExecutor(std::move(trackedWork))
                             : std::async(std::launch::async, std::move(trackedWork));
        if (!active->worker.valid())
            throw std::future_error(std::future_errc::no_state);
    } catch (...) {
        m_preparingDirectoryChange = false;
        clearPreparing.dismiss();
        finishDirectoryChange();
        return StorageResult::failure(QCoreApplication::translate(
            "StorageDirectoryChange", "Could not change the storage directory"));
    }
    m_preparingDirectoryChange = false;
    clearPreparing.dismiss();
    active->poll->start();
    // A listener may synchronously shut storage down or replace its repositories. Publish
    // the busy snapshot only after teardown can join this operation's valid worker. Nothing
    // below this callback may use the operation or the repositories it originally borrowed.
    emitStatusChanged();
    return StorageResult::ok();
#endif
}

void ApplicationStorage::finishDirectoryChange() {
    Q_ASSERT(QThread::currentThread() == thread());
    m_finishingDirectoryChange = true;
    auto clearFinishing = qScopeGuard([this] { m_finishingDirectoryChange = false; });
    auto operation = std::move(m_directoryChange);
    operation->poll->stop();
    operation->poll.release()->deleteLater();
    auto result = operation->outcome.value_or(StorageDirectoryChangeResult{});
    try {
        if (operation->worker.valid())
            result = operation->worker.get();
        else
            throw std::future_error(std::future_errc::no_state);
    } catch (...) {
        const auto error = QCoreApplication::translate("StorageDirectoryChange",
                                                       "Could not change the storage directory");
        if (result.success)
            result.warning += (result.warning.isEmpty() ? QString() : QStringLiteral("\n")) + error;
        else
            result.error = error;
    }
    // The executor is finished. Retire its pending callback before restoration can start
    // a new operation, and publish its last snapshot before the completion notification.
    const auto finalProgress = operation->progress->close();
    m_status = operation->before;
    if (result.success) {
        m_status.requestedDirectory = operation->destination;
        m_status.effectiveDirectory = operation->destination;
        m_status.effectiveMode = selectedMode(m_status.paths, operation->destination);
        m_status.unavailableSelector = {};
        m_status.fallbackReasons.clear();
        if (m_status.paths.fallbackIssue != StorageDirectoryIssue::None)
            m_status.fallbackReasons.append(m_status.paths.fallbackIssue);
    }
    m_configuration->suspendWrites(false);
    m_captureHistory->suspendWrites(false);
    m_pinnedWindows->suspendWrites(false);
    if (m_resumeAfterDirectoryChange)
        m_resumeAfterDirectoryChange(m_status.effectiveDirectory);
    m_usageTracker.reset();
    createUsageTracker();
    emit captureHistoryChanged();
    emit pinnedWindowsChanged();
    emitStatusChanged();
    refreshStorageUsage();
    if (finalProgress)
        emit directoryChangeProgress(*finalProgress);
    // Resume/status callbacks may run nested application code while the old operation still
    // updates shared state. Only the final notification is safe for chaining another move.
    m_finishingDirectoryChange = false;
    clearFinishing.dismiss();
    emit directoryChangeFinished(result);
}

void ApplicationStorage::waitForDirectoryChange() {
    if (m_directoryChange) {
        // Idle singleton teardown may run after QApplication has destroyed its QThread.
        Q_ASSERT(QThread::currentThread() == thread());
        m_directoryChange->worker.wait();
        finishDirectoryChange();
    }
}

} // namespace snow_shot::storage
