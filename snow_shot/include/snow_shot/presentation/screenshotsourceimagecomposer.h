#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTSOURCEIMAGECOMPOSER_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTSOURCEIMAGECOMPOSER_H

#include "snow_shot/presentation/screenshotgeometry.h"
#include "snow_shot/presentation/screenshotimagesource.h"

class ScreenshotDisplaySession;

struct ScreenshotSourceImageSnapshot {
    ScreenshotSelectionRenderSpec spec;
    QList<ScreenshotImageLayer> layers;

    [[nodiscard]] QImage render() const;
};

[[nodiscard]] ScreenshotSourceImageSnapshot
snapshotScreenshotSourceSelection(const ScreenshotDisplaySession& displaySession,
                                  const QRect& selection);

[[nodiscard]] QImage
composeScreenshotSourceSelection(const ScreenshotDisplaySession& displaySession,
                                 const QRect& selection);

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTSOURCEIMAGECOMPOSER_H
