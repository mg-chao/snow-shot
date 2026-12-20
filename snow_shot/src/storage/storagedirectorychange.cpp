#include "snow_shot/storage/storagedirectorychange.h"
#include "snow_shot/app/distribution.h"
#include "storagedirectoryutils_p.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QSaveFile>
#include <QStorageInfo>
#include <QTemporaryFile>
#include <algorithm>

namespace snow_shot::storage {
namespace {
constexpr auto kStorageEntries =
    QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System;

QString message(const char* text) {
    return QCoreApplication::translate("StorageDirectoryChange", text);
}
QString exceptionMessage() {
    return message(
        QT_TRANSLATE_NOOP("StorageDirectoryChange", "Could not change the storage directory"));
}
StorageResult tryLockMigration(QLockFile& lock) {
    if (lock.tryLock(0))
        return StorageResult::ok();
    return StorageResult::failure(message(
        QT_TRANSLATE_NOOP("StorageDirectoryChange", "Another storage migration is in progress")));
}
QString normalized(const QString& path) {
    return QDir::cleanPath(QDir::fromNativeSeparators(path)).toCaseFolded();
}
QString resolvedPath(QString path) {
    path = QDir::cleanPath(QDir::fromNativeSeparators(path));
    QStringList suffix;
    for (;;) {
        const QFileInfo info(path);
        const auto canonical = info.canonicalFilePath();
        if (!canonical.isEmpty())
            return QDir::cleanPath(canonical + u'/' + suffix.join(u'/'));
        const auto parent = info.absolutePath();
        if (normalized(parent) == normalized(path))
            return QDir::cleanPath(path + u'/' + suffix.join(u'/'));
        suffix.prepend(info.fileName());
        path = parent;
    }
}
bool contains(const QString& parent, const QString& child) {
    const auto root = normalized(parent);
    const auto path = normalized(child);
    return path == root || path.startsWith(root.endsWith(u'/') ? root : root + u'/');
}
bool linkedPath(QString path) {
    for (;;) {
        const QFileInfo info(path);
        if (storageLink(info))
            return true;
        const QString parent = info.absolutePath();
        if (normalized(parent) == normalized(path))
            return false;
        path = parent;
    }
}
StorageResult writeObject(const QString& path, const QJsonObject& object) {
    QSaveFile file(path);
    const auto bytes = QJsonDocument(object).toJson();
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
        return StorageResult::failure(message(QT_TRANSLATE_NOOP(
            "StorageDirectoryChange", "Could not save the storage directory selection")));
    return StorageResult::ok();
}
QJsonObject readObject(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object()
                                          : QJsonObject();
}
QByteArray digest(const QString& path) {
    QFile file(path);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!file.open(QIODevice::ReadOnly) || !hash.addData(&file) || file.error() != QFile::NoError)
        return {};
    return hash.result();
}
struct Entry {
    QString relative;
    qint64 size = 0;
    QByteArray hash;
};
QString category(const QString& path) {
    if (path.startsWith(u"capture_history/"))
        return QStringLiteral("history");
    if (path.startsWith(u"pinned_windows_v2/"))
        return QStringLiteral("pinned");
    if (path.startsWith(u"assets/"))
        return QStringLiteral("ocr");
    if (path.startsWith(u"logs/"))
        return QStringLiteral("logs");
    return QStringLiteral("other");
}
// In Store builds these paths belong to the package's LocalState even when the
// repositories are elsewhere. Neither direction of a move may replace them.
bool isPackageState(const QFileInfo& entry) {
    const auto name = entry.fileName().toCaseFolded();
    const bool runtimeDirectory = (name == u"cache" || name == u"mcp") && entry.isDir();
    const bool shellPreference = name == u"context-menu-enabled" && entry.isFile();
    return (runtimeDirectory || shellPreference) && app::distribution::isStoreManaged();
}

bool isDiagnosticsDirectory(const QFileInfo& entry) {
    return entry.fileName().compare(u"logs", Qt::CaseInsensitive) == 0 && entry.isDir();
}

bool retainAtSource(const StorageDirectoryChangeOptions& options, const QFileInfo& entry) {
    const auto name = entry.fileName();
    if (name.startsWith(u".snow-shot-storage-", Qt::CaseInsensitive) ||
        name.compare(kDeviceStateDirectory, Qt::CaseInsensitive) == 0)
        return true;
    if (isPackageState(entry) &&
        (options.paths.isDefault(options.source) || options.paths.isDefault(options.destination)))
        return true;
    // Never merge into or roll back over the default directory's live diagnostics.
    return isDiagnosticsDirectory(entry) && options.paths.isDefault(options.destination) &&
           QFileInfo::exists(QDir(options.destination).filePath(name));
}

StorageResult inventory(const StorageDirectoryChangeOptions& options, const QString& relative,
                        QVector<Entry>& entries, QStringList& directories) {
    const auto children =
        QDir(QDir(options.source).filePath(relative)).entryInfoList(kStorageEntries, QDir::Name);
    for (const auto& child : children) {
        const QString name =
            relative.isEmpty() ? child.fileName() : relative + u'/' + child.fileName();
        if (relative.isEmpty()) {
            if (retainAtSource(options, child))
                continue;
            if (!options.migrate && name != u"config.json" && name != u"pinned_windows_v2")
                continue;
        }
        if (options.includePath && !options.includePath(name))
            continue;
        if (storageLink(child) || (!child.isDir() && !child.isFile()))
            return StorageResult::failure(
                message(QT_TRANSLATE_NOOP("StorageDirectoryChange",
                                          "Storage contains a link or unsupported file: %1"))
                    .arg(child.absoluteFilePath()));
        if (child.isDir()) {
            directories.append(name);
            const auto result = inventory(options, name, entries, directories);
            if (!result.success)
                return result;
        } else {
            entries.append({name, child.size(), {}});
        }
    }
    return StorageResult::ok();
}
} // namespace

QString storageBootstrapPath(const QString& directory, const QString& executableDirectory) {
    const auto identity = app::distribution::isStoreManaged()
                              ? app::distribution::installationIdentity()
                              : normalized(executableDirectory);
    const auto key =
        QCryptographicHash::hash(identity.toUtf8(), QCryptographicHash::Sha256).toHex();
    return QDir(directory).filePath(
        QStringLiteral(".snow-shot-storage-%1.json").arg(QString::fromLatin1(key)));
}

QString savedStorageDirectory(const QString& directory, const QString& executableDirectory,
                              QString* recoveryWarning) {
    const auto path = storageBootstrapPath(directory, executableDirectory);
    const auto object = readObject(path);
    if (recoveryWarning && object.contains(QStringLiteral("transaction")))
        *recoveryWarning = message(
            QT_TRANSLATE_NOOP("StorageDirectoryChange",
                              "An interrupted storage migration was detected. The last committed "
                              "directory is in use; remaining copies have been preserved"));
    if (recoveryWarning && QFileInfo::exists(path) && object.isEmpty())
        *recoveryWarning = message(QT_TRANSLATE_NOOP(
            "StorageDirectoryChange", "The saved storage directory selection could not be read"));
    const QString selected = object.value(QStringLiteral("directory")).toString();
    return QDir::isAbsolutePath(selected) ? selected : QString();
}

bool StorageDirectoryPaths::isDefault(const QString& directory) const {
    return !defaultDirectory.isEmpty() && normalized(directory) == normalized(defaultDirectory);
}

namespace {
StorageResult validateContents(const StorageDirectoryPaths& paths, const QString& source,
                               const QString& destination, const QLockFile* lock = nullptr) {
    const QFileInfo target(destination);
    if (!target.exists())
        return StorageResult::ok();
    const auto nonEmpty = [] {
        return StorageResult::failure(message(
            QT_TRANSLATE_NOOP("StorageDirectoryChange", "Choose a new or empty directory")));
    };
    if (!target.isDir())
        return nonEmpty();
    const QDir directory(destination);
    if (!paths.isDefault(destination))
        return directory.isEmpty(kStorageEntries) ? StorageResult::ok() : nonEmpty();

    const auto bootstrap =
        normalized(storageBootstrapPath(paths.defaultDirectory, paths.executableDirectory));
    const auto deviceState = normalized(paths.deviceStateDirectory);
    for (const auto& child : directory.entryInfoList(kStorageEntries)) {
        if (storageLink(child))
            return StorageResult::failure(
                message(QT_TRANSLATE_NOOP("StorageDirectoryChange",
                                          "Storage contains a link or unsupported file: %1"))
                    .arg(child.absoluteFilePath()));
        const auto path = normalized(child.absoluteFilePath());
        if (child.isFile() && path == bootstrap) {
            QString warning;
            const auto saved =
                savedStorageDirectory(paths.defaultDirectory, paths.executableDirectory, &warning);
            if (!warning.isEmpty())
                return StorageResult::failure(warning);
            if (saved.isEmpty() || normalized(saved) != normalized(source))
                return StorageResult::failure(message(QT_TRANSLATE_NOOP(
                    "StorageDirectoryChange",
                    "The saved storage directory does not match the current directory")));
            continue;
        }
        if (child.isFile() && path == bootstrap + u".lock") {
            if (lock && lock->isLocked())
                continue;
            // Let Qt reclaim an abandoned lock. This probe ends before confirmation or
            // inventory, so the worker must acquire the lock again before journaling.
            QLockFile probe(child.absoluteFilePath());
            const auto result = tryLockMigration(probe);
            if (!result.success)
                return result;
            continue;
        }
        if (isPackageState(child) || isDiagnosticsDirectory(child) ||
            (child.isDir() && path == deviceState))
            continue;
        return StorageResult::failure(
            message(QT_TRANSLATE_NOOP("StorageDirectoryChange",
                                      "The default directory already contains %1. Snow Shot cannot "
                                      "merge existing data"))
                .arg(child.fileName()));
    }
    return StorageResult::ok();
}
} // namespace

StorageResult StorageDirectoryPaths::validateChange(const QString& source,
                                                    const QString& destination) const {
    if (destination.trimmed().isEmpty() || !QDir::isAbsolutePath(destination) || source.isEmpty() ||
        !QDir::isAbsolutePath(source))
        return StorageResult::failure(message(QT_TRANSLATE_NOOP(
            "StorageDirectoryChange", "Choose an absolute storage directory path")));
#ifdef Q_OS_WIN
    const auto windowsPath = QDir::fromNativeSeparators(destination);
    const bool drivePath = windowsPath.size() >= 3 && windowsPath.at(0).isLetter() &&
                           windowsPath.at(1) == u':' && windowsPath.at(2) == u'/';
    const bool networkPath = windowsPath.startsWith(u"//") && !windowsPath.startsWith(u"//?/") &&
                             !windowsPath.startsWith(u"//./");
    if (!drivePath && !networkPath)
        return StorageResult::failure(message(QT_TRANSLATE_NOOP(
            "StorageDirectoryChange", "Choose an absolute storage directory path")));
#endif
    const auto components = QDir::fromNativeSeparators(destination).split(u'/');
    for (const auto& component : components) {
        if (component != u"." && component != u".." &&
            (component.endsWith(u'.') || component.endsWith(u' ')))
            return StorageResult::failure(message(QT_TRANSLATE_NOOP(
                "StorageDirectoryChange", "Choose an absolute storage directory path")));
    }
    if (contains(resolvedPath(source), resolvedPath(destination)) ||
        contains(resolvedPath(destination), resolvedPath(source)))
        return StorageResult::failure(message(QT_TRANSLATE_NOOP(
            "StorageDirectoryChange",
            "The new directory must be separate from the current storage directory")));
    if (linkedPath(source) || linkedPath(destination))
        return StorageResult::failure(message(QT_TRANSLATE_NOOP(
            "StorageDirectoryChange",
            "Storage directory paths must not contain symbolic links or junctions")));
    return validateContents(*this, source, destination);
}

StorageDirectoryChangeResult changeStorageDirectory(const StorageDirectoryChangeOptions& o) {
    try {
        const auto validation = o.paths.validateChange(o.source, o.destination);
        if (!validation.success)
            return {false, validation.error, {}};
        auto report = [&](StorageDirectoryProgress::Stage stage, const QString& group = {},
                          qint64 done = 0, qint64 total = 0) {
            if (o.progress)
                o.progress({stage, group, done, total});
        };
        auto checkpoint = [&](const QString& point) {
            return o.checkpoint ? o.checkpoint(point) : StorageResult::ok();
        };
        report(StorageDirectoryProgress::Stage::Preparing);
        QVector<Entry> entries;
        QStringList directories;
        auto result = inventory(o, {}, entries, directories);
        if (!result.success)
            return {false, result.error, {}};
        if (!QDir().mkpath(o.paths.defaultDirectory) || !QDir().mkpath(o.destination))
            return {false,
                    message(QT_TRANSLATE_NOOP("StorageDirectoryChange",
                                              "Could not create the storage directory")),
                    {}};
        const QString bootstrap =
            storageBootstrapPath(o.paths.defaultDirectory, o.paths.executableDirectory);
        QLockFile lock(bootstrap + QStringLiteral(".lock"));
        result = tryLockMigration(lock);
        if (!result.success)
            return {false, result.error, {}};
        // Inventory can take time. Recheck for conflicting files before writing the journal.
        result = validateContents(o.paths, o.source, o.destination, &lock);
        if (!result.success)
            return {false, result.error, {}};
        QTemporaryFile probe(
            QDir(o.destination).filePath(QStringLiteral(".snow-shot-write-XXXXXX")));
        if (!probe.open())
            return {false,
                    message(QT_TRANSLATE_NOOP("StorageDirectoryChange",
                                              "The storage directory is not writable")),
                    {}};
        probe.close();
        probe.remove();
        qint64 required = 0;
        for (const auto& entry : entries)
            required += entry.size;
        const QStorageInfo volume(o.destination);
        if (!volume.isValid() || !volume.isReady() || volume.isReadOnly() ||
            volume.bytesAvailable() < required)
            return {false,
                    message(QT_TRANSLATE_NOOP(
                        "StorageDirectoryChange",
                        "The destination does not have enough writable disk space")),
                    {}};

        const bool previousExists = QFileInfo::exists(bootstrap);
        const QJsonObject previous = readObject(bootstrap);
        QJsonObject state = previous;
        QJsonArray manifest;
        for (const auto& entry : entries)
            manifest.append(entry.relative);
        state.insert(QStringLiteral("directory"), o.source);
        state.insert(QStringLiteral("transaction"),
                     QJsonObject{{QStringLiteral("source"), o.source},
                                 {QStringLiteral("destination"), o.destination},
                                 {QStringLiteral("files"), manifest}});
        result = writeObject(bootstrap, state);
        if (!result.success)
            return {false, result.error, {}};
        QStringList copied;
        auto fail = [&](const QString& error) -> StorageDirectoryChangeResult {
            if (o.rollback) {
                try {
                    o.rollback();
                } catch (...) {
                    // A violated rollback contract leaves runtime ownership uncertain. Preserve
                    // both payloads and the recovery journal instead of deleting a live root.
                    return {false, error, exceptionMessage()};
                }
            }
            for (const auto& relative : copied) {
                const auto path = QDir(o.destination).filePath(relative);
                if (contains(o.destination, path) && !linkedPath(path))
                    QFile::remove(path);
            }
            for (auto it = directories.crbegin(); it != directories.crend(); ++it) {
                const auto path = QDir(o.destination).filePath(*it);
                if (contains(o.destination, path) && !linkedPath(path))
                    QDir().rmdir(path);
            }
            const auto restored =
                previousExists ? writeObject(bootstrap, previous)
                               : (QFile::remove(bootstrap)
                                      ? StorageResult::ok()
                                      : StorageResult::failure(message(QT_TRANSLATE_NOOP(
                                            "StorageDirectoryChange",
                                            "Could not save the storage directory selection"))));
            return {false, error, restored.success ? QString() : restored.error};
        };
        bool committed = false;
        try {
            for (const auto& dir : directories) {
                if (!QDir().mkpath(QDir(o.destination).filePath(dir)))
                    return fail(message(QT_TRANSLATE_NOOP(
                        "StorageDirectoryChange", "Could not create the storage directory")));
            }
            QHash<QString, qint64> totals, completed;
            for (const auto& entry : entries)
                ++totals[category(entry.relative)];
            for (auto& entry : entries) {
                result = checkpoint(QStringLiteral("copy"));
                if (!result.success)
                    return fail(result.error);
                const auto from = QDir(o.source).filePath(entry.relative);
                const auto to = QDir(o.destination).filePath(entry.relative);
                const auto group = category(entry.relative);
                report(StorageDirectoryProgress::Stage::Copying, group, completed[group],
                       totals[group]);
                if (linkedPath(from) || linkedPath(to) || !QFile::copy(from, to))
                    return fail(
                        message(QT_TRANSLATE_NOOP("StorageDirectoryChange", "Could not copy %1"))
                            .arg(from));
                copied.append(entry.relative);
                report(StorageDirectoryProgress::Stage::Verifying, group, completed[group],
                       totals[group]);
                entry.hash = digest(from);
                result = checkpoint(QStringLiteral("verify"));
                if (!result.success || entry.hash.isEmpty() || entry.hash != digest(to))
                    return fail(result.success
                                    ? message(QT_TRANSLATE_NOOP("StorageDirectoryChange",
                                                                "Verification failed for %1"))
                                          .arg(from)
                                    : result.error);
                report(StorageDirectoryProgress::Stage::Copying, group, ++completed[group],
                       totals[group]);
            }
            for (const auto& path : o.preparedFiles) {
                if (!copied.contains(path))
                    copied.append(path);
                const auto parent = QFileInfo(path).path();
                if (parent != u"." && !directories.contains(parent))
                    directories.append(parent);
            }
            if (o.prepare) {
                result = o.prepare(o.destination);
                if (!result.success)
                    return fail(result.error);
            }
            report(StorageDirectoryProgress::Stage::Switching);
            result = checkpoint(QStringLiteral("activate"));
            if (!result.success)
                return fail(result.error);
            if (o.activate) {
                result = o.activate(o.destination);
                if (!result.success)
                    return fail(result.error);
            }
            result = checkpoint(QStringLiteral("persist"));
            if (!result.success)
                return fail(result.error);
            state.insert(QStringLiteral("directory"), o.destination);
            result = writeObject(bootstrap, state);
            if (!result.success)
                return fail(result.error);

            committed = true;
            QStringList retained;
            if (o.migrate) {
                qint64 done = 0;
                for (const auto& entry : entries) {
                    report(StorageDirectoryProgress::Stage::Cleaning, {}, done++, entries.size());
                    const QString path = QDir(o.source).filePath(entry.relative);
                    result = checkpoint(QStringLiteral("cleanup"));
                    if (!result.success || linkedPath(path) || digest(path) != entry.hash ||
                        !QFile::remove(path))
                        retained.append(path);
                }
                for (auto it = directories.crbegin(); it != directories.crend(); ++it) {
                    const auto path = QDir(o.source).filePath(*it);
                    if (!linkedPath(path))
                        QDir().rmdir(path);
                }
            }
            state.remove(QStringLiteral("transaction"));
            result = writeObject(bootstrap, state);
            QString warning;
            if (!retained.isEmpty())
                warning =
                    message(QT_TRANSLATE_NOOP("StorageDirectoryChange",
                                              "The new storage directory is active, but some old "
                                              "files could not be removed: %1"))
                        .arg(retained.join(u'\n'));
            if (!result.success)
                warning += (warning.isEmpty() ? QString() : QStringLiteral("\n")) + result.error;
            return {true, {}, warning};
        } catch (...) {
            // Once the durable selector is written, cleanup failure cannot undo activation.
            // Leaving the journal intact lets the next launch report retained copies.
            return committed ? StorageDirectoryChangeResult{true, {}, exceptionMessage()}
                             : fail(exceptionMessage());
        }
    } catch (...) {
        // Before journaling there is no activated runtime or copied payload to restore.
        return {false, exceptionMessage(), {}};
    }
}
} // namespace snow_shot::storage
