// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/imagecropeffect.h"
#include <QSize>
#include <limits>
#include <cstdlib>

namespace snow_shot::presentation {

enum class ImageStripAxis { Rows, Columns };

inline int imageStripExtent(ImageStripAxis axis, QSize size) {
    return axis == ImageStripAxis::Rows ? size.height() : size.width();
}

// Source-pixel boundary and signed number of pixels to insert or remove.
struct ImageEditingStrip {
    ImageStripAxis axis = ImageStripAxis::Rows;
    int start = 0;
    int offset = 0;
    ImageCropEffect effect{};
    quint32 seed = 0;

    bool rows() const {
        return axis == ImageStripAxis::Rows;
    }
    bool expands() const {
        return offset > 0;
    }
    int length() const {
        // INT_MIN cannot describe a strip in a positive int-sized image.
        return offset == std::numeric_limits<int>::min() ? 0 : std::abs(offset);
    }
    bool canApply(QSize size) const {
        const int limit = imageStripExtent(axis, size);
        if (size.isEmpty() || start < 0 || start > limit || offset == 0)
            return false;
        return expands() ? offset <= limit && offset <= std::numeric_limits<int>::max() - limit
                         : offset > -limit && offset >= start - limit;
    }
};

} // namespace snow_shot::presentation
