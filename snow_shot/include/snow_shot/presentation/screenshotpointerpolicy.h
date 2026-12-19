#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTPOINTERPOLICY_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTPOINTERPOLICY_H

#include "snow_shot/presentation/screenshotinteractionstate.h"
#include "snow_shot/presentation/screenshotuipreferences.h"

enum class ScreenshotColorPickerPolicy {
    Disabled,
    SampleOnly,
    Preview,
    PreviewInsideSelection,
};

struct ScreenshotPointerOptions {
    ScreenshotColorPickerDisplayMode displayMode;
    bool guidesRequested = false;
    bool pickerSuppressed = false;
    bool hasSelection = false;
};

struct ScreenshotPointerPolicy {
    bool guidesVisible = false;
    ScreenshotColorPickerPolicy picker = ScreenshotColorPickerPolicy::Disabled;

    [[nodiscard]] bool canPreview() const {
        return picker == ScreenshotColorPickerPolicy::Preview ||
               picker == ScreenshotColorPickerPolicy::PreviewInsideSelection;
    }
    [[nodiscard]] bool operator==(const ScreenshotPointerPolicy&) const = default;
};

[[nodiscard]] inline ScreenshotPointerPolicy
screenshotPointerPolicy(const ScreenshotInteractionState& interaction,
                        const ScreenshotPointerOptions& options) {
    const auto [mode, guidesRequested, pickerSuppressed, hasSelection] = options;
    using Mode = ScreenshotColorPickerDisplayMode;
    using Picker = ScreenshotColorPickerPolicy;
    if (!interaction.guidesAvailable())
        return {};
    if (pickerSuppressed)
        return {guidesRequested, Picker::Disabled};

    // Drawing tools can show a guide-linked preview. Only Move needs a hidden sample for Copy.
    if (!interaction.moveToolActive()) {
        const bool show = guidesRequested && mode != Mode::AlwaysHide;
        return {guidesRequested, show ? Picker::Preview : Picker::Disabled};
    }
    if (mode == Mode::AlwaysHide)
        return {guidesRequested, Picker::SampleOnly};
    if (guidesRequested)
        return {true, Picker::Preview};
    if (mode == Mode::FollowGuideVisibility || (!hasSelection && !interaction.selecting()))
        return {false, Picker::SampleOnly};
    if (mode == Mode::AlwaysShow || interaction.intelligentSelecting() ||
        (interaction.manualSelecting() && interaction.dragging()) || !hasSelection)
        return {false, Picker::Preview};
    return {false, Picker::PreviewInsideSelection};
}

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTPOINTERPOLICY_H
