// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/app/edition.h"
#include "snow_shot/presentation/components/icons/snowshoticons.h"

#include "icon_renderer.h"

#include <QPixmap>

namespace snow_shot::presentation::icons {
inline constexpr qreal kWordmarkAspectRatio = app::edition::isMini ? 142.0 / 17.0 : 100.0 / 17.0;

[[nodiscard]] inline QPixmap renderBrandWordmark(int logicalHeight, const QColor& color,
                                                 qreal devicePixelRatio) {
    if (logicalHeight <= 0 || !color.isValid()) {
        return {};
    }
    const auto colors = adqt::icons::IconColors::primary(color);
    const auto logo = app::edition::isMini ? custom::brand::SnowShotMiniLogo(colors)
                                           : custom::brand::SnowShotLogo(colors);
    adqt::icons::IconRenderRequest request;
    request.logicalSize = QSize(qRound(logicalHeight * kWordmarkAspectRatio), logicalHeight);
    request.devicePixelRatio = devicePixelRatio;
    return adqt::icons::renderIconPixmap(logo, request);
}
} // namespace snow_shot::presentation::icons
