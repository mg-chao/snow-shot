// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/screenshotclipboardappearance.h"
#include <functional>

namespace snow_shot::presentation::detail {
// Keep the validated contour for an immediate, budgeted editor import.
[[nodiscard]] std::optional<ScreenshotClipboardAppearance>
decodeAppearanceWithContour(const QByteArray& bytes);

// Only the byte copy requires the GUI thread. Import workers validate and
// parse the geometry after the clipboard or drop provider has been released.
// An empty payload means there is no usable metadata. A denied reservation
// aborts the import and is reported separately as nullopt.
[[nodiscard]] std::optional<QByteArray>
copyAppearanceBytes(const QMimeData* mime, const std::function<bool(qint64)>& allocate = {});
[[nodiscard]] std::optional<QByteArray>
copyAppearanceBytes(QClipboard* clipboard, const std::function<bool(qint64)>& allocate = {});
} // namespace snow_shot::presentation::detail
