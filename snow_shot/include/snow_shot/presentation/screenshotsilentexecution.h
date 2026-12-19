// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/screenshotcapturecommands.h"

#include <QStringList>

namespace snow_shot::presentation {
inline bool matchesSilentExecutionOrigin(ScreenshotController::CaptureOrigin origin,
                                         const QStringList& scenarios) {
    using Origin = ScreenshotController::CaptureOrigin;
    return (origin == Origin::GlobalShortcut && scenarios.contains(u"global_shortcuts")) ||
           (origin == Origin::GlobalMouse && scenarios.contains(u"global_mouse"));
}

inline bool shouldExecuteScreenshotCommandSilently(const ScreenshotCaptureCommand& command,
                                                   ScreenshotController::CaptureOrigin origin,
                                                   const QStringList& scenarios,
                                                   const QStringList& exclusions) {
    return command.supportsSilentExecution && matchesSilentExecutionOrigin(origin, scenarios) &&
           !exclusions.contains(command.shortcut);
}
} // namespace snow_shot::presentation
