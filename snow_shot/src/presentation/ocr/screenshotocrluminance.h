// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QColor>
#include <array>
#include <cmath>

namespace snow_shot::presentation {
inline double linearChannel(float value) {
    const double channel = static_cast<double>(value);
    return channel <= 0.04045 ? channel / 12.92 : std::pow((channel + 0.055) / 1.055, 2.4);
}

inline double relativeLuminance(const QColor& color) {
    return 0.2126 * linearChannel(color.redF()) + 0.7152 * linearChannel(color.greenF()) +
           0.0722 * linearChannel(color.blueF());
}

inline double opaqueLuminance(QRgb rgb) {
    // Use the same channel precision as QColor to preserve threshold decisions.
    static const auto linear = [] {
        std::array<double, 256> table;
        for (int i = 0; i < 256; ++i)
            table[static_cast<std::size_t>(i)] = linearChannel(QColor(i, i, i).redF());
        return table;
    }();
    return 0.2126 * linear[static_cast<std::size_t>(qRed(rgb))] +
           0.7152 * linear[static_cast<std::size_t>(qGreen(rgb))] +
           0.0722 * linear[static_cast<std::size_t>(qBlue(rgb))];
}
} // namespace snow_shot::presentation
