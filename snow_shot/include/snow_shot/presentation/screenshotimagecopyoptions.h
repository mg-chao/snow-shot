// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/screenshotimagefileservice.h"
#include "snow_shot/presentation/screenshotpdfexport.h"

// Frozen before a capture is queued. File destinations share the clipboard encoding when possible.
struct ScreenshotImageCopyOptions {
    ScreenshotImageFileFormat format = ScreenshotImageFileFormat::Png;
    ScreenshotImageEncodingOptions encoding;
    ScreenshotPdfOptions pdf;
    QString filenameFormat;
    bool includeFile = false;
    bool reuseEncoding = false;
};
