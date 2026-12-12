// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QMargins>
#include <QPoint>

#include <algorithm>
#include <limits>

// Only editable and persisted canvas values are bounded. Rendered lengths may
// be larger after mapping to a display or an export resolution.
inline constexpr int kScreenshotSelectionOffsetMax = 64;

[[nodiscard]] inline QPoint clampedScreenshotSelectionOffset(QPoint offset) {
    constexpr int limit = kScreenshotSelectionOffsetMax;
    return {std::clamp(offset.x(), -limit, limit), std::clamp(offset.y(), -limit, limit)};
}

// The selection stays fixed. The effect occupies the translated shape expanded
// by its width. The union can have zero padding on either side of each axis.
[[nodiscard]] inline QMargins screenshotSelectionEffectInsets(int width, QPoint offset) {
    if (width <= 0)
        return {};
    const auto inset = [](qint64 length) {
        return static_cast<int>(std::clamp<qint64>(length, 0, std::numeric_limits<int>::max()));
    };
    const qint64 w = width;
    return {inset(w - offset.x()), inset(w - offset.y()), inset(w + offset.x()),
            inset(w + offset.y())};
}
