// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/platform/openwith.h"
#include <qt_windows.h>
#include <shlobj.h>

namespace snow_shot::platform::detail {
// Keep the shell apartment and result delivery identical for native and offscreen use.
[[nodiscard]] QFuture<OpenWithResult> launchOpenWithDialog(const QString& path,
                                                           decltype(&SHOpenWithDialog) dialog);
} // namespace snow_shot::platform::detail
