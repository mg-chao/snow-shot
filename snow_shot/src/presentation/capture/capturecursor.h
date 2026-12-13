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

// An absent display index identifies the standalone focused-window raster. A missing
// observation or patch must never invalidate an otherwise successful screenshot.
inline ScreenshotCursorPatch cursorPatch(const SnowCaptureScreenshotResult* result,
                                         const SnowCaptureCursorSnapshot* snapshot,
                                         const QImage& image, std::optional<size_t> display,
                                         FrameAlphaMode alpha = FrameAlphaMode::Opaque) {
    if (!snapshot || image.isNull())
        return {};
    SnowCaptureFrameInfo info{};
    SnowCaptureFrameLease* lease = nullptr;
    const bool ok =
        display
            ? snow_capture_screenshot_result_cursor_patch(result, snapshot, *display, &info, &lease)
            : snow_capture_screenshot_result_focused_window_cursor_patch(result, snapshot, &info,
                                                                         &lease);
    if (!lease)
        return {};
    auto pixels = imageFromFrameLease(lease, info.rgba_bytes, info.rgba_len, info.width,
                                      info.height, info.stride_bytes, info.pixel_format, alpha);
    if (!ok || pixels.isNull() || info.x < 0 || info.y < 0 ||
        info.x > image.width() - pixels.width() || info.y > image.height() - pixels.height())
        return {};
    if (alpha != FrameAlphaMode::Opaque) {
        // The native compositor makes affected pixels opaque. Everything else is the
        // original window, which must not be blended over its own translucent pixels.
        for (int y = 0; y < pixels.height(); ++y) {
            auto* row = pixels.scanLine(y);
            for (int x = 0; x < pixels.width(); ++x) {
                auto* pixel = row + x * 4;
                if (pixel[3] != 255)
                    std::fill_n(pixel, 4, uchar(0));
            }
        }
    }
    const QRect rect(QPoint(info.x, info.y), pixels.size());
    return {std::move(pixels), rect};
}
} // namespace snow_shot::presentation::capture
