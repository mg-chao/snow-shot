// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "captureframeimage.h"
#include "snow_shot/presentation/screenshotcursorpatch.h"

#include <memory>
#include <optional>

namespace snow_shot::presentation::capture {

inline std::shared_ptr<SnowCaptureCursorSnapshot> sampleCursor() {
    return {snow_capture_cursor_snapshot_create(), snow_capture_cursor_snapshot_destroy};
}

inline std::optional<QPointF> cursorPosition(const SnowCaptureCursorSnapshot* snapshot) {
    double x = 0, y = 0;
    if (!snapshot || !snow_capture_cursor_snapshot_position(snapshot, &x, &y))
        return std::nullopt;
    return QPointF(x, y);
}

// The patch contains final pixels in the captured frame's alpha format.
// A failed or missing observation must never invalidate an otherwise usable capture.
inline ScreenshotCursorPatch cursorPatch(const SnowCaptureScreenshotResult* result,
                                         const SnowCaptureCursorSnapshot* snapshot,
                                         const QImage& image, size_t index,
                                         FrameAlphaMode alpha = FrameAlphaMode::Opaque) {
    if (!snapshot || image.isNull())
        return {};
    SnowCaptureFrameInfo info{};
    SnowCaptureFrameLease* lease = nullptr;
    if (!snow_capture_screenshot_result_cursor_patch(result, snapshot, index, &info, &lease) ||
        !lease)
        return {};
    auto pixels = imageFromFrameLease(lease, info.rgba_bytes, info.rgba_len, info.width,
                                      info.height, info.stride_bytes, info.pixel_format, alpha);
    if (pixels.isNull() || info.x < 0 || info.y < 0 || info.x > image.width() - pixels.width() ||
        info.y > image.height() - pixels.height())
        return {};
    const QRect rect(QPoint(info.x, info.y), pixels.size());
    return {std::move(pixels), rect};
}
} // namespace snow_shot::presentation::capture
