// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/screenshotresultcompositor.h"
#include <QSize>
#include <algorithm>
#include <limits>
#include <optional>

namespace screenshot_pinned_render {
inline bool addBytes(qint64& total, qint64 bytes) {
    if (bytes < 0 || total > std::numeric_limits<qint64>::max() - bytes)
        return false;
    total += bytes;
    return true;
}

// QImage scanlines are aligned to four bytes, including Alpha8 masks.
inline std::optional<qint64> rasterBytes(QSize size, int depth = 32) {
    if (size.isEmpty() || depth <= 0 ||
        qint64(size.width()) > (std::numeric_limits<qint64>::max() - 31) / depth)
        return std::nullopt;
    const qint64 stride = ((qint64(size.width()) * depth + 31) / 32) * 4;
    if (stride > std::numeric_limits<qint64>::max() / size.height())
        return std::nullopt;
    return stride * size.height();
}

// Shared by viewport exports and destructive pin crops. The caller accounts
// for source pixels, the composed image and any final crop separately.
inline std::optional<qint64> compositionScratchBytes(const ScreenshotResultLayout& layout,
                                                     const ScreenshotResultStyle& style,
                                                     QSize rendered, bool viewport) {
    const auto full = layout.outputRect.size();
    const auto mask = rasterBytes(style.region ? full : rendered, 8);
    const auto color = rasterBytes(rendered);
    if (!mask || !color)
        return std::nullopt;
    qint64 scratch = style.region || style.cornerRadius > 0 ? *mask : 0;
    const qint64 effect = layout.effectWidth;
    if (style.borderType == ScreenshotSelectionBorderType::Border) {
        // Content and border coverage share one Alpha8 plane. Only the visible
        // border needs a separate tint raster.
        if (viewport && style.region && effect > 0 && !addBytes(scratch, *color))
            return std::nullopt;
    } else if (style.region) {
        if (effect > 0) {
            // A tiled core and finite halo, or one untiled sparse region.
            const qint64 side = std::max(qint64(512), effect * 8) + effect * 2 + 4;
            const qint64 pixels =
                std::min(qint64(full.width()) * full.height(),
                         std::max(qint64(1024) * 1024, std::min(side, qint64(full.width())) *
                                                           std::min(side, qint64(full.height()))));
            if (pixels > std::numeric_limits<qint64>::max() / 12 ||
                !addBytes(scratch, pixels * 12) || !addBytes(scratch, qint64(full.width()) * 4))
                return std::nullopt;
        } else if (!addBytes(scratch, *color)) {
            return std::nullopt;
        }
    } else if (effect > 0) {
        const auto content = layout.contentRect.size();
        const qint64 radius = qRound(
            std::min(qreal(style.cornerRadius), std::min(content.width(), content.height()) / 2.0));
        const qint64 side = 2 * (radius + effect) + 1;
        if (side > std::numeric_limits<int>::max())
            return std::nullopt;
        const auto asset = rasterBytes(QSize(static_cast<int>(side), static_cast<int>(side)));
        if (!asset)
            return std::nullopt;
        scratch = std::max(scratch, *asset);
    }
    return scratch;
}
} // namespace screenshot_pinned_render
