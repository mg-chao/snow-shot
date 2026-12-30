// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QFlags>
#include <QString>
#include <compare>
#include <span>
#include <string_view>

namespace snow_shot::shortcuts {

enum class LocalShortcutCategory {
    Screenshot,
    General,
    ImageRecognition,
    Annotation,
    PinToScreen,
    ScreenRecording,
    WindowsContextMenu,
    Unknown
};

// A context changes who owns the key. Busy state and availability (e.g. an empty
// undo stack) are deliberately absent: they cannot move a key to another action.
struct LocalShortcutContext {
    enum Mode {
        ScreenshotSelection,
        ScreenshotMoving,
        ScreenshotMultiRegion,
        ScreenshotEditing,
        ScreenshotRecognition,
        PinnedView,
        PinnedEditing,
        PinnedPlayback,
        PinnedLive,
        ImageEditing,
        GlobalCanvas,
        RecordingArea,
        RecordingDrawing,
        RecordingActive,
        RecordingPaused,
        RecordingTrim,
        WindowsContextMenu,
        ModeCount
    };

    constexpr LocalShortcutContext(Mode selected, bool options = false)
        : mode(selected), toolOptions(options) {}

    Mode mode;
    bool toolOptions;
    auto operator<=>(const LocalShortcutContext&) const = default;
};

// Enumerate exactly the states the hosts can enter, including tool panels.
[[nodiscard]] std::span<const LocalShortcutContext> localShortcutContexts();

enum class ShortcutTarget {
    Screenshot = 1,
    PinnedWindow = 2,
    PinnedEditor = 4,
    ImageEditor = 8,
    Canvas = 16,
    PinnedPlayback = 32,
    Recording = 64,
    WindowsContextMenu = 128,
    PinnedLive = 256
};
Q_DECLARE_FLAGS(ShortcutTargets, ShortcutTarget)
Q_DECLARE_OPERATORS_FOR_FLAGS(ShortcutTargets)

enum class ShortcutRole {
    Capture,
    Shared,
    Recognition,
    Window,
    Recording,
    History,
    Tool,
    ToolOptions,
    Cursor,
    Selection,
    SelectionHistory,
    DuplicateRegion,
    SmartSelection,
    Resize,
    SelectionGesture,
    RecordingHistory,
    Stop,
    RecordingCopy
};

// Entries have static lifetime. Windows refer to the entry itself. Only the
// storage and sync boundaries need to serialize its configuration key.
struct LocalShortcut {
    constexpr LocalShortcut(std::u16string_view key, ShortcutTargets hosts,
                            LocalShortcutCategory group, ShortcutRole behavior)
        : configurationKey(key), id(key.substr(key.find(u'/') + 1)), targets(hosts),
          category(group), role(behavior) {}

    QStringView configurationKey;
    QStringView id;
    ShortcutTargets targets;
    LocalShortcutCategory category;
    ShortcutRole role;

    constexpr bool targetsWindow(ShortcutTarget target) const {
        return targets.testFlag(target);
    }
    [[nodiscard]] QString key() const {
        return configurationKey.toString();
    }
    [[nodiscard]] int priority(LocalShortcutContext context) const;
    [[nodiscard]] bool isPinWindowCommand() const;
    [[nodiscard]] bool displacesPinShortcut() const;
};

[[nodiscard]] std::span<const LocalShortcut> localShortcuts();
[[nodiscard]] const LocalShortcut* localShortcut(QStringView key);
[[nodiscard]] bool isApplicationShortcut(QStringView key);
[[nodiscard]] LocalShortcutCategory localShortcutCategory(QStringView key);
[[nodiscard]] QString localShortcutKey(LocalShortcutCategory category, QStringView id);
[[nodiscard]] const LocalShortcut* localShortcut(LocalShortcutCategory category, QStringView id);
[[nodiscard]] const LocalShortcut* pinnedShortcut(QStringView id);
[[nodiscard]] bool allowsModifierOnlyShift(QStringView key);
[[nodiscard]] bool allowsModifierOnlyAlt(QStringView key);

} // namespace snow_shot::shortcuts
