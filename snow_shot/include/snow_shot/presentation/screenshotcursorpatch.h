// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/screenshotcapturepixels.h"
#include <QRectF>
#include <QPainter>

// Final pixels over the cursor footprint, in the clean raster's local coordinates.
// Native capture resolves alpha and XOR once, before any sampling or resizing.
struct ScreenshotCursorPatch {
    QImage image{};
    QRect pixelRect{};

    [[nodiscard]] bool fits(const QImage& base) const {
        return screenshotCaptureCursorPatchFits(base, image, pixelRect);
    }

    [[nodiscard]] ScreenshotCapturePixel sample(const QImage& base, QPoint point) const {
        return screenshotCapturePixelAt(base, image, pixelRect, point);
    }

    [[nodiscard]] QRectF canvasRect(const QImage& base, const QRectF& bounds) const {
        if (!fits(base))
            return {};
        // Project the half-open edges independently so a clipped cursor ends
        // exactly at the capture boundary even at fractional scales.
        const auto edge = [&](int x, int y) {
            return QPointF(bounds.left() + bounds.width() * x / base.width(),
                           bounds.top() + bounds.height() * y / base.height());
        };
        return {edge(pixelRect.x(), pixelRect.y()),
                edge(pixelRect.x() + pixelRect.width(), pixelRect.y() + pixelRect.height())};
    }

    // Only materialize a complete raster for consumers that need one, such as a native pin.
    [[nodiscard]] QImage composited(QImage base) const {
        if (fits(base)) {
            QPainter painter(&base);
            painter.setCompositionMode(QPainter::CompositionMode_Source);
            painter.drawImage(pixelRect.topLeft(), image);
        }
        return base;
    }
};

struct ScreenshotCaptureImage {
    QImage image{};
    ScreenshotCursorPatch cursor{};
    bool cursorVisible = false;
};
