#include "snow_shot/presentation/screenrecordingfolder.h"

#include "snow_shot/storage/settingsadapters.h"
#include "snow_shot/storage/exportfilename.h"
#include "snow_shot/storage/timevariables.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QMutex>
#include <QHash>
#ifdef Q_OS_MACOS
#include <unistd.h>
#endif

namespace snow_shot::presentation::recording {
namespace {
QStringList defaultRecordingDirectories() {
    QStringList directories;
    for (QStandardPaths::StandardLocation location :
         {QStandardPaths::MoviesLocation, QStandardPaths::DocumentsLocation}) {
        const QString directory = QStandardPaths::writableLocation(location);
        if (!directory.isEmpty() && !directories.contains(directory, Qt::CaseInsensitive)) {
            directories.push_back(directory);
        }
    }
    return directories;
}
} // namespace

QStringList screenRecordingDirectories(const QDateTime& timestamp,
                                       const storage::ScreenshotExportContext& names) {
    return screenRecordingDirectories(storage::RecordingSettings().videoSaveDirectory(), timestamp,
                                      names);
}

QStringList screenRecordingDirectories(const QString& configuredTemplate,
                                       const QDateTime& timestamp,
                                       const storage::ScreenshotExportContext& names) {
    QStringList directories;
    const QString expanded =
        storage::expandScreenshotExportDirectory(configuredTemplate, timestamp, names);
    const QString configured = expanded.isEmpty() ? QString() : QDir::cleanPath(expanded);
    const QFileInfo configuredInfo(configured);
    if (!configured.isEmpty() && ((configuredInfo.isDir() && configuredInfo.isWritable()) ||
                                  storage::containsTimeVariables(configuredTemplate))) {
        directories.push_back(configured);
    }
    for (const QString& fallback : defaultRecordingDirectories()) {
        if (!directories.contains(fallback, Qt::CaseInsensitive)) {
            directories.push_back(fallback);
        }
    }
    return directories;
}

QString screenRecordingDirectory(const QDateTime& timestamp,
                                 const storage::ScreenshotExportContext& names) {
    const QStringList directories = screenRecordingDirectories(timestamp, names);
    for (const QString& candidate : directories) {
        QDir directory(candidate);
        if ((directory.exists() || directory.mkpath(QStringLiteral("."))) &&
            QFileInfo(directory.absolutePath()).isWritable()) {
            return directory.absolutePath();
        }
    }
    return directories.isEmpty() ? QString() : directories.constFirst();
}

namespace {
struct PathReservations {
    QMutex mutex;
    // Positive values count readers. A writer owns the path exclusively.
    QHash<QString, int> counts;
};
const auto reservations = std::make_shared<PathReservations>();

QString pathKey(const QString& path) {
    const QFileInfo info(path);
    auto key = info.canonicalFilePath();
    if (key.isEmpty()) {
        const auto directory = info.absoluteDir().canonicalPath();
        key = directory.isEmpty() ? info.absoluteFilePath()
                                  : QDir(directory).filePath(info.fileName());
    }
#ifdef Q_OS_WIN
    key = key.toCaseFolded();
#elif defined(Q_OS_MACOS)
    // APFS can be either case-sensitive or case-insensitive. Use the destination
    // directory because the file itself may still be waiting for publication.
    if (::pathconf(QFile::encodeName(info.absolutePath()).constData(), _PC_CASE_SENSITIVE) != 1)
        key = key.toCaseFolded();
    key = key.normalized(QString::NormalizationForm_C);
#endif
    return QDir::cleanPath(key);
}

template <typename Accept>
QString chooseOutputPath(const QStringList& directories, const QString& baseName,
                         const QString& extension, Accept accept) {
    const QString normalizedExtension =
        extension.startsWith(QLatin1Char('.')) ? extension : QStringLiteral(".%1").arg(extension);
    for (const QString& candidate : directories) {
        QDir directory(candidate);
        if ((!directory.exists() && !directory.mkpath(QStringLiteral("."))) ||
            !QFileInfo(directory.absolutePath()).isWritable()) {
            continue;
        }
        for (int suffix = 0;; ++suffix) {
            const auto ending = suffix == 0
                                    ? normalizedExtension
                                    : QStringLiteral("_%1%2").arg(suffix).arg(normalizedExtension);
            const auto path = directory.filePath(storage::composeExportFileName(baseName, ending));
            if (!QFileInfo::exists(path) && accept(path))
                return path;
        }
    }
    return {};
}
} // namespace

bool recordingPathInUse(const QString& path) {
    const auto key = pathKey(path);
    QMutexLocker lock(&reservations->mutex);
    return reservations->counts.contains(key);
}

RecordingPathLease reserveRecordingPath(const QString& path, bool readOnly) {
    if (path.isEmpty())
        return {};
    const auto key = pathKey(path);
    const auto state = reservations;
    QMutexLocker lock(&state->mutex);
    const auto count = state->counts.value(key);
    if (count != 0 && (!readOnly || count < 0))
        return {};
    state->counts.insert(key, readOnly ? count + 1 : -1);
    return RecordingPathLease(new QString(path), [state, key](const QString* value) {
        delete value;
        QMutexLocker release(&state->mutex);
        auto found = state->counts.find(key);
        if (found.value() <= 1)
            state->counts.erase(found);
        else
            --found.value();
    });
}

QString screenRecordingOutputPath(const QStringList& directories, const QString& baseName,
                                  const QString& extension) {
    return chooseOutputPath(directories, baseName, extension,
                            [](const QString& path) { return !recordingPathInUse(path); });
}

RecordingPathLease reserveRecordingOutputPath(const QStringList& directories,
                                              const QString& baseName, const QString& extension) {
    RecordingPathLease result;
    chooseOutputPath(directories, baseName, extension, [&](const QString& path) {
        result = reserveRecordingPath(path);
        if (result && QFileInfo::exists(path))
            result.reset();
        return bool(result);
    });
    return result;
}

bool openScreenRecordingFolder(const storage::ScreenshotExportContext& names,
                               const QString& exportedPath,
                               const platform::FileManagerLauncher& launcher) {
    if (revealScreenRecordingFile(exportedPath, launcher))
        return true;
    const QString directory = screenRecordingDirectory(QDateTime::currentDateTime(), names);
    return platform::revealInFileManager(directory, launcher);
}

bool revealScreenRecordingFile(const QString& path, const platform::FileManagerLauncher& launcher) {
    return !path.isEmpty() && QFileInfo(path).isFile() &&
           platform::revealInFileManager(path, launcher);
}
} // namespace snow_shot::presentation::recording
