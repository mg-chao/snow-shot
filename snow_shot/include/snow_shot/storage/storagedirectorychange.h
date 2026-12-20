#ifndef SNOW_SHOT_STORAGE_STORAGEDIRECTORYCHANGE_H
#define SNOW_SHOT_STORAGE_STORAGEDIRECTORYCHANGE_H

#include "snow_shot/storage/storageresult.h"
#include <QStringList>
#include <QMetaType>
#include <functional>

namespace snow_shot::storage {
// These paths stay fixed when the active data directory changes.
struct StorageDirectoryPaths {
    QString defaultDirectory;
    QString executableDirectory;
    QString deviceStateDirectory;

    bool operator==(const StorageDirectoryPaths&) const = default;
    [[nodiscard]] bool isDefault(const QString& directory) const;
    [[nodiscard]] StorageResult validateChange(const QString& source,
                                               const QString& destination) const;
};

struct StorageDirectoryProgress {
    enum class Stage { Preparing, Copying, Verifying, Switching, Cleaning };
    Stage stage = Stage::Preparing;
    QString category;
    qint64 completed = 0;
    qint64 total = 0;
};
struct StorageDirectoryChangeResult {
    bool success = false;
    QString error;
    QString warning;
};

// The caller suspends producers and drains repositories before running this transaction.
// Hooks run on the transaction worker. Activation must preserve repository identities.
// Hook exceptions before selector commit roll back; exceptions after commit retain the new
// root and report success with a warning. Rollback must restore runtime state and not throw.
struct StorageDirectoryChangeOptions {
    QString source;
    QString destination;
    StorageDirectoryPaths paths;
    bool migrate = true;
    QStringList preparedFiles;
    std::function<bool(const QString&)> includePath;
    std::function<void(const StorageDirectoryProgress&)> progress;
    std::function<StorageResult(const QString&)> prepare;
    std::function<StorageResult(const QString&)> activate;
    std::function<void()> rollback;
    // Deterministic fault injection for transaction tests; empty in production.
    std::function<StorageResult(const QString&)> checkpoint;
};

QString storageBootstrapPath(const QString& directory, const QString& executableDirectory);
QString savedStorageDirectory(const QString& directory, const QString& executableDirectory,
                              QString* recoveryWarning = nullptr);
StorageDirectoryChangeResult changeStorageDirectory(const StorageDirectoryChangeOptions& options);
} // namespace snow_shot::storage
Q_DECLARE_METATYPE(snow_shot::storage::StorageDirectoryProgress)
Q_DECLARE_METATYPE(snow_shot::storage::StorageDirectoryChangeResult)
#endif
