#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTCAPTURESTATE_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTCAPTURESTATE_H

#include "snow_shot/presentation/screenshottypes.h"

struct ScreenshotCaptureState {
    bool idle() const {
        return sessionState == ScreenshotSessionState::IdleCold ||
               sessionState == ScreenshotSessionState::IdlePrepared ||
               sessionState == ScreenshotSessionState::IdlePendingExport;
    }

    bool active() const {
        return sessionState == ScreenshotSessionState::Capturing ||
               sessionState == ScreenshotSessionState::OverlayVisible ||
               sessionState == ScreenshotSessionState::Editing;
    }

    ScreenshotSessionState sessionState = ScreenshotSessionState::IdleCold;
    quint64 sessionId = 0;
    bool captureInProgress = false;
    bool restoreOriginalScreenColors = true;
    bool captureCursor = false;
    bool presentationSuppressed = false;
};

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTCAPTURESTATE_H
