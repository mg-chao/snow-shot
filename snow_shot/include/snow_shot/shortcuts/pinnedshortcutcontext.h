// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QFlags>
#include <QStringView>

namespace snow_shot::shortcuts {
enum class PinMode { View = 1, Annotation = 2, Playback = 4 };
Q_DECLARE_FLAGS(PinModes, PinMode)
Q_DECLARE_OPERATORS_FOR_FLAGS(PinModes)
inline constexpr auto staticPinModes = PinMode::View | PinMode::Annotation;
inline constexpr auto allPinModes = staticPinModes | PinMode::Playback;

inline PinModes pinnedShortcutModes(QStringView id) {
    if (id == u"toggle_playback" || id == u"next_frame" || id == u"previous_frame" ||
        id.endsWith(u"playback_speed"))
        return PinMode::Playback;
    if (id == u"drawing_mode" || id == u"resize_window")
        return staticPinModes;
    return allPinModes;
}

inline bool pinnedShortcutActionsMayConflict(QStringView first, QStringView second) {
    return pinnedShortcutModes(first).testAnyFlags(pinnedShortcutModes(second));
}
} // namespace snow_shot::shortcuts
