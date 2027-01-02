// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_draw_qt/snow_canvas_orientation.h"
#include <QImage>
#include <algorithm>
#include <cmath>
#include <limits>

namespace snow_shot::presentation {

// Angles are whole degrees. Quarter turns are applied to the working pixels
// and the editable drawing. Only the residual tilt rotates the viewport.
class ImageEditingTransform final {
  public:
    enum class Operation {
        RotateClockwise,
        RotateCounterclockwise,
        FlipHorizontal,
        FlipVertical,
        Reset
    };

    static constexpr int halfTurn = 180;
    static constexpr int quarterTurn = halfTurn / 2;
    int angle() const {
        return m_angle;
    }
    int tilt() const {
        return m_angle - turns() * quarterTurn;
    }
    SnowCanvasOrientation axes() const {
        return SnowCanvasOrientation(turns() + (m_reflection == Reflection::Vertical ? 2 : 0),
                                     m_reflection != Reflection::None);
    }
    bool isIdentity() const {
        return m_angle == 0 && m_reflection == Reflection::None;
    }
    bool operator==(const ImageEditingTransform&) const = default;

    ImageEditingTransform withAngle(int angle) const {
        auto next = *this;
        next.m_angle = std::clamp(angle, -halfTurn, halfTurn);
        return next;
    }
    ImageEditingTransform applied(Operation operation) const {
        auto next = *this;
        switch (operation) {
        case Operation::Reset:
            return {};
        // Offset by a half turn so both remainders are nonnegative. An exact
        // multiple still advances by a full quarter turn.
        case Operation::RotateClockwise:
            next.m_angle += quarterTurn - (m_angle + halfTurn) % quarterTurn;
            break;
        case Operation::RotateCounterclockwise:
            next.m_angle -= quarterTurn - (halfTurn - m_angle) % quarterTurn;
            break;
        case Operation::FlipHorizontal:
        case Operation::FlipVertical: {
            // Reflections are in screen space. Two perpendicular mirrors are a half turn.
            const auto axis = operation == Operation::FlipHorizontal ? Reflection::Horizontal
                                                                     : Reflection::Vertical;
            next.m_angle = -m_angle;
            if (m_reflection != Reflection::None && m_reflection != axis)
                next.m_angle += halfTurn;
            next.m_reflection = m_reflection == Reflection::None ? axis : Reflection::None;
            break;
        }
        }
        if (next.m_angle > halfTurn)
            next.m_angle -= 2 * halfTurn;
        if (next.m_angle < -halfTurn)
            next.m_angle += 2 * halfTurn;
        return next;
    }

  private:
    // Break diagonal ties towards zero, independently of the direction of the last drag.
    int turns() const {
        const auto n = (std::abs(m_angle) + quarterTurn / 2 - 1) / quarterTurn;
        return m_angle < 0 ? -n : n;
    }
    enum class Reflection { None, Horizontal, Vertical };
    int m_angle = 0;
    Reflection m_reflection = Reflection::None;
};

// The output origin must match the rasterizer, including fractional pixel edges.
struct ImageEditingProjection {
    QTransform rotation;
    QTransform pixelsToOutput;
    QSize size;

    static ImageEditingProjection forImage(QSize pixels, QSizeF unitsPerPixel, int degrees) {
        if (degrees == 0 || pixels.isEmpty())
            return {{}, {}, pixels};
        // The editor rotates in canvas units. Express that same rotation in the
        // raster's basis, retaining its horizontal and vertical sampling densities.
        auto rotation = QTransform().rotate(degrees);
        const auto x = unitsPerPixel.width();
        const auto y = unitsPerPixel.height();
        if (!qFuzzyCompare(x, y))
            rotation = QTransform::fromScale(x, y) * rotation * QTransform::fromScale(1 / x, 1 / y);
        // trueMatrix rounds the origin to integer pixels. Leave space for an
        // additional partial pixel on either side before narrowing the extent.
        const auto extent = rotation.mapRect(QRectF(QPointF(), pixels));
        constexpr auto limit = std::numeric_limits<int>::max() - 2;
        if (!extent.isValid() || extent.width() > limit || extent.height() > limit)
            return {};
        const auto matrix = QImage::trueMatrix(rotation, pixels.width(), pixels.height());
        const auto bounds = matrix.mapRect(QRectF(QPointF(), pixels));
        return {rotation, matrix, bounds.toAlignedRect().size()};
    }
};

} // namespace snow_shot::presentation
