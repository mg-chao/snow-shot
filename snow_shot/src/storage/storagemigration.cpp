// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/storage/storagemigration.h"
#include "storagedirectoryutils_p.h"
#include <QFile>
#include <QSaveFile>

namespace snow_shot::storage::migration {
namespace {
QString importFlag(const QString& destination) {
    return destination + QStringLiteral(".imported");
}

bool validImportTarget(const QString& destination) {
    if (!validStorageFile(destination))
        return false;
    // The flag shares the validated parent. A redirected flag must neither
    // suppress an import nor receive a sign-out marker.
    const QFileInfo flag(importFlag(destination));
    return !storageLink(flag) && (!flag.exists() || flag.isFile());
}
} // namespace

bool importPersistentFile(const QString& source, const QString& destination,
                          const std::function<void(QByteArray&)>& upgrade) {
    if (!QDir::isAbsolutePath(source) || source == destination ||
        !QDir::isAbsolutePath(destination) || linkedPath(destination))
        return false;
    const QFileInfo flag(importFlag(destination));
    if (!storageLink(flag) && flag.isFile())
        return validStorageFile(destination);
    if (!QFileInfo(destination).isFile()) {
        if (!validStorageFile(source))
            return false;
        if (!QFileInfo::exists(source))
            return validImportTarget(destination);
        QFile input(source);
        constexpr qint64 limit = 8 * 1024 * 1024;
        if (!input.open(QIODevice::ReadOnly) || input.size() <= 0 || input.size() > limit)
            return false;
        auto bytes = input.read(limit + 1);
        if (input.error() != QFile::NoError || bytes.size() > limit || bytes.size() != input.size())
            return false;
        if (upgrade)
            upgrade(bytes);
        if (!validImportTarget(destination) ||
            !QDir().mkpath(QFileInfo(destination).absolutePath()))
            return false;
        QSaveFile file(destination);
        if (!file.open(QIODevice::WriteOnly) ||
            !file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner) ||
            file.write(bytes) != bytes.size() || !file.commit())
            return false;
    }
    return completePersistentImport(destination);
}

bool completePersistentImport(const QString& destination) {
    if (!validImportTarget(destination))
        return false;
    const auto done = importFlag(destination);
    if (QFileInfo::exists(done))
        return true;
    if (!QDir().mkpath(QFileInfo(destination).absolutePath()))
        return false;
    QSaveFile flag(done);
    return flag.open(QIODevice::WriteOnly) && flag.write("1", 1) == 1 && flag.commit();
}

bool importAccount(const StorageLayout& paths, const QString& legacyFile, const QString& file) {
    const auto directory = paths.accountDirectory();
    if (directory.isEmpty() || linkedPath(directory))
        return false;
    const auto target = QDir(directory).filePath(file);
    // An existing portable record takes priority over the prior system record.
    const auto previous = QDir(directory).filePath(legacyFile);
    if (previous != target && QFileInfo::exists(previous))
        return importPersistentFile(previous, target);
    if (paths.legacyLocalData.isEmpty())
        return true;
    const auto source =
        QDir(paths.legacyLocalData).filePath(QStringLiteral("account-secrets/") + legacyFile);
    return source == target || importPersistentFile(source, target);
}

bool importDevicePreferences(const StorageLayout& paths) {
    if (!paths.portable() || paths.localData.isEmpty())
        return true;
    const QDir previous(QDir(paths.localData).filePath(kDeviceStateDirectory));
    bool success = true;
    for (const auto name : {kScrollingInterfaceAcknowledgment, kGlobalShortcutInfoDismissed}) {
        if (!importPersistentFile(previous.filePath(name),
                                  QDir(paths.deviceStateDirectory).filePath(name)))
            success = false;
    }
    return success;
}

bool importStartupJournal(const StorageLayout& paths, const QString& name) {
    return !paths.portable() || paths.localData.isEmpty() ||
           importPersistentFile(QDir(paths.localData).filePath(name), paths.startupJournal(name));
}

bool importUpdateState(const StorageLayout& paths) {
    if (!paths.portable() || paths.systemCache.isEmpty())
        return true;
    const auto name = QStringLiteral("state.json");
    const auto root = QFileInfo(paths.executableDirectory).dir().absolutePath();
    return importPersistentFile(QDir(paths.previousUpdateCache()).filePath(name),
                                QDir(paths.updateCache(root)).filePath(name));
}
} // namespace snow_shot::storage::migration
