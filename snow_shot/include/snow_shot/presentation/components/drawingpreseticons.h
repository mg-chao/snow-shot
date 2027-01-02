// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/components/icons/snowshoticons.h"
#include "snow_shot/storage/drawingpresets.h"

#include <QPainter>
#include <QString>

#include <algorithm>
#include <iterator>

namespace snow_shot::presentation::drawing_preset_icons {

struct SizeGlyph {
    QString label;
    adqt::icons::IconRef icon;
};

[[nodiscard]] inline const SizeGlyph& sizeGlyph(int index) {
    namespace outlined = icons::custom::outlined;
    static const SizeGlyph glyphs[] = {
        {QStringLiteral("S"), outlined::FontSizeSmall()},
        {QStringLiteral("M"), outlined::FontSizeMedium()},
        {QStringLiteral("L"), outlined::FontSizeLarge()},
        {QStringLiteral("XL"), outlined::FontSizeVeryLarge()},
    };
    using namespace storage::drawing_presets;
    static_assert(std::size(glyphs) == definition(Group::Size).defaults.size());
    static_assert(std::size(glyphs) == definition(Group::WatermarkFontSize).defaults.size());
    Q_ASSERT(index >= 0 && index < std::ssize(glyphs));
    return glyphs[index];
}

// The button position determines the illustration. The saved width is only used to apply a
// stroke, describe the button and determine its selected state.
inline void paintStroke(QPainter& painter, QSize size, int index, qreal scale,
                        const QColor& color) {
    constexpr qreal thickness[] = {2, 4, 8};
    using namespace storage::drawing_presets;
    static_assert(std::size(thickness) == definition(Group::StrokeWidth).defaults.size());
    Q_ASSERT(index >= 0 && index < std::ssize(thickness));
    const qreal height =
        std::clamp(thickness[index] * scale, scale, std::max(scale, size.height() - 16 * scale));
    const qreal inset = std::max<qreal>(1, 6 * scale);
    const qreal radius = std::min(height / 2, 3 * scale);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(color);
    painter.drawRoundedRect(QRectF(inset, (size.height() - height) / 2,
                                   std::max<qreal>(1, size.width() - 2 * inset), height),
                            radius, radius);
}

} // namespace snow_shot::presentation::drawing_preset_icons
