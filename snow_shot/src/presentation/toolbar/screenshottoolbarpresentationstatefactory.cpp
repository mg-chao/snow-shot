#include "snow_shot/presentation/screenshottoolbarpresentationstatefactory.h"

#include "snow_shot/presentation/screenshotinteractionstate.h"
#include "snow_shot/presentation/screenshotocrrecognitionservice.h"
#include "snow_shot/presentation/screenshotselectionmodel.h"

ScreenshotToolbarPresentationState
makeScreenshotToolbarPresentationState(const ScreenshotInteractionState& interaction,
                                       const ScreenshotSelectionModel& selection,
                                       const ScreenshotSelectionViewport& viewport) {
    ScreenshotToolbarPresentationState state;
    state.inactive = interaction.inactive();
    state.editing = interaction.editing();
    state.selectionPixels = viewport.pixels;
    state.selectionCanvas = viewport.canvas;
    state.ocrAvailable = state.selectionPixels.isEmpty() ||
                         screenshotOcrImageWithinPixelLimit(state.selectionPixels.size());
    if (interaction.usesRectangularViewport()) {
        state.selectionEditable = false;
        state.selectionResizable = false;
        state.cornerRadiusApplicable = false;
        return state;
    }
    state.regionType = selection.regionType();
    state.selectionToolbarMode =
        interaction.canEditSelectionProperties() && !selection.regionOperationActive() &&
        !(interaction.marqueeSelecting() && state.regionType != ScreenshotRegionType::Rectangle);
    state.selectionEditable = interaction.canResizeSelection();
    state.selectionResizable = selection.resizable() && state.selectionEditable;
    state.intelligentSelecting = interaction.intelligentSelecting();
    state.selectionDragging = interaction.dragging();
    state.aspectRatioLocked = selection.aspectRatioLocked();
    state.aspectRatioPreset = selection.aspectRatioPreset();
    state.cornerRadius = selection.cornerRadius();
    state.cornerRadiusApplicable = selection.cornerRadiusApplicable();
    state.backgroundOpacityPercent = selection.backgroundOpacityPercent();
    state.backgroundBlurPercent = selection.backgroundBlurPercent();
    state.backgroundOpacityAvailable = selection.hasPixelSelection() && !state.selectionDragging &&
                                       !selection.constructionActive() &&
                                       !selection.regionOperationActive();
    state.layoutCompaction = selection.layoutCompaction();
    state.layoutCompactionAvailable =
        selection.layoutCompactionAvailable() && !state.selectionDragging;
    state.borderType = selection.borderType();
    state.effectWidth = selection.effectWidth();
    state.effectColor = selection.effectColor();
    return state;
}

ScreenshotToolbarPresentationState
makeScreenshotToolbarPresentationState(const ScreenshotInteractionState& interaction,
                                       const ScreenshotSelectionModel& selection) {
    return makeScreenshotToolbarPresentationState(interaction, selection,
                                                  interaction.selectionViewport(selection));
}
