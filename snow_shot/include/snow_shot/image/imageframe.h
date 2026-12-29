// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/image/screenshotregiongeometry.h"
#include <QRectF>
#include <optional>

namespace snow_shot {

// Describes content already composited into a raster. Coordinates refer to the
// original render grid even when the delivered image has been resized. Regions
// are relative to contentRect. Window visibility and placement live elsewhere.
struct ImageFrame final {
    QSize sourceSize;
    QRectF contentRect;
    qreal cornerRadius = 0;
    bool hasShadow = false;
    std::optional<ScreenshotRegionGeometry> region;
    bool hasBorder = false;

    // A viewport can contain only the margin of a composed image. Absence of
    // a frame instead means an ordinary image without any fill restriction.
    static ImageFrame empty(QSize size) {
        return {size, {}, 0, false, {}, false};
    }
    bool isEmpty() const {
        return !sourceSize.isEmpty() && contentRect == QRectF() && !region && cornerRadius == 0 &&
               !hasShadow && !hasBorder;
    }
    bool isRectangle() const {
        return !region || (!region->custom() && region->rectCount() == 1 &&
                           QRectF(region->boundingRect()) == QRectF(QPointF(), contentRect.size()));
    }
    friend bool operator==(const ImageFrame&, const ImageFrame&) = default;
};

} // namespace snow_shot
