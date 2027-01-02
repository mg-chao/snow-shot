#include "snow_shot/storage/internalpaths.h"

#include "storagedirectoryutils_p.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <optional>

#ifdef Q_OS_WIN
#include <Windows.h>
#elif defined(Q_OS_MACOS)
#include <mach-o/dyld.h>
#endif

namespace snow_shot::storage {
namespace {
std::optional<PathInputs> launchInputs;

// Windows arbitrates across installations with a per-user kernel object.
// On Unix the lock file itself must occupy the same path for every copy.
#ifdef Q_OS_WIN
constexpr bool sharedRuntime = false;
#else
constexpr bool sharedRuntime = true;
#endif

QString child(const QString& root, const QString& name) {
    return QDir::isAbsolutePath(root) ? QDir(root).filePath(name) : QString();
}

#ifdef Q_OS_WIN
// QFileInfo::canonicalFilePath can preserve a junction in a Windows path.
// Ask the filesystem for the final directory, including any parent aliases.
QString physicalDirectory(const QString& path) {
    const auto native = QDir::toNativeSeparators(path).toStdWString();
    const auto handle =
        CreateFileW(native.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return {};
    wchar_t buffer[32768];
    const auto length =
        GetFinalPathNameByHandleW(handle, buffer, 32768, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    CloseHandle(handle);
    if (length == 0 || length >= 32768)
        return {};
    auto result =
        QDir::fromNativeSeparators(QString::fromWCharArray(buffer, static_cast<int>(length)));
    if (result.startsWith(u"//?/UNC/", Qt::CaseInsensitive))
        return QStringLiteral("//") + result.mid(8);
    if (result.startsWith(u"//?/"))
        result.remove(0, 4);
    return result;
}
#endif

} // namespace

StorageLayout platformStorageLayout(const PathInputs& inputs) {
    StorageLayout paths;
    paths.location = inputs.packaged ? StorageLocation::Package : StorageLocation::System;
    const bool explicitRoot = !inputs.appDataDirectory.isEmpty();
    const bool isolated = explicitRoot || inputs.packaged;
    paths.systemData = explicitRoot ? QDir::cleanPath(inputs.appDataDirectory)
                       : inputs.packaged
                           ? inputs.packageDirectory
                           : QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    paths.defaultDirectory = paths.systemData;
    paths.localData = isolated
                          ? paths.systemData
                          : QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    paths.legacyLocalData =
        !inputs.legacyLocalData.isEmpty() ? inputs.legacyLocalData
        : inputs.packaged && !explicitRoot
            ? QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
            : paths.localData;
    paths.deviceStateDirectory = child(paths.localData, kDeviceStateDirectory.toString());
    const auto shared =
        isolated && !sharedRuntime
            ? paths.deviceStateDirectory
            : child(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation),
                    inputs.registryName);
    paths.runtimeDirectory = child(shared, QStringLiteral("runtime"));
    paths.mcp = child(isolated ? paths.localData : shared, QStringLiteral("mcp"));
    paths.cache = isolated ? child(paths.localData, QStringLiteral("cache"))
                           : QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    paths.systemCache = paths.cache;
    paths.temporary =
        isolated ? child(paths.deviceStateDirectory, QStringLiteral("temp")) : QDir::tempPath();
    return paths;
}

bool canWriteExistingDirectory(const QString& path) {
    if (!QDir::isAbsolutePath(path) || !QFileInfo(path).isDir())
        return false;
    QTemporaryFile probe(child(path, QStringLiteral(".snow-shot-write-test-XXXXXX")));
    return probe.open();
}

StorageDirectoryIssue ensureWritableDirectory(const QString& path) {
    if (!QDir::isAbsolutePath(path) || path.isEmpty())
        return StorageDirectoryIssue::EmptyPath;
    if (!QDir().mkpath(path))
        return StorageDirectoryIssue::CreationFailed;
    return canWriteExistingDirectory(path) ? StorageDirectoryIssue::None
                                           : StorageDirectoryIssue::NotWritable;
}

StorageLayout inspectStorageLayout(const PathInputs& inputs) {
    auto paths = platformStorageLayout(inputs);
    QString executableDirectory = inputs.executableDirectory;
    if (executableDirectory.isEmpty()) {
#ifdef Q_OS_WIN
        wchar_t path[32768]{};
        const DWORD length = GetModuleFileNameW(nullptr, path, 32768);
        executableDirectory =
            QFileInfo(QString::fromWCharArray(path, static_cast<int>(length))).absolutePath();
#elif defined(Q_OS_MACOS)
        // Diagnostics locate the bundled crash handler before QApplication exists.
        // Qt's applicationDirPath() is unavailable until that application is created.
        uint32_t size = 0;
        _NSGetExecutablePath(nullptr, &size);
        QByteArray path(static_cast<qsizetype>(size), Qt::Uninitialized);
        if (_NSGetExecutablePath(path.data(), &size) == 0) {
            executableDirectory = QFileInfo(QFile::decodeName(path.constData())).canonicalPath();
        }
#else
        executableDirectory = QCoreApplication::applicationDirPath();
#endif
    }
    executableDirectory = QDir::cleanPath(executableDirectory);
    paths.executableDirectory = executableDirectory;
    if (inputs.packaged || !QDir::isAbsolutePath(executableDirectory))
        return paths;
    QFile marker(child(executableDirectory, inputs.markerName));
    if (!marker.exists())
        return paths;
    // The updater and MCP bridge accept the same bounded UTF-8 marker.
    constexpr qint64 markerLimit = 32768;
    const auto bytes =
        marker.open(QIODevice::ReadOnly) ? marker.read(markerLimit + 1) : QByteArray();
    if (!marker.isOpen() || marker.error() != QFile::NoError || bytes.size() > markerLimit ||
        !bytes.isValidUtf8() || bytes.contains('\0')) {
        paths.fallbackIssue = StorageDirectoryIssue::InvalidSelection;
        return paths;
    }
    QString value = QString::fromUtf8(bytes);
    while (value.startsWith(QChar::ByteOrderMark))
        value.remove(0, 1);
    value = value.trimmed();
    if (value.isEmpty())
        return paths;
    const auto root = QDir::cleanPath(QDir(executableDirectory).absoluteFilePath(value));
    paths.requestedPortable = root;
    return paths;
}

StorageLayout prepareStorageLayout(StorageLayout paths) {
    if (paths.requestedPortable.isEmpty())
        return paths;
    // Scoop persists the selected base through a junction. Resolve only that
    // base so all consumers use one physical path and reject links below it.
    paths.fallbackIssue = ensureWritableDirectory(paths.requestedPortable);
#ifdef Q_OS_WIN
    paths.resolvedPortable = physicalDirectory(paths.requestedPortable);
#else
    paths.resolvedPortable = paths.requestedPortable;
#endif
    if (paths.fallbackIssue != StorageDirectoryIssue::None)
        return paths;
    const auto& root = paths.resolvedPortable;
    if (root.isEmpty()) {
        paths.fallbackIssue = StorageDirectoryIssue::InvalidSelection;
        return paths;
    }
    auto portable = paths;
    portable.location = StorageLocation::Portable;
    portable.defaultDirectory = root;
    portable.deviceStateDirectory = child(root, kDeviceStateDirectory.toString());
    const auto& state = portable.deviceStateDirectory;
    if (!sharedRuntime) {
        portable.previousRuntimeDirectory = paths.runtimeDirectory;
        portable.runtimeDirectory = child(state, QStringLiteral("runtime"));
    }
    portable.mcp = child(state, QStringLiteral("mcp"));
    portable.cache = child(state, QStringLiteral("cache"));
    portable.temporary = child(state, QStringLiteral("temp"));

    // Validate the complete update subtree before the runtime probe creates anything.
    // The updater may create and prune this cache independently of state migration.
    if (storageLink(QFileInfo(state)) || storageLink(QFileInfo(portable.runtimeDirectory)) ||
        storageLink(QFileInfo(portable.mcp)) ||
        storageLink(QFileInfo(portable.accountDirectory())) ||
        linkedPath(portable.updateCache({}), root)) {
        paths.fallbackIssue = StorageDirectoryIssue::LinkedPath;
    } else {
        paths.fallbackIssue = ensureWritableDirectory(portable.runtimeDirectory);
    }
    if (paths.fallbackIssue != StorageDirectoryIssue::None)
        return paths;
    return portable;
}

bool StorageLayout::matchesPortableRoot(const QString& directory) const {
    if (requestedPortable.isEmpty() || !QDir::isAbsolutePath(directory))
        return false;
    const auto path = QDir::cleanPath(QDir::fromNativeSeparators(directory));
#ifdef Q_OS_WIN
    if (path.compare(requestedPortable, Qt::CaseInsensitive) == 0)
        return true;
    if (resolvedPortable.isEmpty())
        return false;
    if (path.compare(resolvedPortable, Qt::CaseInsensitive) == 0)
        return true;
    // On fallback, a second alias must not reopen the rejected profile either.
    return !portable() &&
           physicalDirectory(path).compare(resolvedPortable, Qt::CaseInsensitive) == 0;
#else
    return path == requestedPortable;
#endif
}

void initializeStorageLayout(const PathInputs& inputs) {
    Q_ASSERT(!launchInputs);
    launchInputs.emplace(inputs);
}

const StorageLayout& storageLayout() {
    if (launchInputs) {
        // Forwarding processes can exit without ever touching a portable installation.
        static const auto layout = prepareStorageLayout(inspectStorageLayout(*launchInputs));
        return layout;
    }
    // Standalone tools have no marker or startup phase. Never probe a live profile here.
    static const auto platform = platformStorageLayout();
    return platform;
}

QTemporaryDir createIsolatedStorageRoot() {
    return QTemporaryDir(QDir::temp().filePath(QStringLiteral("snow-shot-probe-XXXXXX")));
}

QString StorageLayout::prepareTemporaryDirectory() const {
    if (!QDir::isAbsolutePath(temporary))
        return {};
    const QFileInfo root(temporary);
    if (portable() && storageLink(root))
        return {};
    if (!root.isDir() && !QDir().mkpath(temporary))
        return {};
    return temporary;
}

QString temporaryTemplate(const QString& name) {
    const auto root = storageLayout().prepareTemporaryDirectory();
    // Never pass an empty template to Qt: that silently selects the system temp folder.
    if (root.isEmpty())
        return QStringLiteral(":/unavailable/XXXXXX");
    return child(root, name + QStringLiteral("-XXXXXX"));
}

QString mcpDescriptorPath(const QString& productId) {
    if (qEnvironmentVariableIsSet("SNOW_SHOT_MCP_DESCRIPTOR"))
        return qEnvironmentVariable("SNOW_SHOT_MCP_DESCRIPTOR");
    return child(storageLayout().mcp, productId + QStringLiteral("-mcp.json"));
}

QString StorageLayout::accountDirectory() const {
    return child(portable() ? deviceStateDirectory : localData, QStringLiteral("account-secrets"));
}

QString StorageLayout::startupJournal(const QString& name) const {
    return child(portable() ? deviceStateDirectory : localData, name);
}

QString StorageLayout::clipboardDirectory() const {
    return packaged() || portable() ? child(cache, QStringLiteral("clipboard"))
                                    : child(temporary, QStringLiteral("snow-shot-clipboard"));
}

QString StorageLayout::thumbnailDirectory() const {
    return child(cache, QStringLiteral("snow-shot/history-thumbnails"));
}

QString StorageLayout::recordingDirectory() const {
    return child(cache.isEmpty() ? temporary : cache, QStringLiteral("recordings"));
}

namespace {
QString installationUpdateCache(const QString& cache, const QString& installationRoot) {
    const auto identity =
        QCryptographicHash::hash(installationRoot.toUtf8(), QCryptographicHash::Sha256)
            .toHex()
            .left(24);
    return child(cache, QStringLiteral("updates/") + QString::fromLatin1(identity));
}
} // namespace

QString StorageLayout::updateCache(const QString& installationRoot) const {
    // The portable cache is already scoped to the copy. An absolute install
    // hash would abandon its update history on each drive or folder change.
    return portable() ? child(cache, QStringLiteral("updates/portable"))
                      : installationUpdateCache(cache, installationRoot);
}

QString StorageLayout::previousUpdateCache() const {
    return installationUpdateCache(systemCache,
                                   QFileInfo(executableDirectory).dir().absolutePath());
}

} // namespace snow_shot::storage
