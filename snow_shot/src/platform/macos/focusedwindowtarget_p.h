// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/platform/focusedfullscreenwindow.h"
#include "screenshotwindowtarget_p.h"

namespace snow_shot::platform::detail {

inline WindowTarget focusedRuleWindowTarget(CFArrayRef windows, pid_t owner,
                                            FullscreenWindowFilter required) {
    if (required != FullscreenWindowFilter::None)
        return focusedWindowTarget(windows, owner);

    // A listed app can have only a floating, modal or utility panel. Count the
    // application window levels, excluding desktop surfaces and menu overlays.
    const auto normal = CGWindowLevelForKey(kCGNormalWindowLevelKey);
    const auto utility = CGWindowLevelForKey(kCGUtilityWindowLevelKey);
    return selectWindowTarget(windows, nullptr, [=](CGWindowID, pid_t pid, int layer) {
        return pid == owner && layer >= normal && layer <= utility;
    });
}

} // namespace snow_shot::platform::detail
