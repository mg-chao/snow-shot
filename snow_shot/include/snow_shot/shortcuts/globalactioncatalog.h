// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/app/edition.h"
#include <QString>
#include <array>
#include <optional>

namespace snow_shot::presentation {
enum class GlobalShortcutAction {
    Screenshot,
    ScreenshotDelay,
    ScreenshotPinToScreen,
    ScreenshotOcr,
    ScreenshotTranslation,
    ScreenshotCopy,
    ScreenshotFullScreen,
    ScreenshotFocusedWindow,
    ScreenshotRepeatLastCapture,
    ScreenRecord,
    ScreenRecordCopy,
    OpenScreenRecordingFolder,
    OpenCaptureHistory,
    OpenSettings,
    PinClipboardContent,
    TranslateSelectedText,
    PinSelectedFiles,
    RestoreLastClosedWindows,
    ToggleGlobalShortcuts,
    ToggleDisableOnFocusedFullscreenWindow,
    OpenPinToScreenManagement,
    GlobalCanvas,
    SwitchWindowGroup,
    ScreenshotSave,
    ScreenshotQuickSave,
    HideShowAllWindows,
    StitchSelectedImages,
    SplitSelectedImages,
    ScreenshotOcrCopy,
    ToggleWindowUnderCursorAlwaysOnTop,
    ScreenshotScrolling,
    EditSelectedImages,
    ToggleGlobalMouse,
    CompressSelectedImages,
    ScreenshotPinWindowToScreen,
    RadialMenu,
};

enum class GlobalActionFamily { Screenshot, PinToScreen, ScreenRecording };
enum class InitialActionPermission { None, ScreenRecording, Accessibility };

struct GlobalActionTraits {
    GlobalShortcutAction action;
    const char* configurationKey;
    std::optional<GlobalActionFamily> family;
    InitialActionPermission permission;
    const char* floatingToolbarId = nullptr;
};

// Stable action metadata. Origins and execution stay with application
// routing; final recording options are checked by the recording owner at start.
inline constexpr auto globalActionTraitsCatalog = [] {
    using A = GlobalShortcutAction;
    using F = GlobalActionFamily;
    using P = InitialActionPermission;
    return std::array{
        GlobalActionTraits{A::Screenshot, "global_shortcuts/screenshot", F::Screenshot,
                           P::ScreenRecording, "screenshot"},
        GlobalActionTraits{A::ScreenshotDelay, "global_shortcuts/screenshot_delay", F::Screenshot,
                           P::ScreenRecording, "screenshot-delay"},
        GlobalActionTraits{A::ScreenshotPinToScreen, "global_shortcuts/screenshot_fixed",
                           F::PinToScreen, P::ScreenRecording, "pin-to-screen"},
        GlobalActionTraits{A::ScreenshotOcr, "global_shortcuts/screenshot_ocr", F::Screenshot,
                           P::ScreenRecording, "text-recognition"},
        GlobalActionTraits{A::ScreenshotTranslation, "global_shortcuts/screenshot_translation",
                           F::Screenshot, P::ScreenRecording, "text-translation"},
        GlobalActionTraits{A::ScreenshotCopy, "global_shortcuts/screenshot_copy", F::Screenshot,
                           P::ScreenRecording},
        GlobalActionTraits{A::ScreenshotFullScreen, "global_shortcuts/screenshot_full_screen",
                           F::Screenshot, P::ScreenRecording},
        GlobalActionTraits{A::ScreenshotFocusedWindow, "global_shortcuts/screenshot_focused_window",
                           F::Screenshot, P::ScreenRecording},
        GlobalActionTraits{A::ScreenshotRepeatLastCapture,
                           "global_shortcuts/screenshot_repeat_last_capture", F::Screenshot,
                           P::ScreenRecording},
        GlobalActionTraits{A::ScreenRecord, "global_shortcuts/screen_record", F::ScreenRecording,
                           P::None, "record-screen"},
        GlobalActionTraits{A::ScreenRecordCopy, "global_shortcuts/screen_record_copy",
                           F::ScreenRecording, P::None},
        GlobalActionTraits{A::OpenScreenRecordingFolder,
                           "global_shortcuts/open_screen_recording_folder",
                           {},
                           P::None},
        GlobalActionTraits{A::OpenCaptureHistory,
                           "global_shortcuts/open_capture_history",
                           {},
                           P::None,
                           "screenshot-history"},
        GlobalActionTraits{A::OpenSettings, "global_shortcuts/open_settings", {}, P::None},
        GlobalActionTraits{A::PinClipboardContent, "global_shortcuts/pin_clipboard_content",
                           F::PinToScreen, P::None},
        GlobalActionTraits{A::TranslateSelectedText,
                           "global_shortcuts/translate_selected_text",
                           {},
                           P::Accessibility},
        GlobalActionTraits{A::PinSelectedFiles, "global_shortcuts/pin_selected_files",
                           F::PinToScreen, P::None},
        GlobalActionTraits{A::RestoreLastClosedWindows,
                           "global_shortcuts/restore_last_closed_windows", F::PinToScreen, P::None},
        GlobalActionTraits{
            A::ToggleGlobalShortcuts, "global_shortcuts/toggle_global_hotkeys", {}, P::None},
        GlobalActionTraits{A::ToggleDisableOnFocusedFullscreenWindow,
                           "global_shortcuts/toggle_disable_on_focused_fullscreen_window",
                           {},
                           P::None},
        GlobalActionTraits{A::OpenPinToScreenManagement,
                           "global_shortcuts/open_pin_to_screen_management",
                           {},
                           P::None},
        GlobalActionTraits{
            A::GlobalCanvas, "global_shortcuts/global_canvas", {}, P::None, "global-canvas"},
        GlobalActionTraits{
            A::SwitchWindowGroup, "global_shortcuts/switch_window_group", {}, P::None},
        GlobalActionTraits{A::ScreenshotSave, "global_shortcuts/screenshot_save", F::Screenshot,
                           P::ScreenRecording, "save-as-file"},
        GlobalActionTraits{A::ScreenshotQuickSave, "global_shortcuts/screenshot_quick_save",
                           F::Screenshot, P::ScreenRecording},
        GlobalActionTraits{A::HideShowAllWindows, "global_shortcuts/hide_show_all_windows",
                           F::PinToScreen, P::None},
        GlobalActionTraits{A::StitchSelectedImages,
                           "global_shortcuts/stitch_selected_images",
                           {},
                           P::None,
                           "stitch-selected-images"},
        GlobalActionTraits{A::SplitSelectedImages,
                           "global_shortcuts/split_selected_images",
                           {},
                           P::None,
                           "split-selected-images"},
        GlobalActionTraits{A::ScreenshotOcrCopy, "global_shortcuts/screenshot_ocr_copy",
                           F::Screenshot, P::ScreenRecording},
        GlobalActionTraits{A::ToggleWindowUnderCursorAlwaysOnTop,
                           "global_shortcuts/toggle_window_under_cursor_always_on_top",
                           {},
                           P::None},
        GlobalActionTraits{A::ScreenshotScrolling, "global_shortcuts/screenshot_scrolling",
                           F::Screenshot, P::ScreenRecording, "scrolling-screenshot"},
        GlobalActionTraits{A::EditSelectedImages,
                           "global_shortcuts/edit_selected_images",
                           {},
                           P::None,
                           "edit-selected-images"},
        GlobalActionTraits{
            A::ToggleGlobalMouse, "global_shortcuts/toggle_global_mouse", {}, P::None},
        GlobalActionTraits{
            A::CompressSelectedImages, "global_shortcuts/compress_selected_images", {}, P::None},
        GlobalActionTraits{A::ScreenshotPinWindowToScreen,
                           "global_shortcuts/screenshot_pin_window_to_screen", F::PinToScreen,
                           P::ScreenRecording},
        GlobalActionTraits{A::RadialMenu, "global_shortcuts/radial_menu", {}, P::None}};
}();

static_assert(globalActionTraitsCatalog.size() ==
              static_cast<std::size_t>(GlobalShortcutAction::RadialMenu) + 1);
static_assert([] {
    for (std::size_t index = 0; index < globalActionTraitsCatalog.size(); ++index)
        if (static_cast<std::size_t>(globalActionTraitsCatalog[index].action) != index)
            return false;
    return true;
}());

[[nodiscard]] constexpr const GlobalActionTraits* globalActionTraits(GlobalShortcutAction action) {
    const auto index = static_cast<std::size_t>(action);
    return index < globalActionTraitsCatalog.size() ? &globalActionTraitsCatalog[index] : nullptr;
}

[[nodiscard]] inline QString globalShortcutConfigurationKey(GlobalShortcutAction action) {
    const auto* traits = globalActionTraits(action);
    return traits ? QString::fromLatin1(traits->configurationKey) : QString();
}

[[nodiscard]] constexpr bool globalActionSupportedInBuild(GlobalShortcutAction action) {
    using Action = GlobalShortcutAction;
#ifndef Q_OS_WIN
    if (action == Action::ToggleWindowUnderCursorAlwaysOnTop)
        return false;
#endif
#if !defined(Q_OS_WIN) && !defined(Q_OS_MACOS)
    if (action == Action::ScreenshotPinWindowToScreen)
        return false;
#endif
    if (action == Action::ScreenshotTranslation)
        return app::edition::textTranslation;
    if (action == Action::TranslateSelectedText)
        return app::edition::textTranslation && app::edition::extendedFeatures;
    return globalActionTraits(action) != nullptr;
}

enum class AuxiliaryToolSurface { WheelMenu, FloatingToolbar };

[[nodiscard]] constexpr const char* auxiliaryGlobalToolId(GlobalShortcutAction action,
                                                          AuxiliaryToolSurface surface) {
    using Action = GlobalShortcutAction;
    if (!globalActionSupportedInBuild(action) || action == Action::RadialMenu ||
        action == Action::OpenSettings ||
        (surface == AuxiliaryToolSurface::FloatingToolbar &&
         action == Action::ToggleWindowUnderCursorAlwaysOnTop))
        return nullptr;

    const auto& traits = *globalActionTraits(action);
    if (surface == AuxiliaryToolSurface::FloatingToolbar && traits.floatingToolbarId)
        return traits.floatingToolbarId;
    return traits.configurationKey;
}

} // namespace snow_shot::presentation
