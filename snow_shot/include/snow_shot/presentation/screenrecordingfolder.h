#ifndef SNOW_SHOT_PRESENTATION_SCREENRECORDINGFOLDER_H
#define SNOW_SHOT_PRESENTATION_SCREENRECORDINGFOLDER_H

#include "snow_shot/platform/filemanager.h"
#include "snow_shot/storage/screenshotexportvariables.h"

#include <memory>
#include <QStringList>
#include <QDateTime>

namespace snow_shot::presentation::recording {
[[nodiscard]] QStringList
screenRecordingDirectories(const QDateTime& timestamp = QDateTime::currentDateTime(),
                           const storage::ScreenshotExportContext& names = {});
[[nodiscard]] QStringList
screenRecordingDirectories(const QString& directoryTemplate, const QDateTime& timestamp,
                           const storage::ScreenshotExportContext& context);
[[nodiscard]] QString
screenRecordingDirectory(const QDateTime& timestamp = QDateTime::currentDateTime(),
                         const storage::ScreenshotExportContext& names = {});
// The caller snapshots and expands the filename format before any worker handoff.
[[nodiscard]] QString screenRecordingOutputPath(const QStringList& directories,
                                                const QString& baseName, const QString& extension);
// The lease is shared across the capture worker and its export. No placeholder file
// is created, so the native publisher can still commit with no-replace semantics.
using RecordingPathLease = std::shared_ptr<const QString>;
[[nodiscard]] RecordingPathLease reserveRecordingPath(const QString& path, bool readOnly = false);
[[nodiscard]] RecordingPathLease reserveRecordingOutputPath(const QStringList& directories,
                                                            const QString& baseName,
                                                            const QString& extension);
[[nodiscard]] bool recordingPathInUse(const QString& path);
// Prefer the actual export destination, which may differ from the configured directory.
[[nodiscard]] bool openScreenRecordingFolder(const storage::ScreenshotExportContext& names = {},
                                             const QString& exportedPath = {},
                                             const platform::FileManagerLauncher& launcher = {});
[[nodiscard]] bool revealScreenRecordingFile(const QString& path,
                                             const platform::FileManagerLauncher& launcher = {});
} // namespace snow_shot::presentation::recording

#endif // SNOW_SHOT_PRESENTATION_SCREENRECORDINGFOLDER_H
