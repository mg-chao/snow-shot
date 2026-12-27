// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QColor>

namespace snow_shot::presentation {

struct ImageCropEffect {
    enum class Style { None, Sawtooth, TornPaper, Wave };
    static constexpr int minimumSize = 3;
    static constexpr int maximumSize = 100;

    Style style = Style::None;
    int size = 10;
    QColor gapColor = Qt::transparent;

    bool operator==(const ImageCropEffect&) const = default;
};

} // namespace snow_shot::presentation
