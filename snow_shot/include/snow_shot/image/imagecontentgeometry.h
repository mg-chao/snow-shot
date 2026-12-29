// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/image/imageframe.h"
#include "snow_shot/image/screenshotresultcompositor.h"
#include <algorithm>
#include <cmath>

namespace snow_shot {

// A missing outline permits the full raster, an empty path permits no pixels.
// Keep the path in frame coordinates until the consumer has reserved storage
// for its raster-space copy. Rounded corners use the delivered pixel scale.
struct ImageContentGeometry {
    std::optional<QPainterPath> outline;
    QSizeF rasterCornerRadii;
    QTransform toRaster{};

    static ImageContentGeometry forRaster(const std::optional<ImageFrame>& frame, QSize pixels) {
        if (!frame || pixels.isEmpty() || frame->sourceSize.isEmpty())
            return {};
        if (frame->isEmpty())
            return {QPainterPath{}, {}, {}};
        const auto size = frame->sourceSize;
        const auto rect = frame->contentRect;
        const QRectF bounds(QPointF(), size);
        if (!rect.isValid() || !bounds.contains(rect) || !std::isfinite(frame->cornerRadius) ||
            frame->cornerRadius < 0)
            return {};
        const auto transform = QTransform::fromScale(qreal(pixels.width()) / size.width(),
                                                     qreal(pixels.height()) / size.height());
        QSizeF radii;
        if (frame->isRectangle()) {
            if (frame->cornerRadius == 0 && rect == bounds)
                return {};
            const auto radius =
                std::min({frame->cornerRadius, rect.width() / 2, rect.height() / 2});
            radii = QSizeF(radius * transform.m11(), radius * transform.m22());
        }
        return {screenshotSelectionPath(rect, frame->region, frame->cornerRadius), radii,
                transform};
    }
};

} // namespace snow_shot
