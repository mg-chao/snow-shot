#include "snow_shot/presentation/screenshottoolbarpresentationstatefactory.h"

#include "snow_shot/presentation/screenshotinteractionstate.h"
#include "snow_shot/presentation/screenshotocrrecognitionservice.h"
#include "snow_shot/presentation/screenshotselectionmodel.h"

ScreenshotToolbarPresentationState
makeScreenshotToolbarPresentationState(const ScreenshotInteractionState& interaction,
                                       const ScreenshotSelectionModel& selection) {
    ScreenshotToolbarPresentationState state;
    state.selectionPixels = interaction.displayedPixels(selection);
    state.selectionCanvas = interaction.displayedBounds(selection);
    state.inactive = interaction.inactive();
    state.selectionDragging = interaction.dragging();
    if (interaction.scrollingViewport.present()) {
        state.selectionEditable = false;
        state.selectionResizable = false;
        state.ocrAvailable = screenshotOcrImageWithinPixelLimit(selection.pixelSelection().size());
        return state;
    }
    state.regionType = selection.regionType();
    state.selectionToolbarMode =
        interaction.selectionToolbarMode() && !selection.regionOperationActive() &&
        !(interaction.marqueeSelecting() && state.regionType != ScreenshotRegionType::Rectangle);
    state.selectionEditable = interaction.canResizeSelection();
    state.selectionResizable = selection.resizable() && state.selectionEditable;
    state.intelligentSelecting = interaction.intelligentSelecting();
    state.editing = interaction.editing();
    const QRect selectionPixels = state.selectionPixels;
    state.ocrAvailable = selectionPixels.width() < 1 || selectionPixels.height() < 1 ||
                         screenshotOcrImageWithinPixelLimit(selectionPixels.size());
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
