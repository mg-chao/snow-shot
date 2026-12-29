#include "snow_shot/storage/storagedirectorychange.h"
#include "snow_shot/storage/internalpaths.h"
#include "snow_shot/storage/storagemigration.h"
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
StorageResult writeObject(const QString& path, const QJsonObject& object) {
    QSaveFile file(path);
    const auto bytes = QJsonDocument(object).toJson();
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
        return StorageResult::failure(
            storageDirectoryMessage(StorageDirectoryIssue::SelectionWriteFailed));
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
bool isPackageState(const StorageLayout& paths, const QFileInfo& entry) {
    if (!paths.packaged())
        return false;
    const auto name = entry.fileName().toCaseFolded();
    const bool runtimeDirectory =
        (name == u"cache" || name == u"mcp" || name == u"account-secrets") && entry.isDir();
    const bool shellPreference = name == u"context-menu-enabled" && entry.isFile();
    return runtimeDirectory || shellPreference;
}

bool isDiagnosticsDirectory(const QFileInfo& entry) {
    return entry.fileName().compare(u"logs", Qt::CaseInsensitive) == 0 && entry.isDir();
}

bool retainAtSource(const StorageDirectoryChangeOptions& options, const QFileInfo& entry) {
    const auto name = entry.fileName();
    if (name.startsWith(u".snow-shot-storage-", Qt::CaseInsensitive) ||
        name.compare(kDeviceStateDirectory, Qt::CaseInsensitive) == 0)
        return true;
    if (isPackageState(options.paths, entry) &&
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

QString storageDirectoryMessage(StorageDirectoryIssue issue) {
    switch (issue) {
    case StorageDirectoryIssue::None:
        return {};
    case StorageDirectoryIssue::EmptyPath:
        return QCoreApplication::translate("StorageDirectoryChange",
                                           "The storage directory path is empty");
    case StorageDirectoryIssue::CreationFailed:
        return QCoreApplication::translate("StorageDirectoryChange",
                                           "Could not create the storage directory");
    case StorageDirectoryIssue::NotWritable:
        return QCoreApplication::translate("StorageDirectoryChange",
                                           "The storage directory is not writable");
    case StorageDirectoryIssue::LinkedPath:
        return QCoreApplication::translate(
            "StorageDirectoryChange",
            "Storage directory paths must not contain symbolic links or junctions");
    case StorageDirectoryIssue::InvalidSelection:
        return QCoreApplication::translate(
            "StorageDirectoryChange", "The saved storage directory selection could not be read");
    case StorageDirectoryIssue::SelectionWriteFailed:
        return QCoreApplication::translate("StorageDirectoryChange",
                                           "Could not save the storage directory selection");
    case StorageDirectoryIssue::InterruptedMigration:
        return QCoreApplication::translate(
            "StorageDirectoryChange",
            "An interrupted storage migration was detected. The last committed "
            "directory is in use; remaining copies have been preserved");
    }
    Q_UNREACHABLE();
}

QString storageDirectoryMessages(const QList<StorageDirectoryIssue>& issues) {
    QStringList messages;
    for (const auto issue : issues)
        messages.append(storageDirectoryMessage(issue));
    return messages.join(u'\n');
}

QString storageBootstrapPath(const QString& directory, const QString& executableDirectory) {
    const auto identity = app::distribution::isStoreManaged()
                              ? app::distribution::installationIdentity()
                              : normalized(executableDirectory);
    const auto key =
        QCryptographicHash::hash(identity.toUtf8(), QCryptographicHash::Sha256).toHex();
    return QDir(directory).filePath(
        QStringLiteral(".snow-shot-storage-%1.json").arg(QString::fromLatin1(key)));
}

QString StorageLayout::selectorPath() const {
    return storageBootstrapPath(selectorDirectory(),
                                portable() ? QStringLiteral("portable") : executableDirectory);
}

namespace {
const auto kLegacyDefaultIdentity = QStringLiteral("legacyDefaultIdentity");

// A portable default follows the installation across moves and drive-letter
// changes. Use the same representation for both sides of a transaction.
void setCommittedDirectory(QJsonObject& state, const StorageLayout& paths,
                           const QString& directory) {
    if (paths.portable() && paths.isDefault(directory)) {
        state.remove(QStringLiteral("directory"));
        state.insert(QStringLiteral("default"), true);
    } else {
        state.remove(QStringLiteral("default"));
        state.insert(QStringLiteral("directory"), directory);
    }
}

SavedStorageDirectory parseSelector(const StorageLayout& paths, const QJsonObject& object) {
    auto selected = object.value(QStringLiteral("directory")).toString();
    const bool useDefault = paths.portable() && object.value(QStringLiteral("default")).toBool() &&
                            !object.contains(QStringLiteral("directory"));
    if (!useDefault &&
        (object.contains(QStringLiteral("default")) || !QDir::isAbsolutePath(selected))) {
        return {{}, {}, StorageDirectoryIssue::InvalidSelection};
    }
    // A legacy return to the marker is still the default when its device state
    // fails validation. Keep the original journal for recovery and revalidation.
    if (!paths.portable() && paths.fallbackIssue != StorageDirectoryIssue::None &&
        paths.matchesPortableRoot(selected))
        selected.clear();
    return {useDefault ? paths.defaultDirectory : selected, object,
            object.contains(QStringLiteral("transaction"))
                ? StorageDirectoryIssue::InterruptedMigration
                : StorageDirectoryIssue::None};
}
} // namespace

QString SavedStorageDirectory::legacyPortableProfileIdentity(const StorageLayout& paths) const {
    const auto identity = state.value(kLegacyDefaultIdentity).toString();
    // This metadata is only a lookup key for the same profile. Never use it to
    // select a directory or to import an unrelated profile's account.
    return paths.matchesPortableRoot(identity) ? identity : paths.requestedPortable;
}

SavedStorageDirectory savedStorageDirectory(const StorageLayout& paths) {
    const auto path = paths.selectorPath();
    const QFileInfo file(path);
    if (!file.exists() && !storageLink(file))
        return {};
    return parseSelector(paths,
                         file.isFile() && !storageLink(file) ? readObject(path) : QJsonObject{});
}

SavedStorageDirectory startupStorageDirectory(const StorageLayout& paths,
                                              QList<StorageDirectoryIssue>& warnings) {
    const auto destination = paths.selectorPath();
    if (!paths.portable() || paths.systemData.isEmpty() || QFileInfo(destination).isFile())
        return savedStorageDirectory(paths);

    const auto source = storageBootstrapPath(paths.systemData, paths.executableDirectory);
    QJsonObject state;
    const auto upgrade = [&paths, &state](QByteArray& bytes) {
        // The old per-install selector stored even a return to the marker directory
        // as an absolute path. Accept both the marker spelling and Scoop's physical root.
        state = QJsonDocument::fromJson(bytes).object();
        const auto selected = state.value(QStringLiteral("directory")).toString();
        if (state.contains(QStringLiteral("default")) || !paths.matchesPortableRoot(selected))
            return;
        // Session restoration can happen on a later launch and needs the exact old key.
        state.insert(kLegacyDefaultIdentity, selected);
        setCommittedDirectory(state, paths, paths.defaultDirectory);
        bytes = QJsonDocument(state).toJson();
    };
    if (migration::importPersistentFile(source, destination, upgrade))
        return savedStorageDirectory(paths);

    warnings.append(StorageDirectoryIssue::SelectionWriteFailed);
    // The selector may already be committed if writing just the completion flag failed.
    // Only startup can consult an unpublished choice. Transactions always re-read the
    // durable selector under its lock, and the next launch will retry the import.
    if (!state.isEmpty() && !QFileInfo(destination).isFile())
        return parseSelector(paths, state);
    return savedStorageDirectory(paths);
}

bool StorageLayout::isDefault(const QString& directory) const {
    return !defaultDirectory.isEmpty() && normalized(directory) == normalized(defaultDirectory);
}

namespace {
StorageResult selectionMismatch() {
    return StorageResult::failure(message(
        QT_TRANSLATE_NOOP("StorageDirectoryChange",
                          "The saved storage directory does not match the current directory")));
}

StorageResult validateContents(const StorageLayout& paths, const QString& source,
                               const QString& destination, const QJsonObject& unavailableSelector,
                               const SavedStorageDirectory& saved) {
    // The selector can be nested in the device-state tree. Validate it by
    // identity, independently of which entries happen to be in the destination.
    if (saved.issue != StorageDirectoryIssue::None)
        return StorageResult::failure(storageDirectoryMessage(saved.issue));
    if (!unavailableSelector.isEmpty()) {
        // A fallback is an exception only for the exact selection seen at startup.
        if (!paths.isDefault(source) || saved.state != unavailableSelector ||
            paths.isDefault(saved.directory))
            return selectionMismatch();
        if (paths.isDefault(destination))
            return StorageResult::ok();
    } else if (saved.directory.isEmpty() ? !paths.isDefault(source)
                                         : normalized(saved.directory) != normalized(source)) {
        return selectionMismatch();
    }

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
    const auto bootstrap = normalized(paths.selectorPath());
    const auto deviceState = normalized(paths.deviceStateDirectory);
    for (const auto& child : directory.entryInfoList(kStorageEntries)) {
        if (storageLink(child))
            return StorageResult::failure(
                message(QT_TRANSLATE_NOOP("StorageDirectoryChange",
                                          "Storage contains a link or unsupported file: %1"))
                    .arg(child.absoluteFilePath()));
        const auto path = normalized(child.absoluteFilePath());
        if (child.isFile() && (path == bootstrap || path == bootstrap + u".lock"))
            continue;
        if (isPackageState(paths, child) || isDiagnosticsDirectory(child) ||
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

StorageResult StorageLayout::validateChange(const QString& source, const QString& destination,
                                            const QJsonObject& unavailableSelector) const {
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
    const auto resolvedDestination = resolvedPath(destination);
    const auto resolvedSource = resolvedPath(source);
    const bool reset =
        !unavailableSelector.isEmpty() && isDefault(source) && isDefault(destination);
    if ((!reset && (contains(resolvedSource, resolvedDestination) ||
                    contains(resolvedDestination, resolvedSource))) ||
        (!deviceStateDirectory.isEmpty() &&
         contains(resolvedPath(deviceStateDirectory), resolvedDestination)))
        return StorageResult::failure(message(QT_TRANSLATE_NOOP(
            "StorageDirectoryChange",
            "The new directory must be separate from the current storage directory")));
    if (linkedPath(source) || linkedPath(destination))
        return StorageResult::failure(storageDirectoryMessage(StorageDirectoryIssue::LinkedPath));
    const auto lockPath = selectorPath() + QStringLiteral(".lock");
    if (QFileInfo::exists(lockPath)) {
        QLockFile probe(lockPath);
        const auto result = tryLockMigration(probe);
        if (!result.success)
            return result;
    }
    return validateContents(*this, source, destination, unavailableSelector,
                            savedStorageDirectory(*this));
}

StorageDirectoryChangeResult changeStorageDirectory(const StorageDirectoryChangeOptions& o) {
    try {
        const auto validation =
            o.paths.validateChange(o.source, o.destination, o.unavailableSelector);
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
        const bool reset = !o.unavailableSelector.isEmpty() && o.paths.isDefault(o.destination);
        if (!reset) {
            const auto result = inventory(o, {}, entries, directories);
            if (!result.success)
                return {false, result.error, {}};
        }
        if (!QDir().mkpath(o.paths.selectorDirectory()))
            return {false, storageDirectoryMessage(StorageDirectoryIssue::CreationFailed), {}};
        const QString bootstrap = o.paths.selectorPath();
        QLockFile lock(bootstrap + QStringLiteral(".lock"));
        auto result = tryLockMigration(lock);
        if (!result.success)
            return {false, result.error, {}};
        // Inventory can take time. Recheck for conflicting files before writing the journal.
        auto saved = savedStorageDirectory(o.paths);
        result = validateContents(o.paths, o.source, o.destination, o.unavailableSelector, saved);
        if (!result.success)
            return {false, result.error, {}};
        // Check for a recovered profile before creating anything at the requested
        // destination, which can itself be the old, now missing directory.
        if (!o.unavailableSelector.isEmpty() && canWriteExistingDirectory(saved.directory))
            return {false, selectionMismatch().error, {}};
        if (reset) {
            // The repositories are already at the default. Only the selector changes.
            setCommittedDirectory(saved.state, o.paths, o.source);
            result = writeObject(bootstrap, saved.state);
            return {result.success, result.error, {}};
        }
        const auto issue = ensureWritableDirectory(o.destination);
        if (issue != StorageDirectoryIssue::None)
            return {false, storageDirectoryMessage(issue), {}};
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

        const auto& previous = saved.state;
        const bool previousExists = !previous.isEmpty();
        QJsonObject state = previous;
        QJsonArray manifest;
        for (const auto& entry : entries)
            manifest.append(entry.relative);
        // During fallback the live source differs from the last committed choice.
        // Keep that choice intact until activation succeeds, including across crashes.
        if (!previousExists)
            setCommittedDirectory(state, o.paths, o.source);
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
            const auto restored = previousExists
                                      ? writeObject(bootstrap, previous)
                                      : (QFile::remove(bootstrap)
                                             ? StorageResult::ok()
                                             : StorageResult::failure(storageDirectoryMessage(
                                                   StorageDirectoryIssue::SelectionWriteFailed)));
            return {false, error, restored.success ? QString() : restored.error};
        };
        bool committed = false;
        try {
            for (const auto& dir : directories) {
                if (!QDir().mkpath(QDir(o.destination).filePath(dir)))
                    return fail(storageDirectoryMessage(StorageDirectoryIssue::CreationFailed));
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
            setCommittedDirectory(state, o.paths, o.destination);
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
