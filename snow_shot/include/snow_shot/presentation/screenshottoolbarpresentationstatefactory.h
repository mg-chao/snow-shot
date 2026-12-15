#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTTOOLBARPRESENTATIONSTATEFACTORY_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTTOOLBARPRESENTATIONSTATEFACTORY_H

#include "snow_shot/presentation/screenshottoolbarpresenter.h"

class ScreenshotInteractionState;
class ScreenshotSelectionModel;
struct ScreenshotSelectionViewport;

[[nodiscard]] ScreenshotToolbarPresentationState
makeScreenshotToolbarPresentationState(const ScreenshotInteractionState& interaction,
                                       const ScreenshotSelectionModel& selection,
                                       const ScreenshotSelectionViewport& viewport);

[[nodiscard]] ScreenshotToolbarPresentationState
makeScreenshotToolbarPresentationState(const ScreenshotInteractionState& interaction,
                                       const ScreenshotSelectionModel& selection);

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTTOOLBARPRESENTATIONSTATEFACTORY_H
