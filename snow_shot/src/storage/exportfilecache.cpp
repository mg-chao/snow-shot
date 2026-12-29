#include "snow_shot/storage/internalpaths.h"
#include "snow_shot/storage/exportfilecache.h"
#include "storagedirectoryutils_p.h"

#include <QCoreApplication>
#include <QDir>
#include <QLockFile>
#include <QMutexLocker>

#include <utility>

namespace snow_shot::storage {
namespace {
bool linkedExportRoot(const QString& root) {
    // A cache parent can be redirected after startup. Trust only the layout's
    // base, which may itself be reached through a system alias such as /var.
    const auto& paths = storageLayout();
    const auto& base =
        paths.portable() || paths.packaged() ? paths.defaultDirectory : paths.temporary;
    return linkedPath(root, base);
}
} // namespace

ExportFileCache::ExportDirectory::ExportDirectory(const QString& pathTemplate)
    : m_directory(pathTemplate) {
    if (!m_directory.isValid()) {
        m_error = m_directory.errorString();
        return;
    }
    m_lock = std::make_unique<QLockFile>(m_directory.filePath(QStringLiteral(".lock")));
    m_lock->setStaleLockTime(0);
    if (!m_lock->tryLock(0)) {
        m_error = QCoreApplication::translate("ExportFileCache",
                                              "The export directory could not be locked");
    }
}

ExportFileCache::ExportDirectory::~ExportDirectory() = default;

QString ExportFileCache::ExportDirectory::path() const {
    return m_directory.path();
}

void ExportFileCache::ExportDirectory::retain() {
    m_directory.setAutoRemove(false);
}

ExportFileCache::ExportFileCache(QString root) : m_root(std::move(root)) {}

QString ExportFileCache::defaultRootDirectory() {
    return storageLayout().clipboardDirectory();
}

ExportFileCache& ExportFileCache::shared() {
    static ExportFileCache cache(defaultRootDirectory());
    return cache;
}

std::unique_ptr<ExportFileCache::ExportDirectory> ExportFileCache::createDirectory(QString* error,
                                                                                   QDateTime now) {
    if (m_root.isEmpty() || linkedExportRoot(m_root)) {
        if (error)
            *error =
                m_root.isEmpty()
                    ? QCoreApplication::translate("StorageDirectoryChange",
                                                  "The storage directory path is empty")
                    : QCoreApplication::translate(
                          "StorageDirectoryChange",
                          "Storage directory paths must not contain symbolic links or junctions");
        return {};
    }
    // If creating the cache root fails, QTemporaryDir supplies the filesystem error below.
    static_cast<void>(QDir().mkpath(m_root));
    {
        QMutexLocker lock(&m_cleanupMutex);
        if (!m_nextCleanup.isValid() || now >= m_nextCleanup) {
            removeExpired(now);
            m_nextCleanup = now.addSecs(60 * 60);
        }
    }
    auto directory = std::unique_ptr<ExportDirectory>(new ExportDirectory(
        QDir(m_root).filePath(QStringLiteral("export-%1-XXXXXX").arg(now.toMSecsSinceEpoch()))));
    if (!directory->m_error.isEmpty()) {
        if (error)
            *error = directory->m_error;
        return {};
    }
    if (error)
        error->clear();
    return directory;
}

void ExportFileCache::removeExpired(QDateTime now) const {
    if (m_root.isEmpty() || linkedExportRoot(m_root))
        return;
    const qint64 cutoff = now.addDays(-RetentionDays).toMSecsSinceEpoch();
    const auto directories = QDir(m_root).entryInfoList(
        {QStringLiteral("export-*")}, QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
    for (const auto& directory : directories) {
        if (storageLink(directory))
            continue;
        const auto parts = directory.fileName().split(u'-');
        bool validTimestamp = false;
        const qint64 createdAt = parts.size() == 3 ? parts.at(1).toLongLong(&validTimestamp) : 0;
        if (!validTimestamp || createdAt <= 0 || createdAt > cutoff || parts.at(2).size() != 6)
            continue;
        QLockFile lock(QDir(directory.absoluteFilePath()).filePath(QStringLiteral(".lock")));
        lock.setStaleLockTime(0);
        if (!lock.tryLock(0))
            continue;
        // No writer can reopen an expired, uniquely named export. Unlock before
        // recursive removal so Windows can delete the lock file as well.
        lock.unlock();
        static_cast<void>(QDir(directory.absoluteFilePath()).removeRecursively());
    }
}
} // namespace snow_shot::storage
