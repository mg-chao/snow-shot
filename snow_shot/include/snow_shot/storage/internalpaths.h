// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/app/distribution.h"
#include "snow_shot/app/edition.h"
#include "snow_shot/storage/storagelayout.h"
#include <QTemporaryDir>

namespace snow_shot::storage {

// Keep edition defaults at the caller. The Qt Core library is shared by Full and Mini.
struct PathInputs {
    QString executableDirectory{};
    QString appDataDirectory{};
    QString markerName = app::edition::portableMarkerName();
    QString registryName = app::edition::registryName();
    bool packaged = app::distribution::isStoreManaged();
    QString packageDirectory = packaged ? app::distribution::writableDataDirectory() : QString();
    QString legacyLocalData{};
};

// Probing an existing selection must never create a missing profile.
[[nodiscard]] bool canWriteExistingDirectory(const QString& path);
[[nodiscard]] StorageDirectoryIssue ensureWritableDirectory(const QString& path);
[[nodiscard]] StorageLayout platformStorageLayout(const PathInputs& inputs = {});
// Inspection reads the marker only. Preparation probes the requested locations and
// selects one complete layout, including the system fallback if required.
[[nodiscard]] StorageLayout inspectStorageLayout(const PathInputs& inputs = {});
[[nodiscard]] StorageLayout prepareStorageLayout(StorageLayout paths);
// Set the process inputs once at startup. The first storageLayout() call resolves and
// prepares the layout, so forwarding to a running instance can skip all profile I/O.
void initializeStorageLayout(const PathInputs& inputs = {});
[[nodiscard]] const StorageLayout& storageLayout();
// Startup health checks run without inspecting the installation or its user profile.
[[nodiscard]] QTemporaryDir createIsolatedStorageRoot();
[[nodiscard]] QString temporaryTemplate(const QString& name);
[[nodiscard]] QString mcpDescriptorPath(const QString& productId);
} // namespace snow_shot::storage
