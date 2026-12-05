// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/screenshotcapturecommands.h"

#include <QStringList>

namespace snow_shot::presentation {
inline bool ocrCopiesAndEnds(QStringView followUp, bool quickOcr) {
    return followUp == u"copy_text_and_end_screenshot" ||
           (quickOcr && followUp == u"quick_copy_text_and_end_screenshot");
}

inline bool shouldExecuteScreenshotCommandSilently(const ScreenshotCaptureCommand& command,
                                                   ScreenshotController::CaptureOrigin origin,
                                                   bool quickOcr, QStringView ocrFollowUp,
                                                   const QStringList& scenarios,
                                                   const QStringList& exclusions) {
    using Action = ScreenshotController::CaptureAction;
    using Origin = ScreenshotController::CaptureOrigin;
    if (!command.supportsSilentExecution)
        return false;
    if (command.pending == Action::RecognizeText)
        return scenarios.contains(u"auto_execute_after_text_recognition") &&
               ocrCopiesAndEnds(ocrFollowUp, quickOcr) &&
               !exclusions.contains(
                   captureCommandForPendingAction(Action::RecognizeTextAndCopy)->shortcut);
    return ((origin == Origin::GlobalShortcut && scenarios.contains(u"global_shortcuts")) ||
            (origin == Origin::GlobalMouse && scenarios.contains(u"global_mouse"))) &&
           !exclusions.contains(command.shortcut);
}
} // namespace snow_shot::presentation
