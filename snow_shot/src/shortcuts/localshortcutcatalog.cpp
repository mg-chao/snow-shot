// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/shortcuts/localshortcutcatalog.h"
#include "snow_shot/shortcuts/screenshotshortcut.h"

#include <QHash>

namespace snow_shot::shortcuts {
namespace {
using Category = LocalShortcutCategory;
using Context = LocalShortcutContext;
using Target = ShortcutTarget;
using Role = ShortcutRole;

constexpr auto captureAndPin = Target::Screenshot | Target::PinnedWindow | Target::PinnedPlayback;
constexpr auto allImages = captureAndPin | Target::ImageEditor;
constexpr auto stillImages = Target::Screenshot | Target::PinnedWindow | Target::ImageEditor;
constexpr auto pins = Target::PinnedWindow | Target::PinnedPlayback;

constexpr LocalShortcut commands[] = {
    {u"screenshot_shortcuts/move_tool", Target::Screenshot | Target::ImageEditor,
     Category::Screenshot, Role::Capture},
    {u"screenshot_shortcuts/move_entire_selection", Target::Screenshot, Category::Screenshot,
     Role::Selection},
    {u"screenshot_shortcuts/keep_selection_width_and_height_consistent", Target::Screenshot,
     Category::Screenshot, Role::SelectionGesture},
    {u"screenshot_shortcuts/selection_aspect_ratio_snap", Target::Screenshot, Category::Screenshot,
     Role::SelectionGesture},
    {u"screenshot_shortcuts/switch_selection_between_window_and_window_sub_element",
     Target::Screenshot, Category::Screenshot, Role::SmartSelection},
    {u"screenshot_shortcuts/next_selection_type", Target::Screenshot, Category::Screenshot,
     Role::Selection},
    {u"screenshot_shortcuts/previous_selection_type", Target::Screenshot, Category::Screenshot,
     Role::Selection},
    {u"screenshot_shortcuts/previous_screenshot_history", Target::Screenshot, Category::Screenshot,
     Role::Selection},
    {u"screenshot_shortcuts/next_screenshot_history", Target::Screenshot, Category::Screenshot,
     Role::Selection},
    {u"screenshot_shortcuts/duplicate_latest_region", Target::Screenshot, Category::Screenshot,
     Role::DuplicateRegion},
    {u"screenshot_shortcuts/add_screenshot_region", Target::Screenshot, Category::Screenshot,
     Role::Selection},
    {u"screenshot_shortcuts/subtract_screenshot_region", Target::Screenshot, Category::Screenshot,
     Role::Selection},
    {u"screenshot_shortcuts/select_previously_selected_area", Target::Screenshot,
     Category::Screenshot, Role::SelectionHistory},
    {u"screenshot_shortcuts/select_next_previously_selected_area", Target::Screenshot,
     Category::Screenshot, Role::SelectionHistory},
    {u"screenshot_shortcuts/recapture", Target::Screenshot, Category::Screenshot, Role::Selection},
    {u"screenshot_shortcuts/toggle_cursor_visibility", Target::Screenshot, Category::Screenshot,
     Role::Capture},
    {u"screenshot_shortcuts/copy_color", Target::Screenshot, Category::Screenshot, Role::Selection},
    {u"screenshot_shortcuts/toggle_coordinate_mode", Target::Screenshot, Category::Screenshot,
     Role::Selection},
    {u"screenshot_shortcuts/toggle_guides", Target::Screenshot, Category::Screenshot,
     Role::Capture},
    {u"screenshot_shortcuts/table_recognition",
     Target::Screenshot | Target::PinnedEditor | Target::ImageEditor, Category::ImageRecognition,
     Role::Recognition},
    {u"screenshot_shortcuts/qr_code_recognition",
     Target::Screenshot | Target::PinnedEditor | Target::ImageEditor, Category::ImageRecognition,
     Role::Recognition},
    {u"screenshot_shortcuts/video_recording", Target::Screenshot, Category::Screenshot,
     Role::Capture},
    {u"screenshot_shortcuts/text_recognition", stillImages, Category::ImageRecognition,
     Role::Recognition},
    {u"screenshot_shortcuts/text_recognition_copy", stillImages, Category::ImageRecognition,
     Role::Recognition},
    {u"screenshot_shortcuts/text_translation",
     Target::Screenshot | Target::PinnedEditor | Target::ImageEditor, Category::ImageRecognition,
     Role::Recognition},
    {u"screenshot_shortcuts/scrolling_screenshot", Target::Screenshot, Category::Screenshot,
     Role::Capture},
    {u"screenshot_shortcuts/pin_window_to_screen", Target::Screenshot, Category::Screenshot,
     Role::Capture},
    {u"screenshot_shortcuts/cancel_screenshot", Target::Screenshot, Category::Screenshot,
     Role::Capture},
    {u"screenshot_shortcuts/undo", Target::Canvas, Category::Annotation, Role::History},
    {u"screenshot_shortcuts/redo", Target::Canvas, Category::Annotation, Role::History},
    {u"screenshot_shortcuts/copy_to_clipboard", allImages | Target::PinnedLive, Category::General,
     Role::Shared},
    {u"screenshot_shortcuts/save_as_file", allImages | Target::PinnedLive, Category::General,
     Role::Shared},
    {u"screenshot_shortcuts/quick_save", allImages, Category::General, Role::Shared},
    {u"screenshot_shortcuts/print", allImages, Category::General, Role::Shared},
    {u"screenshot_shortcuts/upload_to_cloud", allImages, Category::General, Role::Shared},
    {u"screenshot_shortcuts/open_in_another_app", allImages, Category::General, Role::Shared},
    {u"screenshot_shortcuts/image_editing", captureAndPin | Target::PinnedLive, Category::General,
     Role::Shared},
    {u"screenshot_shortcuts/pin_to_screen", Target::Screenshot | Target::ImageEditor,
     Category::General, Role::Shared},
    {u"screenshot_shortcuts/move_cursor_up", captureAndPin | Target::PinnedLive, Category::General,
     Role::Cursor},
    {u"screenshot_shortcuts/move_cursor_down", captureAndPin | Target::PinnedLive,
     Category::General, Role::Cursor},
    {u"screenshot_shortcuts/move_cursor_left", captureAndPin | Target::PinnedLive,
     Category::General, Role::Cursor},
    {u"screenshot_shortcuts/move_cursor_right", captureAndPin | Target::PinnedLive,
     Category::General, Role::Cursor},

    {u"drawing_shortcuts/select", Target::Canvas, Category::Annotation, Role::Tool},
    {u"drawing_shortcuts/shape", Target::Canvas, Category::Annotation, Role::Tool},
    {u"drawing_shortcuts/arrow", Target::Canvas, Category::Annotation, Role::Tool},
    {u"drawing_shortcuts/brush", Target::Canvas, Category::Annotation, Role::Tool},
    {u"drawing_shortcuts/highlight", Target::Canvas, Category::Annotation, Role::Tool},
    {u"drawing_shortcuts/text", Target::Canvas, Category::Annotation, Role::Tool},
    {u"drawing_shortcuts/serial_number", Target::Canvas, Category::Annotation, Role::Tool},
    {u"drawing_shortcuts/filter", Target::Canvas, Category::Annotation, Role::Tool},
    {u"drawing_shortcuts/eraser", Target::Canvas, Category::Annotation, Role::Tool},
    {u"drawing_shortcuts/watermark", Target::Canvas, Category::Annotation, Role::Tool},
    {u"drawing_shortcuts/line", Target::Canvas, Category::Annotation, Role::Tool},
    {u"drawing_shortcuts/spotlight", Target::Canvas, Category::Annotation, Role::Tool},
    {u"drawing_shortcuts/distance", Target::Canvas, Category::Annotation, Role::Tool},
    {u"drawing_shortcuts/angle", Target::Canvas, Category::Annotation, Role::Tool},
    {u"drawing_shortcuts/bracket", Target::Canvas, Category::Annotation, Role::Tool},
    {u"drawing_shortcuts/magnifier", Target::Canvas, Category::Annotation, Role::Tool},
    {u"drawing_shortcuts/reset_canvas", Target::Canvas, Category::Annotation, Role::Tool},
    {u"drawing_shortcuts/speech_bubble", Target::Canvas, Category::Annotation, Role::Tool},
    {u"drawing_shortcuts/cycle_annotation_tool_options", Target::Canvas, Category::Annotation,
     Role::ToolOptions},

    {u"pin_to_screen_shortcuts/copy_original_content", pins, Category::PinToScreen, Role::Window},
    {u"pin_to_screen_shortcuts/copy_to_clipboard_and_close", pins | Target::PinnedLive,
     Category::PinToScreen, Role::Window},
    {u"pin_to_screen_shortcuts/copy_text_to_clipboard", pins, Category::PinToScreen, Role::Window},
    {u"pin_to_screen_shortcuts/drawing_mode", Target::PinnedWindow, Category::PinToScreen,
     Role::Window},
    {u"pin_to_screen_shortcuts/resize_window", Target::PinnedEditor, Category::PinToScreen,
     Role::Resize},
    {u"pin_to_screen_shortcuts/toggle_playback", Target::PinnedPlayback, Category::PinToScreen,
     Role::Window},
    {u"pin_to_screen_shortcuts/next_frame", Target::PinnedPlayback, Category::PinToScreen,
     Role::Window},
    {u"pin_to_screen_shortcuts/previous_frame", Target::PinnedPlayback, Category::PinToScreen,
     Role::Window},
    {u"pin_to_screen_shortcuts/decrease_playback_speed", Target::PinnedPlayback,
     Category::PinToScreen, Role::Window},
    {u"pin_to_screen_shortcuts/increase_playback_speed", Target::PinnedPlayback,
     Category::PinToScreen, Role::Window},
    {u"pin_to_screen_shortcuts/reset_playback_speed", Target::PinnedPlayback, Category::PinToScreen,
     Role::Window},
    {u"pin_to_screen_shortcuts/thumbnail_mode", pins, Category::PinToScreen, Role::Window},
    {u"pin_to_screen_shortcuts/hide_to_top", pins, Category::PinToScreen, Role::Window},
    {u"pin_to_screen_shortcuts/toggle_click_through", pins | Target::PinnedLive,
     Category::PinToScreen, Role::Window},
    {u"pin_to_screen_shortcuts/toggle_lock", pins | Target::PinnedLive, Category::PinToScreen,
     Role::Window},
    {u"pin_to_screen_shortcuts/always_on_top", pins | Target::PinnedLive, Category::PinToScreen,
     Role::Window},
    {u"pin_to_screen_shortcuts/show_border", pins | Target::PinnedLive, Category::PinToScreen,
     Role::Window},
    {u"pin_to_screen_shortcuts/show_shadow", pins | Target::PinnedLive, Category::PinToScreen,
     Role::Window},
    {u"pin_to_screen_shortcuts/close_window", pins | Target::PinnedLive, Category::PinToScreen,
     Role::Window},
    {u"pin_to_screen_shortcuts/destroy_window", pins, Category::PinToScreen, Role::Window},
    {u"pin_to_screen_shortcuts/increase_opacity", pins | Target::PinnedLive, Category::PinToScreen,
     Role::Window},
    {u"pin_to_screen_shortcuts/decrease_opacity", pins | Target::PinnedLive, Category::PinToScreen,
     Role::Window},
    {u"pin_to_screen_shortcuts/increase_scale", pins | Target::PinnedLive, Category::PinToScreen,
     Role::Window},
    {u"pin_to_screen_shortcuts/decrease_scale", pins | Target::PinnedLive, Category::PinToScreen,
     Role::Window},
    {u"pin_to_screen_shortcuts/rotate_clockwise", pins | Target::PinnedLive, Category::PinToScreen,
     Role::Window},
    {u"pin_to_screen_shortcuts/rotate_counterclockwise", pins | Target::PinnedLive,
     Category::PinToScreen, Role::Window},
    {u"pin_to_screen_shortcuts/flip_horizontal", pins | Target::PinnedLive, Category::PinToScreen,
     Role::Window},
    {u"pin_to_screen_shortcuts/flip_vertical", pins | Target::PinnedLive, Category::PinToScreen,
     Role::Window},
    {u"pin_to_screen_shortcuts/reset_transform", pins | Target::PinnedLive, Category::PinToScreen,
     Role::Window},
    {u"pin_to_screen_shortcuts/split_image", pins | Target::PinnedLive, Category::PinToScreen,
     Role::Window},
    {u"pin_to_screen_shortcuts/image_compression", pins | Target::PinnedLive, Category::PinToScreen,
     Role::Window},
    {u"pin_to_screen_shortcuts/apply_crop", pins | Target::PinnedLive, Category::PinToScreen,
     Role::Window},
    {u"pin_to_screen_shortcuts/cancel_crop", pins | Target::PinnedLive, Category::PinToScreen,
     Role::Window},
    {u"pin_to_screen_shortcuts/show_all_windows", pins, Category::PinToScreen, Role::Window},
    {u"pin_to_screen_shortcuts/hide_other_windows", pins, Category::PinToScreen, Role::Window},
    {u"pin_to_screen_shortcuts/close_other_windows", pins, Category::PinToScreen, Role::Window},
    {u"pin_to_screen_shortcuts/close_all_windows", pins, Category::PinToScreen, Role::Window},
    {u"pin_to_screen_shortcuts/batch_select_all", pins, Category::PinToScreen, Role::Window},
    {u"pin_to_screen_shortcuts/batch_image_stitching", pins, Category::PinToScreen, Role::Window},
    {u"pin_to_screen_shortcuts/batch_copy_files_to_clipboard", pins, Category::PinToScreen,
     Role::Window},
    {u"pin_to_screen_shortcuts/batch_save_as_file", pins, Category::PinToScreen, Role::Window},

    {u"screen_recording_shortcuts/export", Target::Recording, Category::ScreenRecording,
     Role::Stop},
    {u"screen_recording_shortcuts/toggle_recording", Target::Recording, Category::ScreenRecording,
     Role::Recording},
    {u"screen_recording_shortcuts/copy_to_clipboard", Target::Recording, Category::ScreenRecording,
     Role::RecordingCopy},
    {u"screen_recording_shortcuts/end_recording", Target::Recording, Category::ScreenRecording,
     Role::Recording},
    {u"screen_recording_shortcuts/previous_recording_area", Target::Recording,
     Category::ScreenRecording, Role::RecordingHistory},
    {u"screen_recording_shortcuts/next_recording_area", Target::Recording,
     Category::ScreenRecording, Role::RecordingHistory},

    {u"context_menu_shortcuts/pin_to_screen", Target::WindowsContextMenu,
     Category::WindowsContextMenu, Role::Window},
    {u"context_menu_shortcuts/pin_to_screen_and_annotate", Target::WindowsContextMenu,
     Category::WindowsContextMenu, Role::Window},
    {u"context_menu_shortcuts/stitch_images", Target::WindowsContextMenu,
     Category::WindowsContextMenu, Role::Window},
    {u"context_menu_shortcuts/split_images", Target::WindowsContextMenu,
     Category::WindowsContextMenu, Role::Window},
    {u"context_menu_shortcuts/edit_images", Target::WindowsContextMenu,
     Category::WindowsContextMenu, Role::Window},
    {u"context_menu_shortcuts/compress_images", Target::WindowsContextMenu,
     Category::WindowsContextMenu, Role::Window},
};

struct ModeInfo {
    ShortcutTargets targets;
    bool supportsToolOptions = false;
};

constexpr ModeInfo modeInfo(Context::Mode mode) {
    switch (mode) {
    case Context::ScreenshotSelection:
    case Context::ScreenshotMoving:
    case Context::ScreenshotMultiRegion:
    case Context::ScreenshotRecognition:
    case Context::ScreenshotEditing:
        return {Target::Screenshot | Target::Canvas, mode == Context::ScreenshotEditing};
    case Context::PinnedEditing:
        return {Target::PinnedWindow | Target::PinnedEditor | Target::Canvas, true};
    case Context::PinnedView:
        return {Target::PinnedWindow};
    case Context::PinnedPlayback:
        return {Target::PinnedPlayback};
    case Context::PinnedLive:
        return {Target::PinnedLive};
    case Context::ImageEditing:
        return {Target::ImageEditor | Target::Canvas, true};
    case Context::GlobalCanvas:
        return {Target::Canvas, true};
    case Context::RecordingArea:
    case Context::RecordingDrawing:
    case Context::RecordingActive:
    case Context::RecordingPaused:
        return {Target::Recording | Target::Canvas, mode != Context::RecordingArea};
    case Context::RecordingTrim:
        return {Target::Recording};
    case Context::WindowsContextMenu:
        return {Target::WindowsContextMenu};
    case Context::ModeCount:
        break;
    }
    Q_UNREACHABLE();
}

struct CatalogIndex {
    QHash<QStringView, const LocalShortcut*> byKey;
    QHash<std::pair<Category, QStringView>, const LocalShortcut*> byCategory;
    QHash<QStringView, const LocalShortcut*> screenshot;
    QHash<QStringView, const LocalShortcut*> pinned;

    CatalogIndex() {
        for (const auto& action : commands) {
            byKey.insert(action.configurationKey, &action);
            byCategory.insert({action.category, action.id}, &action);
            if (action.isPinWindowCommand())
                pinned.insert(action.id, &action);
        }
        for (const auto& action : screenshotShortcuts())
            screenshot.insert(action.id, &action);
    }
};

const CatalogIndex& catalog() {
    static const CatalogIndex index;
    return index;
}

} // namespace

std::span<const LocalShortcutContext> localShortcutContexts() {
    static const auto contexts = [] {
        QList<Context> result;
        for (int i = 0; i < Context::ModeCount; ++i) {
            const auto mode = static_cast<Context::Mode>(i);
            result.append(Context{mode});
            if (modeInfo(mode).supportsToolOptions)
                result.append(Context{mode, true});
        }
        return result;
    }();
    return contexts;
}

std::span<const LocalShortcut> localShortcuts() {
    return commands;
}

const LocalShortcut* screenshotShortcut(QStringView id) {
    return catalog().screenshot.value(id);
}

const LocalShortcut* pinnedShortcut(QStringView id) {
    return catalog().pinned.value(id);
}

bool isScreenshotContext(Context context) {
    return modeInfo(context.mode).targets.testFlag(Target::Screenshot);
}

const LocalShortcut* localShortcut(QStringView key) {
    return catalog().byKey.value(key);
}

const LocalShortcut* localShortcut(Category category, QStringView id) {
    return catalog().byCategory.value({category, id});
}

bool isApplicationShortcut(QStringView key) {
    const auto* action = localShortcut(key);
    return action && !action->targetsWindow(Target::WindowsContextMenu);
}

LocalShortcutCategory localShortcutCategory(QStringView key) {
    const auto* action = localShortcut(key);
    return action ? action->category : Category::Unknown;
}

QString localShortcutKey(Category category, QStringView id) {
    const auto* action = localShortcut(category, id);
    return action ? action->key() : QString{};
}

bool allowsModifierOnlyShift(QStringView key) {
    const auto* action = localShortcut(key);
    return action && (action->targetsWindow(Target::Screenshot) ||
                      action->targetsWindow(Target::Recording) || action->role == Role::History);
}

bool allowsModifierOnlyAlt(QStringView key) {
    return key == u"screenshot_shortcuts/toggle_guides";
}

bool LocalShortcut::isPinWindowCommand() const {
    // Resize is registered by the window but only enabled in the pin editor.
    return targets.testAnyFlags(pins | Target::PinnedLive) || role == Role::Resize;
}

bool LocalShortcut::displacesPinShortcut() const {
    return (role == Role::Shared || role == Role::Cursor) && targets.testAnyFlags(pins);
}

int LocalShortcut::priority(Context context) const {
    // The ordering is local to a host. Equal ranks mean a conflict only if
    // both commands are eligible and neither is outranked in that mode.
    enum Rank {
        Inactive,
        PinnedRecognition,
        WindowAction,
        ToolBeforeEditing,
        GeneralAction,
        CaptureCommand,
        EditingTool,
        ActiveToolOptions,
        CanvasHistory,
        ResizePin,
        SelectionControl,
        CursorOrRecordingControl
    };
    if (!targets.testAnyFlags(modeInfo(context.mode).targets))
        return Inactive;

    const bool selecting =
        context.mode == Context::ScreenshotSelection || context.mode == Context::ScreenshotMoving;
    const bool adjusting = selecting || context.mode == Context::ScreenshotMultiRegion;
    const bool idle =
        context.mode == Context::RecordingArea || context.mode == Context::RecordingDrawing;
    switch (role) {
    case Role::Stop:
        return idle || context.mode == Context::RecordingTrim ? Inactive : CursorOrRecordingControl;
    case Role::RecordingCopy:
        return idle ? Inactive : CursorOrRecordingControl;
    case Role::RecordingHistory:
        return context.mode == Context::RecordingArea ? CursorOrRecordingControl : Inactive;
    case Role::Cursor:
        return CursorOrRecordingControl;
    case Role::History:
        return CanvasHistory;
    case Role::ToolOptions:
        return context.toolOptions ? ActiveToolOptions : Inactive;
    case Role::Tool:
        return adjusting || context.mode == Context::ScreenshotRecognition ? ToolBeforeEditing
                                                                           : EditingTool;
    case Role::SmartSelection:
        return context.mode == Context::ScreenshotSelection ? SelectionControl : Inactive;
    case Role::DuplicateRegion:
        return context.mode == Context::ScreenshotMultiRegion ? SelectionControl : Inactive;
    case Role::SelectionHistory:
        return selecting ? SelectionControl : Inactive;
    case Role::Selection:
        return adjusting ? SelectionControl : Inactive;
    case Role::SelectionGesture:
        // A selection border can also be resized after entering annotation.
        if (context.mode == Context::ScreenshotRecognition)
            return Inactive;
        return adjusting ? SelectionControl : CaptureCommand;
    case Role::Resize:
        return ResizePin;
    case Role::Recording:
        return CursorOrRecordingControl;
    case Role::Capture:
        return adjusting ? SelectionControl : CaptureCommand;
    case Role::Shared:
        return GeneralAction;
    case Role::Recognition:
        // Dedicated window commands take precedence over OCR on still pins.
        return targetsWindow(Target::PinnedWindow) &&
                       modeInfo(context.mode).targets.testFlag(Target::PinnedWindow)
                   ? PinnedRecognition
                   : GeneralAction;
    case Role::Window:
        return WindowAction;
    }
    Q_UNREACHABLE();
}

} // namespace snow_shot::shortcuts
