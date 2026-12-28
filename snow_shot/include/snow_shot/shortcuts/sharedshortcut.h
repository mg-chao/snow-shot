// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/shortcuts/pinnedshortcutcontext.h"

#include <algorithm>

namespace snow_shot::shortcuts {
// These actions always use screenshot_shortcuts/<id>. Hosts own activation, priority and output.
struct SharedShortcut {
    QStringView id;
    bool imageEditor;
    PinModes pinModes;
    bool screenshotEnter = false;
};

inline constexpr SharedShortcut sharedShortcuts[] = {
    {u"copy_to_clipboard", true, allPinModes, true}, {u"save_as_file", true, allPinModes},
    {u"quick_save", true, PinMode::Annotation},      {u"print", true, allPinModes},
    {u"upload_to_cloud", true, allPinModes},         {u"open_in_another_app", true, allPinModes},
    {u"image_editing", false, allPinModes},          {u"pin_to_screen", true, {}},
    {u"move_cursor_up", false, allPinModes},         {u"move_cursor_down", false, allPinModes},
    {u"move_cursor_left", false, allPinModes},       {u"move_cursor_right", false, allPinModes},
};

inline const SharedShortcut* sharedShortcut(QStringView id) {
    const auto it = std::ranges::find(sharedShortcuts, id, &SharedShortcut::id);
    return it == std::end(sharedShortcuts) ? nullptr : it;
}

inline bool isSharedShortcut(QStringView id) {
    return sharedShortcut(id) != nullptr;
}

inline bool sharedOnPin(QStringView id) {
    const auto* action = sharedShortcut(id);
    return action && action->pinModes;
}

inline bool isPinnedOcrShortcut(QStringView id) {
    return id == u"text_recognition" || id == u"text_recognition_copy";
}

// Recognition and tool commands keep their own settings sections and activation priorities.
inline bool isAnnotationRecognitionShortcut(QStringView id) {
    return id == u"table_recognition" || id == u"qr_code_recognition" || id == u"text_translation";
}

inline bool imageEditorShortcut(QStringView id) {
    const auto* action = sharedShortcut(id);
    return action ? action->imageEditor
                  : id == u"move_tool" || isPinnedOcrShortcut(id) ||
                        isAnnotationRecognitionShortcut(id);
}
} // namespace snow_shot::shortcuts
