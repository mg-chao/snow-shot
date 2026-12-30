// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QtGui/qwindowdefs.h>
#include <optional>

namespace snow_shot::presentation {

// Only unrelated windows may fall back to the platform's native toggle.
[[nodiscard]] std::optional<bool> toggleLocalWindowAlwaysOnTop(WId id);

} // namespace snow_shot::presentation
