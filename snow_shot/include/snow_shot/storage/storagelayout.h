// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/storage/storageresult.h"
#include <QJsonObject>

namespace snow_shot::storage {

enum class StorageLocation { System, Portable, Package };

// Layout resolution can precede QApplication and the installation of translators.
enum class StorageDirectoryIssue {
    None,
    EmptyPath,
    CreationFailed,
    NotWritable,
    LinkedPath,
    InvalidSelection,
    SelectionWriteFailed,
    InterruptedMigration,
};

[[nodiscard]] QString storageDirectoryMessage(StorageDirectoryIssue issue);
[[nodiscard]] QString storageDirectoryMessages(const QList<StorageDirectoryIssue>& issues);

// Immutable for a launch. The selected profile can be relocated independently.
struct StorageLayout {
    StorageLocation location = StorageLocation::System;
    QString executableDirectory;
    QString defaultDirectory;
    QString deviceStateDirectory;
    QString runtimeDirectory;
    QString mcp;
    QString cache;
    QString temporary;

    // Keep both names even on fallback. A legacy selector can name either
    // the marker's junction or its physical target.
    QString requestedPortable;
    QString resolvedPortable;
    StorageDirectoryIssue fallbackIssue = StorageDirectoryIssue::None;
    // Standalone Windows releases predating portable locks use this runtime directory.
    QString previousRuntimeDirectory;
    // The old platform locations are still needed for per-record upgrades.
    QString systemData;
    QString localData;
    QString systemCache;
    QString legacyLocalData;

    bool operator==(const StorageLayout&) const = default;
    [[nodiscard]] bool portable() const {
        return location == StorageLocation::Portable;
    }
    [[nodiscard]] bool packaged() const {
        return location == StorageLocation::Package;
    }
    [[nodiscard]] const QString& selectorDirectory() const {
        return portable() ? deviceStateDirectory : defaultDirectory;
    }
    [[nodiscard]] QString selectorPath() const;

    [[nodiscard]] QString accountDirectory() const;
    [[nodiscard]] QString clipboardDirectory() const;
    [[nodiscard]] QString thumbnailDirectory() const;
    [[nodiscard]] QString recordingDirectory() const;
    [[nodiscard]] QString startupJournal(const QString& fileName) const;
    [[nodiscard]] QString updateCache(const QString& installationRoot) const;
    [[nodiscard]] QString previousUpdateCache() const;
    [[nodiscard]] QString prepareTemporaryDirectory() const;
    [[nodiscard]] bool isDefault(const QString& directory) const;
    [[nodiscard]] bool matchesPortableRoot(const QString& directory) const;
    [[nodiscard]] StorageResult validateChange(const QString& source, const QString& destination,
                                               const QJsonObject& unavailableSelector = {}) const;
};
} // namespace snow_shot::storage
