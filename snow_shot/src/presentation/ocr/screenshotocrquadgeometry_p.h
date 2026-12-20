// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QPolygonF>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace snow_shot::presentation::ocr {
inline constexpr qreal kOcrRegionExpansionFraction = 0.15;
inline constexpr qreal kOcrRegionExpansionMinimum = 2.0;
inline constexpr qreal kOcrRegionExpansionMaximum = 6.0;
inline bool finitePoint(const QPointF& point) {
    // Keep rounding and QRegion arithmetic away from integer overflow as well as NaNs.
    constexpr qreal limit = std::numeric_limits<int>::max() / 4.0;
    return std::isfinite(point.x()) && std::isfinite(point.y()) && std::abs(point.x()) < limit &&
           std::abs(point.y()) < limit;
}

inline bool finitePolygon(const QPolygonF& polygon) {
    return std::all_of(polygon.cbegin(), polygon.cend(), finitePoint);
}

inline bool convexQuad(const QPolygonF& quad) {
    if (quad.size() != 4 || !finitePolygon(quad)) {
        return false;
    }
    qreal winding = 0;
    for (int i = 0; i < 4; ++i) {
        const QPointF a = quad[(i + 1) % 4] - quad[i];
        const QPointF b = quad[(i + 2) % 4] - quad[(i + 1) % 4];
        const qreal cross = a.x() * b.y() - a.y() * b.x();
        if (QPointF::dotProduct(a, a) < 1e-12 || std::abs(cross) < 1e-8 ||
            (i > 0 && cross * winding <= 0)) {
            return false;
        }
        winding = cross;
    }
    return true;
}

inline qreal edgeLength(const QPointF& first, const QPointF& second) {
    return std::hypot(second.x() - first.x(), second.y() - first.y());
}

inline QSizeF quadSize(const QPolygonF& quad) {
    if (quad.size() != 4)
        return {};
    return {(edgeLength(quad[0], quad[1]) + edgeLength(quad[3], quad[2])) / 2,
            (edgeLength(quad[0], quad[3]) + edgeLength(quad[1], quad[2])) / 2};
}

// Erasure is derived in source pixels, independently of recognition/selection and text fitting.
// Offset the edges, not the corners radially: a long line needs the same vertical coverage as a
// short one. The extra pixel protects the outer antialiasing fringe and QRegion's rounding.
inline QPolygonF eraseQuad(const QPolygonF& quad) {
    if (!convexQuad(quad)) {
        return quad;
    }
    const qreal width = std::max(edgeLength(quad[0], quad[1]), edgeLength(quad[3], quad[2]));
    const qreal height = std::max(edgeLength(quad[0], quad[3]), edgeLength(quad[1], quad[2]));
    const qreal margin = std::clamp(std::min(width, height) * kOcrRegionExpansionFraction,
                                    kOcrRegionExpansionMinimum, kOcrRegionExpansionMaximum) +
                         1;
    const QPointF center = (quad[0] + quad[1] + quad[2] + quad[3]) / 4;
    std::array<QPointF, 4> normals;
    for (int side = 0; side < 4; ++side) {
        const QPointF edge = quad[(side + 1) % 4] - quad[side];
        QPointF normal(-edge.y(), edge.x());
        normal /= std::hypot(normal.x(), normal.y());
        if (QPointF::dotProduct(normal, center - quad[side]) > 0)
            normal = -normal;
        normals[static_cast<std::size_t>(side)] = normal;
    }
    QPolygonF expanded;
    expanded.reserve(4);
    for (int corner = 0; corner < 4; ++corner) {
        const QPointF a = normals[static_cast<std::size_t>((corner + 3) % 4)];
        const QPointF b = normals[static_cast<std::size_t>(corner)];
        // Bound the miter for malformed, extremely acute detector quads.
        const qreal denominator = std::max<qreal>(0.25, 1 + QPointF::dotProduct(a, b));
        expanded.push_back(quad[corner] + (a + b) * (margin / denominator));
    }
    return expanded;
}

} // namespace snow_shot::presentation::ocr
