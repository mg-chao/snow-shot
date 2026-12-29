// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "snow_shot/storage/storagelayout.h"
#include <functional>

namespace snow_shot::storage::migration {
// Only read the record belonging to this installation or profile. Completion
// survives deletion of the destination, including an explicit sign-out.
// The upgrade receives the validated source before any publication attempt so
// startup can retain the same selection in memory if the destination is blocked.
[[nodiscard]] bool importPersistentFile(const QString& source, const QString& destination,
                                        const std::function<void(QByteArray&)>& upgrade = {});
[[nodiscard]] bool completePersistentImport(const QString& destination);
[[nodiscard]] bool importAccount(const StorageLayout& paths, const QString& legacyFile,
                                 const QString& file);
[[nodiscard]] bool importDevicePreferences(const StorageLayout& paths);
[[nodiscard]] bool importStartupJournal(const StorageLayout& paths, const QString& name);
[[nodiscard]] bool importUpdateState(const StorageLayout& paths);
} // namespace snow_shot::storage::migration
