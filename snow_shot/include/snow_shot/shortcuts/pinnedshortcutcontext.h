#pragma once

#include "snow_shot/shortcuts/localshortcutcontext.h"

namespace snow_shot::shortcuts {
inline bool isPinnedEditorShortcut(QStringView key) {
    const auto* command = localShortcut(key);
    return command &&
           command->targets.testAnyFlags(ShortcutTarget::Canvas | ShortcutTarget::PinnedEditor);
}

inline bool isPinnedWindowShortcut(QStringView key) {
    const auto* command = localShortcut(key);
    return command && command->isPinWindowCommand();
}

} // namespace snow_shot::shortcuts
