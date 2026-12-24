// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/screenshotexportartifact.h"

// A completed encoding. Temporary exports retain their directory through every reader.
struct ScreenshotEncodedExport {
    QString path;
    ScreenshotImageFileFormat format = ScreenshotImageFileFormat::Png;
    QByteArray sha256{};
    qint64 byteCount = -1;
    std::shared_ptr<void> lifetime{};
    std::shared_ptr<QFile> reader{};
    QByteArray bytes{};

    [[nodiscard]] bool available() const {
        return !path.isEmpty() || !bytes.isEmpty();
    }
    static ScreenshotEncodedExport fromSave(const ScreenshotImageFileSaveResult& result,
                                            ScreenshotImageFileFormat format) {
        return {result.path, format,       result.encodedSha256, result.encodedByteCount,
                {},          result.reader};
    }
    static ScreenshotEncodedExport fromSave(const ScreenshotExportTaskResult& result,
                                            ScreenshotImageFileFormat format) {
        return {result.savedPath,        format, result.encodedSha256,
                result.encodedByteCount, {},     result.reader};
    }
    static ScreenshotEncodedExport fromClipboard(const ScreenshotExportClipboardResult& result,
                                                 ScreenshotImageFileFormat format, bool reusePng) {
        return {result.payload.filePath(),
                format,
                result.fileSha256,
                result.fileByteCount,
                {},
                {},
                reusePng && result.payload.filePath().isEmpty() ? result.payload.pngBytes()
                                                                : QByteArray{}};
    }
};
