// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/shortcuts/pinnedshortcutcontext.h"
#include "snow_shot/shortcuts/screenshotshortcutcontext.h"
#include "snow_shot/shortcuts/sharedshortcut.h"

namespace snow_shot::shortcuts {
inline bool localShortcutKeysMayConflict(QStringView first, QStringView second) {
    const auto firstSplit = first.indexOf(u'/');
    const auto secondSplit = second.indexOf(u'/');
    const auto firstScope = first.first(firstSplit);
    const auto secondScope = second.first(secondSplit);
    const auto firstId = first.sliced(firstSplit + 1);
    const auto secondId = second.sliced(secondSplit + 1);
    if (firstScope == secondScope) {
        if (firstScope == u"screenshot_shortcuts")
            return screenshotShortcutActionsMayConflict(firstId, secondId);
        if (firstScope == u"pin_to_screen_shortcuts")
            return pinnedShortcutActionsMayConflict(firstId, secondId);
        return true;
    }
    const auto overlapsPin = [](QStringView scope, QStringView id, QStringView otherScope,
                                QStringView otherId) {
        if (scope != u"screenshot_shortcuts" || otherScope != u"pin_to_screen_shortcuts")
            return false;
        const auto* shared = sharedShortcut(id);
        const auto modes = shared                    ? shared->pinModes
                           : isPinnedOcrShortcut(id) ? staticPinModes
                                                     : PinModes{};
        return modes.testAnyFlags(pinnedShortcutModes(otherId));
    };
    return overlapsPin(firstScope, firstId, secondScope, secondId) ||
           overlapsPin(secondScope, secondId, firstScope, firstId);
}
} // namespace snow_shot::shortcuts
