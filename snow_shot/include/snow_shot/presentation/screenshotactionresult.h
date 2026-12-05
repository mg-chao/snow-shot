// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/screenshotclipboardservice.h"

struct ScreenshotActionResult {
    enum class Outcome { Succeeded, Failed, Cancelled, Superseded };

    Outcome outcome;
    QString detail{};

    [[nodiscard]] bool succeeded() const {
        return outcome == Outcome::Succeeded;
    }

    [[nodiscard]] static ScreenshotActionResult
    fromClipboard(const ScreenshotClipboardCommitResult& result) {
        if (result.superseded)
            return {Outcome::Superseded};
        if (result.failure == ScreenshotClipboardCommitFailure::Cancelled)
            return {Outcome::Cancelled};
        if (result.published())
            return {Outcome::Succeeded};
        return {Outcome::Failed, result.errorString()};
    }
};
