// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/image/screenshotresultcompositor.h"

#include <QDataStream>
#include <QJsonDocument>

namespace snow_shot::storage::pinned_window_storage {

// Read-only compatibility with the original fixed fields and extensions 1–4.
// An invalid or missing mask must never fall back to an unmasked source.
inline std::optional<ScreenshotResultStyle> decodeLegacyPinnedStyle(const QByteArray& bytes) {
    ScreenshotResultStyle style;
    if (bytes.isEmpty())
        return std::nullopt;
    QDataStream stream(bytes);
    stream.setVersion(QDataStream::Qt_6_11);
    stream >> style.cornerRadius >> style.shadowWidth >> style.shadowColor;
    if (stream.status() != QDataStream::Ok || style.cornerRadius < 0 || style.cornerRadius > 256 ||
        style.shadowWidth < 0 || style.shadowWidth > 64 || !style.shadowColor.isValid())
        return std::nullopt;
    if (stream.atEnd())
        return style;
    quint32 marker = 0;
    quint8 version = 0;
    QByteArray geometry;
    stream >> marker >> version >> style.regionScale >> geometry;
    if (version >= 2)
        stream >> style.backgroundOpacityPercent;
    if (version == 3 || version == 4) {
        quint8 type = 0;
        stream >> type >> style.borderWidth >> style.borderColor;
        if (type > 1 || style.borderWidth < 0 || style.borderWidth > 64 ||
            !style.borderColor.isValid())
            return std::nullopt;
        style.borderType = static_cast<ScreenshotSelectionBorderType>(type);
        style.borderColor.setAlpha(255);
    }
    if (version == 4)
        stream >> style.backgroundBlurPercent;
    if (stream.status() != QDataStream::Ok || !stream.atEnd() || marker != 0x53535247 ||
        version < 1 || version > 4 || style.backgroundOpacityPercent < 0 ||
        style.backgroundOpacityPercent > 100 || style.backgroundBlurPercent < 0 ||
        style.backgroundBlurPercent > 100 || !std::isfinite(style.regionScale) ||
        style.regionScale <= 0 || style.regionScale > 256)
        return std::nullopt;
    if (!geometry.isEmpty()) {
        style.region =
            ScreenshotRegionGeometry::fromJson(QJsonDocument::fromJson(geometry).object());
        if (!style.region || style.region->isEmpty())
            return std::nullopt;
    }
    return style;
}

} // namespace snow_shot::storage::pinned_window_storage
