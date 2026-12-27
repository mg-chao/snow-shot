// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QColor>

namespace snow_shot {

struct ImageCropEffect {
    // The numeric values are persisted in image_editing/crop_effect.
    enum class Style { None = 0, Sawtooth = 1, TornPaper = 2, Wave = 3 };
    static constexpr int minimumSize = 3;
    static constexpr int maximumSize = 100;

    Style style = Style::None;
    int size = 10;
    QColor gapColor = Qt::transparent;

    bool operator==(const ImageCropEffect&) const = default;
};

} // namespace snow_shot
