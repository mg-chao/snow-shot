// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/screenshotcursorpatch.h"
#include "snow_shot/presentation/screenshotimagerowsource.h"

namespace snow_shot::presentation {
// Expose the composited result without detaching the monitor image retained by history.
[[nodiscard]] ScreenshotImageRowSource directCaptureRows(const QImage& image,
                                                         const ScreenshotCursorPatch& cursor);
} // namespace snow_shot::presentation
