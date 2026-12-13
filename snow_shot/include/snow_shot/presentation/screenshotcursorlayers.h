// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/screenshotcursorpatch.h"
#include "snow_shot/presentation/screenshotimagesource.h"
#include <cmath>

// A replacement already includes the background. Clip the shared clean raster so
// even translucent pixels are painted once, and keep it available for smart erase.
[[nodiscard]] inline QList<ScreenshotImageLayer>
screenshotReplacementLayers(const QImage& image, const QRectF& bounds, const QImage& patch,
                            const QRectF& patchBounds, const QRectF& coverage) {
    QList<ScreenshotImageLayer> layers;
    const auto append = [&](qreal x, qreal y, qreal w, qreal h) {
        if (w > 0 && h > 0)
            layers.append({image, bounds, QRectF(x, y, w, h), false});
    };
    append(bounds.left(), bounds.top(), bounds.width(), coverage.top() - bounds.top());
    append(bounds.left(), coverage.bottom(), bounds.width(), bounds.bottom() - coverage.bottom());
    append(bounds.left(), coverage.top(), coverage.left() - bounds.left(), coverage.height());
    append(coverage.right(), coverage.top(), bounds.right() - coverage.right(), coverage.height());
    layers.append({patch, patchBounds, coverage, false, image, bounds});
    return layers;
}

// Interactive layers have no fixed output grid. Exports know the final projection
// and must composite the cursor with the underlying pixels before filtering.
[[nodiscard]] inline QList<ScreenshotImageLayer>
screenshotImageLayers(const QImage& image, const QRectF& bounds,
                      const ScreenshotCursorPatch& cursor, bool visible,
                      const QRectF& selection = {}, const QSizeF& output = {}) {
    if (image.isNull())
        return {};
    const QRectF rect = visible ? cursor.canvasRect(image, bounds) : QRectF{};
    if (rect.isEmpty())
        return {{image, bounds, bounds}};

    const auto separateLayers = [&]() -> QList<ScreenshotImageLayer> {
        if (!cursor.image.hasAlphaChannel())
            return {{image, bounds, bounds}, {cursor.image, rect, rect, false}};
        return screenshotReplacementLayers(image, bounds, cursor.image, rect, rect);
    };
    if (selection.isEmpty() || output.isEmpty())
        return separateLayers();

    const qreal sx = output.width() / selection.width();
    const qreal sy = output.height() / selection.height();
    const qreal left = (bounds.left() - selection.left()) * sx;
    const qreal top = (bounds.top() - selection.top()) * sy;
    if (qFuzzyCompare(bounds.width() * sx, qreal(image.width())) &&
        qFuzzyCompare(bounds.height() * sy, qreal(image.height())) && left == std::round(left) &&
        top == std::round(top))
        return separateLayers();

    // Qt steps horizontally in fixed point. Splitting a scanline at the cursor
    // restarts that step and changes unrelated pixels to its right. Copy only
    // the affected rows, keeping the original horizontal origin and width.
    const qreal rowHeight = bounds.height() / image.height();
    const qreal step = rowHeight * sy;
    // Bilinear samples reach half a source pixel past the cursor. Snap the cuts
    // to output rows and retain one extra source row for interpolation.
    const QRectF footprint = QRectF(cursor.pixelRect).adjusted(0, -0.5, 0, 0.5);
    const qreal first = std::floor(top + footprint.top() * step);
    const qreal last = std::ceil(top + footprint.bottom() * step);
    const QRectF coverage =
        QRectF(bounds.left(), selection.top() + first / sy, bounds.width(), (last - first) / sy)
            .intersected(bounds);
    const int start = qFloor(qMax(0., (first - top) / step - 1));
    const int end = qCeil(qMin(qreal(image.height()), (last - top) / step + 1));
    const QRect rows(0, start, image.width(), end - start);
    const ScreenshotCursorPatch local{cursor.image, cursor.pixelRect.translated(0, -start)};
    const auto patch = local.composited(image.copy(rows));
    if (patch.isNull())
        return separateLayers();
    const QRectF patchBounds(bounds.left(), bounds.top() + start * rowHeight, bounds.width(),
                             rows.height() * rowHeight);
    return screenshotReplacementLayers(image, bounds, patch, patchBounds, coverage);
}
