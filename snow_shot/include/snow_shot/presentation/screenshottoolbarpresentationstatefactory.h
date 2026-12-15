#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTTOOLBARPRESENTATIONSTATEFACTORY_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTTOOLBARPRESENTATIONSTATEFACTORY_H

#include "snow_shot/presentation/screenshottoolbarpresenter.h"

#include <optional>

class ScreenshotInteractionState;
class ScreenshotSelectionModel;

[[nodiscard]] ScreenshotToolbarPresentationState
makeScreenshotToolbarPresentationState(const ScreenshotInteractionState& interaction,
                                       const ScreenshotSelectionModel& selection,
                                       std::optional<QRect> scrollingViewport = std::nullopt);

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTTOOLBARPRESENTATIONSTATEFACTORY_H
