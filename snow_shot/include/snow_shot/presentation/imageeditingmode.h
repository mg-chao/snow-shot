// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/imageeditingstrip.h"
#include <QtMath>
#include <algorithm>
#include <cmath>

namespace snow_shot::presentation {

enum class ImageEditingMode { Pan, Draw, CropRows, CropColumns, ExpandRows, ExpandColumns };

inline bool isStripMode(ImageEditingMode mode) {
    return mode != ImageEditingMode::Pan && mode != ImageEditingMode::Draw;
}

inline bool isCropMode(ImageEditingMode mode) {
    return mode == ImageEditingMode::CropRows || mode == ImageEditingMode::CropColumns;
}

inline ImageStripAxis stripAxis(ImageEditingMode mode) {
    return mode == ImageEditingMode::CropRows || mode == ImageEditingMode::ExpandRows
               ? ImageStripAxis::Rows
               : ImageStripAxis::Columns;
}

struct ImageEditingStripSelection {
    ImageEditingMode mode;
    int first = 0;
    int last = 0;

    static ImageEditingStripSelection fromDrag(ImageEditingMode mode, QSize size, qreal firstPixel,
                                               qreal lastPixel) {
        const int extent = imageStripExtent(stripAxis(mode), size);
        if (!isStripMode(mode) || extent <= 0 || !std::isfinite(firstPixel) ||
            !std::isfinite(lastPixel))
            return {mode};
        const auto boundary = [extent](qreal value) {
            return qRound(std::clamp(value, qreal(0), qreal(extent)));
        };
        return {mode, boundary(firstPixel), boundary(lastPixel)};
    }

    bool expands() const {
        return mode == ImageEditingMode::ExpandRows || mode == ImageEditingMode::ExpandColumns;
    }
    ImageEditingStrip selectedStrip() const {
        const int length = std::abs(first - last);
        return {stripAxis(mode), std::min(first, last), expands() ? length : -length};
    }
    ImageEditingStrip edit() const {
        auto strip = selectedStrip();
        if (expands())
            strip.start = first;
        return strip;
    }
};

} // namespace snow_shot::presentation
