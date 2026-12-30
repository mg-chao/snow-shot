// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/shortcuts/localshortcutcatalog.h"

#include <ranges>

namespace snow_shot::shortcuts {

// Host projection for screenshot toolbar actions and canvas history. The same
// actions can also be registered in an image editor or pinned window.
[[nodiscard]] inline auto screenshotShortcuts() {
    return localShortcuts() | std::views::filter([](const LocalShortcut& action) {
               return action.targetsWindow(ShortcutTarget::Screenshot) ||
                      action.role == ShortcutRole::History;
           });
}
[[nodiscard]] const LocalShortcut* screenshotShortcut(QStringView id);
[[nodiscard]] bool isScreenshotContext(LocalShortcutContext context);

} // namespace snow_shot::shortcuts
