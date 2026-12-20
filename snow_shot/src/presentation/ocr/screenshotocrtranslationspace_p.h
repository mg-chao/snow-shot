// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/screenshotocrtranslationspace.h"

namespace snow_shot::presentation {

// The scan records candidate rectangles in local quad coordinates. Only collision
// checks use native pixels, independently of the current zoom or output resolution.
struct TranslationSpace {
    static constexpr QRectF unit{0, 0, 1, 1};
    static constexpr qreal clearance = 2; // Native pixels needed for fractional rasterization.

    struct Area {
        QRectF rect = unit;
        // Store only changes in the cumulative luminance range along each edge. A distant
        // gradient may shorten one extension but cannot veto the other three.
        struct Limit {
            Qt::Edge edge;
            qreal amount;
            ScreenshotOcrLuminanceRange light;
        };
        QVector<Limit> limits;

        [[nodiscard]] QRectF readableRect(QRectF available, double ink) const;
    };

    struct Block {
        int index = -1;
        QTransform toPixels;
        QRectF source;
        QRectF reach;
        QVector<Area> areas;
        QVector<int> neighbors;
        QPolygonF quad;
        QVector<QPolygonF> sourceRows;
        bool smartMerge = false;
    };

    qint64 imageKey = 0;
    QRectF canvas;
    QVector<Block> blocks;

    [[nodiscard]] bool matches(const QVector<ScreenshotOcrLine>& lines) const;
};

} // namespace snow_shot::presentation
