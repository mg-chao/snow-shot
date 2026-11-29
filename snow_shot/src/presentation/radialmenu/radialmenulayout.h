// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/storage/radialmenusettings.h"
#include <QPainterPath>
#include <QRect>
#include <algorithm>
#include <cmath>
#include <numbers>

namespace snow_shot::presentation::radial {
inline constexpr int preferredDiameter = 256;
inline constexpr int sectorsPerRing = storage::radialMenuSectorsPerRing;
inline constexpr int maxRings = 2;
inline constexpr int capacity = storage::radialMenuCapacity;
inline constexpr qreal sectorDegrees = 360.0 / sectorsPerRing;
inline constexpr int outside = -2;
inline constexpr int cancel = -1;

[[nodiscard]] inline constexpr bool isSector(int slot) {
    return slot >= 0 && slot < capacity;
}

struct Layout {
    explicit Layout(qreal outerRadius = 0, bool showOuterRing = true)
        : radius(outerRadius), outerRingVisible(showOuterRing) {}

    qreal radius;
    bool outerRingVisible;
    [[nodiscard]] int ringCount() const {
        return outerRingVisible ? maxRings : 1;
    }
    [[nodiscard]] static int ringOf(int slot) {
        return slot < 0 ? -1 : slot / sectorsPerRing;
    }
    [[nodiscard]] static qreal sectorStartAngle(int slot) {
        return 90 + sectorDegrees * (0.5 - slot % sectorsPerRing);
    }
    [[nodiscard]] QPointF center() const {
        return {radius + 1, radius + 1};
    }
    [[nodiscard]] qreal hub() const {
        return radius / 3;
    }
    [[nodiscard]] QRectF hubContentBounds(qreal iconSize, qreal gap) const {
        const qreal inset = std::max(0.0, hub() - 2.0);
        const qreal width = std::max(1.0, std::floor(inset * 1.6));
        const auto halfHeightAtWidth = [inset](qreal w) {
            return std::sqrt(std::max(0.0, inset * inset - w * w * 0.25));
        };
        const qreal bottom = halfHeightAtWidth(width);
        // The narrower cancel icon fits above the text's inscribed rectangle.
        // Both the top of the icon and the top of the first line must clear the rim.
        const qreal top = std::max(-halfHeightAtWidth(iconSize), -bottom - iconSize - gap);
        return {center() + QPointF(-width * 0.5, top), QSizeF(width, bottom - top)};
    }
    [[nodiscard]] qreal ringBoundary(int boundary) const {
        return hub() + (radius - hub()) * boundary / maxRings;
    }
    [[nodiscard]] qreal visibleRadius() const {
        return ringBoundary(ringCount());
    }
    [[nodiscard]] QRectF circle(qreal r) const {
        return {center() - QPointF(r, r), QSizeF(2 * r, 2 * r)};
    }
    [[nodiscard]] QPointF polar(qreal r, qreal clockwiseDegrees) const {
        const qreal angle = clockwiseDegrees * std::numbers::pi / 180;
        return center() + QPointF(r * std::sin(angle), -r * std::cos(angle));
    }
    [[nodiscard]] QPointF itemCenter(int slot) const {
        const int ring = ringOf(slot);
        return polar((ringBoundary(ring) + ringBoundary(ring + 1)) * 0.5,
                     sectorDegrees * (slot % sectorsPerRing));
    }
    [[nodiscard]] QPainterPath itemShape(int slot) const {
        const int ring = ringOf(slot);
        const qreal start = sectorStartAngle(slot);
        const auto outer = circle(ringBoundary(ring + 1));
        QPainterPath shape;
        shape.arcMoveTo(outer, start);
        shape.arcTo(outer, start, -sectorDegrees);
        shape.arcTo(circle(ringBoundary(ring)), start - sectorDegrees, sectorDegrees);
        shape.closeSubpath();
        return shape;
    }
    [[nodiscard]] int hit(QPointF local) const {
        const auto delta = local - center();
        const qreal distanceSquared = QPointF::dotProduct(delta, delta);
        if (radius <= 0 || distanceSquared > visibleRadius() * visibleRadius())
            return outside;
        if (distanceSquared < hub() * hub())
            return cancel;
        const qreal boundary = ringBoundary(1);
        const int ring = outerRingVisible && distanceSquared >= boundary * boundary ? 1 : 0;
        const qreal angle = std::atan2(delta.x(), -delta.y()) * 180 / std::numbers::pi;
        const auto sector =
            static_cast<int>(std::floor((angle + 360 + sectorDegrees * 0.5) / sectorDegrees));
        return ring * sectorsPerRing + sector % sectorsPerRing;
    }
    [[nodiscard]] static QRect placement(QPointF pointer, const QRect& available, int preferred) {
        const int size = std::min({preferred, available.width(), available.height()});
        if (size <= 0)
            return {};
        return {std::clamp(qRound(pointer.x() - size * 0.5), available.x(),
                           available.x() + available.width() - size),
                std::clamp(qRound(pointer.y() - size * 0.5), available.y(),
                           available.y() + available.height() - size),
                size, size};
    }
};
} // namespace snow_shot::presentation::radial
