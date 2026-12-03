// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "screenshotpinnedcropgeometry.h"
#include "snow_shot/presentation/screenshotpinnedrenderpreparation.h"

namespace screenshot_pinned_export {

// The source crop is always in original pixels. The drawing session and open OCR
// overlays use the displayed canvas, including for records written by older versions.
struct Geometry {
    QSize pixels;
    QRectF canvas;
    QTransform orientation;
    QTransform displayedToCanvas;
    std::optional<QRectF> crop;
};

inline Geometry geometry(QSize pixels, QRectF source, QRectF displayed, QTransform orientation,
                         std::optional<QRectF> sourceCrop, bool ignoreTransform) {
    namespace crop = screenshot_pinned_crop_geometry;
    const QSize oriented = QImage::trueMatrix(orientation, pixels.width(), pixels.height())
                               .mapRect(QRect(QPoint(), pixels))
                               .size();
    source = crop::untransformedCanvasRect(source, displayed, pixels, oriented);
    if (!crop::valid(displayed) && !pixels.isEmpty()) {
        displayed = {source.topLeft(),
                     QSizeF(oriented.width() * source.width() / pixels.width(),
                            oriented.height() * source.height() / pixels.height())};
    }
    Geometry result{oriented, displayed, orientation, {}, {}};
    if (ignoreTransform && !orientation.isIdentity()) {
        result = {pixels,
                  source,
                  {},
                  crop::displayedToUntransformedCanvas(pixels, orientation, displayed, source),
                  {}};
    }
    if (sourceCrop && crop::valid(*sourceCrop) && QRectF(QPointF(), pixels).contains(*sourceCrop))
        result.crop =
            crop::sourceToCanvas(pixels, result.orientation, result.canvas).mapRect(*sourceCrop);
    return result;
}

struct Appearance {
    QSize pixels;
    qreal scale;
    qreal opacity;
    ScreenshotResultStyle style;
};

inline std::optional<Appearance> appearance(QSize pixels, QRectF canvas, double zoom, int opacity,
                                            const ScreenshotResultStyle& style,
                                            snow_shot::storage::PinnedImageExportOptions options) {
    if (pixels.isEmpty() || !screenshot_pinned_crop_geometry::valid(canvas))
        return std::nullopt;
    const qreal scale = options.ignoreScale ? pixels.width() / canvas.width()
                                            : screenshotPinnedRenderScale(zoom, pixels, canvas);
    if (!std::isfinite(scale) || scale <= 0)
        return std::nullopt;
    if (!options.ignoreScale) {
        const QSizeF size = canvas.size() * scale;
        if (!std::isfinite(size.width()) || !std::isfinite(size.height()) ||
            size.width() > std::numeric_limits<int>::max() ||
            size.height() > std::numeric_limits<int>::max())
            return std::nullopt;
        pixels = size.toSize().expandedTo({1, 1});
    }
    return Appearance{pixels, scale, options.ignoreOpacity ? 1.0 : qBound(0, opacity, 100) / 100.0,
                      ScreenshotResultCompositor::scaledStyle(style, scale)};
}
} // namespace screenshot_pinned_export
