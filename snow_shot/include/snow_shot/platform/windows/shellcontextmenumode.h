#ifndef SNOW_SHOT_PLATFORM_WINDOWS_SHELLCONTEXTMENUMODE_H
#define SNOW_SHOT_PLATFORM_WINDOWS_SHELLCONTEXTMENUMODE_H

#include <algorithm>
#include <array>
#include <cstddef>

namespace snow_shot::platform::windows {

// Keep this Qt-independent: the packaged Explorer command also consumes this mode.
enum class ShellContextMenuMode { Disabled, ImageAndDocumentFiles, ImageFiles };

// These ordinals are shared by the COM class IDs, preference file and selection batches.
enum class ShellAction { Pin, Annotate, Stitch, Split, Edit, Compress };
inline constexpr std::array<const char*, 6> shellActionIds{
    "pin_to_screen",  "pin_to_screen_and_annotate", "stitch_images", "split_images", "edit_images",
    "compress_images"};
inline constexpr char shellFileArgumentPrefix[] = "--explorer-file=";
inline constexpr size_t actionIndex(ShellAction action) {
    return static_cast<size_t>(action);
}
inline constexpr bool acceptsDocuments(ShellAction action) {
    return action == ShellAction::Pin || action == ShellAction::Annotate;
}
struct ShellMenuPreferences {
    ShellContextMenuMode mode = ShellContextMenuMode::ImageAndDocumentFiles;
    // '-' hides an action, '.' shows it without a mnemonic, otherwise the byte is its key.
    std::array<char, 6> actions{'.', '-', '-', '-', '-', '-'};
    bool merge = false;

    [[nodiscard]] bool grouped() const {
        return merge && mode != ShellContextMenuMode::Disabled &&
               std::count_if(actions.begin(), actions.end(), [](char key) { return key != '-'; }) >=
                   2;
    }
    friend bool operator==(const ShellMenuPreferences&, const ShellMenuPreferences&) = default;
};
} // namespace snow_shot::platform::windows

#endif
