#pragma once

#include "snow_shot/shortcuts/localshortcutcontext.h"

namespace snow_shot::shortcuts {
inline constexpr QStringView pinnedResizeKey = u"pin_to_screen_shortcuts/resize_window";

inline bool isPinnedEditorShortcut(QStringView key) {
    const auto* command = screenshotShortcutForKey(key);
    return key == pinnedResizeKey || isCanvasShortcut(key) ||
           (command && command->targetsWindow(ShortcutTarget::PinnedEditor));
}

inline bool isPinnedWindowShortcut(QStringView key) {
    const auto* command = screenshotShortcutForKey(key);
    return key.startsWith(u"pin_to_screen_shortcuts/") ||
           (command && (command->targetsWindow(ShortcutTarget::PinnedWindow) ||
                        command->targetsWindow(ShortcutTarget::PinnedPlayback)));
}

inline bool displacesPinShortcut(QStringView key) {
    const auto* command = screenshotShortcutForKey(key);
    return command && command->displacesPinShortcut();
}

// Animated pins and static-content editing never handle these commands at the same time.
inline bool isPinnedPlaybackShortcut(QStringView id) {
    return id == QStringLiteral("toggle_playback") || id == QStringLiteral("next_frame") ||
           id == QStringLiteral("previous_frame") || id.endsWith(QStringLiteral("playback_speed"));
}

inline bool isPinnedStillImageShortcut(QStringView id) {
    return id == u"drawing_mode" || id == u"resize_window";
}

inline bool pinnedShortcutActionsMayConflict(QStringView first, QStringView second) {
    return !((isPinnedPlaybackShortcut(first) && isPinnedStillImageShortcut(second)) ||
             (isPinnedPlaybackShortcut(second) && isPinnedStillImageShortcut(first)));
}
} // namespace snow_shot::shortcuts
