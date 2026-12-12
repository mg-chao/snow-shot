// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/screenshotselectionparams.h"
#include "snow_shot/storage/capturehistorytypes.h"

// Presets and history use the same representation. Callers decide whether to
// retain the absolute region or store only its bounding rectangle.
namespace snow_shot::presentation {
inline snow_shot::storage::PersistedSelection
persistedSelection(const ScreenshotSelectionParams& selection) {
    return {
        .rectangle = selection.selection,
        .cornerRadius = selection.radius,
        .shadowWidth = selection.shadowWidth,
        .shadowColor = selection.shadowColor,
        .lockAspectRatio = selection.lockAspectRatio,
        .lockDragAspectRatio = selection.lockDragAspectRatio,
        .region = selection.region,
        .layoutCompaction = selection.layoutCompaction,
        .backgroundOpacityPercent = selection.backgroundOpacityPercent,
        .borderType = selection.borderType,
        .borderWidth = selection.borderWidth,
        .borderColor = selection.borderColor,
        .backgroundBlurPercent = selection.backgroundBlurPercent,
        .shadowOffset = selection.shadowOffset,
        .borderOffset = selection.borderOffset,
    };
}

inline ScreenshotSelectionParams
presentationSelection(const snow_shot::storage::PersistedSelection& selection) {
    ScreenshotSelectionParams result;
    result.selection = selection.rectangle;
    result.region = selection.region;
    result.layoutCompaction = selection.layoutCompaction;
    result.backgroundOpacityPercent = selection.backgroundOpacityPercent;
    result.backgroundBlurPercent = selection.backgroundBlurPercent;
    result.radius = selection.cornerRadius;
    result.borderType = selection.borderType;
    result.borderWidth = selection.borderWidth;
    result.borderColor = selection.borderColor;
    result.shadowWidth = selection.shadowWidth;
    result.shadowColor = selection.shadowColor;
    result.shadowOffset = selection.shadowOffset;
    result.borderOffset = selection.borderOffset;
    result.lockAspectRatio = selection.lockAspectRatio;
    result.lockDragAspectRatio = selection.lockDragAspectRatio;
    return result;
}

} // namespace snow_shot::presentation
