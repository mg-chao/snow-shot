#pragma once

#include "snow_shot/shortcuts/localshortcutcontext.h"

#include <QStringList>

namespace snow_shot::shortcuts {
inline constexpr QStringView pinnedResizeKey = u"pin_to_screen_shortcuts/resize_window";

// In addition to canvas history, these screenshot commands run only during pin editing.
inline const QStringList pinnedEditActions = {QStringLiteral("table_recognition"),
                                              QStringLiteral("qr_code_recognition"),
                                              QStringLiteral("text_translation")};

inline bool isPinnedEditorShortcut(QStringView key) {
    return key == pinnedResizeKey || isCanvasShortcut(key) ||
           (key.startsWith(u"screenshot_shortcuts/") &&
            pinnedEditActions.contains(key.sliced(key.indexOf(u'/') + 1)));
}

// Animated pins and static-content editing never handle these commands at the same time.
inline bool isPinnedPlaybackShortcut(QStringView id) {
    return id == QStringLiteral("toggle_playback") || id == QStringLiteral("next_frame") ||
           id == QStringLiteral("previous_frame") || id.endsWith(QStringLiteral("playback_speed"));
}

inline bool pinnedShortcutActionsMayConflict(QStringView first, QStringView second) {
    const auto staticContent = [](QStringView id) {
        return id == QStringLiteral("drawing_mode") || id == QStringLiteral("resize_window");
    };
    return !((isPinnedPlaybackShortcut(first) && staticContent(second)) ||
             (isPinnedPlaybackShortcut(second) && staticContent(first)));
}
} // namespace snow_shot::shortcuts
