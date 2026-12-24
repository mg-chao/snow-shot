// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/screenshotclouduploadservice.h"
#include "snow_shot/presentation/screenshotclipboardpin.h"
#include "snow_shot/presentation/screenshotimagecopyoptions.h"
#include "snow_shot/storage/exporttasks.h"

// Freeze preferences before an asynchronous primary action. The caller supplies only a
// confirmed result. No destination invoked here is a user-command entry point.
struct ScreenshotExportTasks {
    using Artifact = std::shared_ptr<ScreenshotExportArtifact>;
    using Trigger = snow_shot::storage::ExportTrigger;
    using Task = snow_shot::storage::ExportTask;

    static ScreenshotExportTasks
    capture(Trigger trigger, snow_shot::storage::ExportTasks excluded = {},
            snow_shot::storage::ScreenshotType type = snow_shot::storage::ScreenshotType::All);
    void deferClipboardPublication();
    [[nodiscard]] ScreenshotImageCopyOptions copyOptions() const {
        return {
            options.format, options.encoding,
            options.pdf,    options.filenameFormat,
            clipboardFile,  selected.testFlag(Task::AutoSave) || selected.testFlag(Task::Upload)};
    }
    void run(QObject* owner, Artifact image, ScreenshotEncodedExport file = {},
             QImage submittedPrint = {},
             std::shared_ptr<ScreenshotClipboardPin> manualPin = {}) const;
    snow_shot::storage::ExportTasks selected;
    Trigger trigger{};
    ScreenshotCloudUploadOptions options;
    QString directory;
    QDateTime requestedAt;
    snow_shot::storage::ScreenshotExportContext exportContext;
    bool clipboardFile = false;
    ScreenshotClipboardService::PublicationId clipboardPublication = 0;
    std::optional<snow_shot::CloudUploadConfiguration> cloud;
    Artifact pinSource;
    // True once a presenter has taken responsibility for this pin, including asynchronous loads.
    std::function<bool(Artifact, const ScreenshotPinTarget&)> pin;
    std::function<void(QString)> reportError;
};
