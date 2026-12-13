// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/screenshotcapturepixels.h"
#include <QColorSpace>
#include <QRectF>
#include <QPainter>

// A small, immutable overlay in the source raster's local pixel coordinates.
struct ScreenshotCursorPatch {
    QImage image{};
    QRect pixelRect{};

    [[nodiscard]] bool fits(const QImage& base) const {
        return screenshotCaptureCursorPatchFits(base, image, pixelRect);
    }

    [[nodiscard]] QRectF canvasRect(const QImage& base, const QRectF& bounds) const {
        if (!fits(base))
            return {};
        const qreal sx = bounds.width() / base.width();
        const qreal sy = bounds.height() / base.height();
        return {bounds.x() + pixelRect.x() * sx, bounds.y() + pixelRect.y() * sy,
                pixelRect.width() * sx, pixelRect.height() * sy};
    }

    [[nodiscard]] ScreenshotCursorPatch scaled(const QImage& base, QSize size) const {
        if (!fits(base) || size.isEmpty())
            return {};
        if (size == base.size())
            return *this;
        // Map both edges with the actual rounded scale, including fractional offsets.
        const QRectF target = canvasRect(base, QRectF(QPointF(), size));
        const QRect rect = target.toAlignedRect().intersected(QRect(QPoint(), size));
        QImage pixels(rect.size(), QImage::Format_ARGB32_Premultiplied);
        if (pixels.isNull())
            return {};
        pixels.setColorSpace(image.colorSpace());
        pixels.fill(Qt::transparent);
        QPainter painter(&pixels);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.drawImage(target.translated(-rect.topLeft()), image);
        painter.end();
        return {std::move(pixels), rect};
    }
};

struct ScreenshotCaptureImage {
    QImage image{};
    ScreenshotCursorPatch cursor{};
    bool cursorVisible = false;
};
