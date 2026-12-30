// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QString>
#include <QStringView>
#include <array>

namespace snow_shot::storage::drawing_cursor {

// Stable configuration and automation IDs. The canvas only sees the resolved mode.
inline constexpr char16_t key[] = u"drawing/crosshair_cursor_type";
inline constexpr QStringView plain = u"plain";
inline constexpr QStringView strokePreview = u"stroke_preview";
inline constexpr QStringView brushTipPreview = u"brush_tip_preview";
inline constexpr std::array options{plain, strokePreview, brushTipPreview};
inline constexpr auto defaultId = strokePreview;

[[nodiscard]] inline QString configurationKey() {
    return QString::fromRawData(key, std::size(key) - 1);
}

} // namespace snow_shot::storage::drawing_cursor
