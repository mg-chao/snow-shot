// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/platform/applicationpath.h"
#include "snow_shot/platform/focusedfullscreenwindow.h"

namespace snow_shot::platform::detail {

// Query one foreground owner lazily. A listed app still needs a visible window, but
// removes all geometry and game requirements. Focus may change during native queries.
template <typename ReadPath, typename CheckWindow, typename StillFocused>
[[nodiscard]] WindowMatch
matchesFocusedWindowRules(qint64 processId, const FocusedWindowRules& rules, ReadPath readPath,
                          CheckWindow checkVisibleWindow, StillFocused stillFocused) {
    bool matched = false;
    if (isExternalFocusedWindowProcess(processId)) {
        const auto key = rules.appPaths.isEmpty() ? QString() : applicationPathKey(readPath());
        const bool listed = !key.isEmpty() && rules.appPaths.contains(key);
        if (listed || rules.fullscreen != FullscreenWindowFilter::None)
            matched = checkVisibleWindow(listed ? FullscreenWindowFilter::None : rules.fullscreen);
    }
    // Negative results can be stale too, including a path miss before checking geometry.
    if (!stillFocused())
        return WindowMatch::Stale;
    return matched ? WindowMatch::Matched : WindowMatch::Unmatched;
}

} // namespace snow_shot::platform::detail
