// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QFlags>
#include <QString>
#include <algorithm>

namespace snow_shot::shortcuts {

// Targets are registration owners. Canvas runs in every canvas host, including recording
// and global canvas. PinnedWindow covers viewing and editing still images.
enum class ShortcutTarget {
    Screenshot = 1,
    PinnedWindow = 2,
    PinnedEditor = 4,
    ImageEditor = 8,
    Canvas = 16,
    PinnedPlayback = 32,
};
Q_DECLARE_FLAGS(ShortcutTargets, ShortcutTarget)
Q_DECLARE_OPERATORS_FOR_FLAGS(ShortcutTargets)

enum class ShortcutSection { Screenshot, Shared };
// Explicit pin assignments historically took precedence over OCR on static images.
enum class PinConflict { PreferShared, PreferPin };

struct ScreenshotShortcut {
    QStringView id;
    ShortcutTargets targets;
    ShortcutSection section = ShortcutSection::Screenshot;
    PinConflict pinConflict = PinConflict::PreferShared;

    constexpr bool targetsWindow(ShortcutTarget target) const {
        return targets.testFlag(target);
    }

    constexpr bool displacesPinShortcut() const {
        return pinConflict == PinConflict::PreferShared &&
               (targetsWindow(ShortcutTarget::PinnedWindow) ||
                targetsWindow(ShortcutTarget::PinnedPlayback));
    }

    QString key() const {
        return QStringLiteral("screenshot_shortcuts/") + id;
    }
};

namespace screenshot_catalog {
using Target = ShortcutTarget;
inline constexpr auto captureAndPin =
    Target::Screenshot | Target::PinnedWindow | Target::PinnedPlayback;
inline constexpr auto allImages = captureAndPin | Target::ImageEditor;
inline constexpr auto stillImages = Target::Screenshot | Target::PinnedWindow | Target::ImageEditor;
inline constexpr ScreenshotShortcut commands[] = {
    {u"move_tool", Target::Screenshot | Target::ImageEditor},
    {u"move_entire_selection", Target::Screenshot},
    {u"keep_selection_width_and_height_consistent", Target::Screenshot},
    {u"selection_aspect_ratio_snap", Target::Screenshot},
    {u"switch_selection_between_window_and_window_sub_element", Target::Screenshot},
    {u"next_selection_type", Target::Screenshot},
    {u"previous_selection_type", Target::Screenshot},
    {u"previous_screenshot_history", Target::Screenshot},
    {u"next_screenshot_history", Target::Screenshot},
    {u"duplicate_latest_region", Target::Screenshot},
    {u"add_screenshot_region", Target::Screenshot},
    {u"subtract_screenshot_region", Target::Screenshot},
    {u"select_previously_selected_area", Target::Screenshot},
    {u"select_next_previously_selected_area", Target::Screenshot},
    {u"recapture", Target::Screenshot},
    {u"toggle_cursor_visibility", Target::Screenshot},
    {u"copy_color", Target::Screenshot},
    {u"toggle_coordinate_mode", Target::Screenshot},
    {u"toggle_guides", Target::Screenshot},
    {u"table_recognition", Target::Screenshot | Target::PinnedEditor | Target::ImageEditor},
    {u"qr_code_recognition", Target::Screenshot | Target::PinnedEditor | Target::ImageEditor},
    {u"video_recording", Target::Screenshot},
    {u"text_recognition", stillImages, ShortcutSection::Screenshot, PinConflict::PreferPin},
    {u"text_recognition_copy", stillImages, ShortcutSection::Screenshot, PinConflict::PreferPin},
    {u"text_translation", Target::Screenshot | Target::PinnedEditor | Target::ImageEditor},
    {u"scrolling_screenshot", Target::Screenshot},
    {u"pin_window_to_screen", Target::Screenshot},
    {u"cancel_screenshot", Target::Screenshot},
    {u"undo", Target::Canvas},
    {u"redo", Target::Canvas},
    {u"copy_to_clipboard", allImages, ShortcutSection::Shared},
    {u"save_as_file", allImages, ShortcutSection::Shared},
    {u"quick_save", allImages, ShortcutSection::Shared},
    {u"print", allImages, ShortcutSection::Shared},
    {u"upload_to_cloud", allImages, ShortcutSection::Shared},
    {u"open_in_another_app", allImages, ShortcutSection::Shared},
    {u"image_editing", captureAndPin, ShortcutSection::Shared},
    {u"pin_to_screen", Target::Screenshot | Target::ImageEditor, ShortcutSection::Shared},
    {u"move_cursor_up", captureAndPin, ShortcutSection::Shared},
    {u"move_cursor_down", captureAndPin, ShortcutSection::Shared},
    {u"move_cursor_left", captureAndPin, ShortcutSection::Shared},
    {u"move_cursor_right", captureAndPin, ShortcutSection::Shared},
};
} // namespace screenshot_catalog

inline constexpr auto& screenshotShortcuts = screenshot_catalog::commands;

inline constexpr const ScreenshotShortcut* screenshotShortcut(QStringView id) {
    const auto it = std::ranges::find(screenshotShortcuts, id, &ScreenshotShortcut::id);
    return it == std::end(screenshotShortcuts) ? nullptr : it;
}

inline constexpr const ScreenshotShortcut* screenshotShortcutForKey(QStringView key) {
    constexpr QStringView prefix = u"screenshot_shortcuts/";
    return key.startsWith(prefix) ? screenshotShortcut(key.sliced(prefix.size())) : nullptr;
}

inline constexpr bool isSharedShortcut(QStringView id) {
    const auto* command = screenshotShortcut(id);
    return command && command->section == ShortcutSection::Shared;
}
} // namespace snow_shot::shortcuts
