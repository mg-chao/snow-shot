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

// Map an already composited frame using the same orientation and viewport as its pixels.
// In particular, a crop can cut through a rounded corner without creating a new corner.
inline std::optional<snow_shot::ImageFrame>
borderForViewport(const std::optional<snow_shot::ImageFrame>& original,
                  const QTransform& orientation, const QRectF& canvas, const QRectF& visible,
                  QSize output) {
    if (!original || original->sourceSize.isEmpty() ||
        !screenshot_pinned_crop_geometry::valid(canvas) ||
        !screenshot_pinned_crop_geometry::valid(visible) || output.isEmpty())
        return {};
    if (original->isEmpty())
        return snow_shot::ImageFrame::empty(output);
    if (!original->contentRect.isValid())
        return {};
    const auto toCanvas =
        screenshot_pinned_crop_geometry::sourceToCanvas(original->sourceSize, orientation, canvas);
    QTransform toPixels;
    toPixels.scale(output.width() / visible.width(), output.height() / visible.height());
    toPixels.translate(-visible.left(), -visible.top());
    const auto mapping = toCanvas * toPixels;
    const QRectF bounds{QPointF(), QSizeF(output)};
    const auto content = mapping.mapRect(original->contentRect);
    auto border = *original;
    border.sourceSize = output;
    border.contentRect = content.intersected(bounds);
    if (border.contentRect.isEmpty())
        return snow_shot::ImageFrame::empty(output);
    const auto sx = std::hypot(mapping.m11(), mapping.m12());
    const auto sy = std::hypot(mapping.m21(), mapping.m22());
    const auto& region = original->region;
    if (original->isRectangle() &&
        (original->cornerRadius == 0 || (qFuzzyCompare(sx, sy) && content == border.contentRect))) {
        border.region.reset();
        border.cornerRadius *= sx;
    } else {
        auto outline = mapping.map(
            screenshotSelectionPath(original->contentRect, region, original->cornerRadius));
        if (!bounds.contains(content)) {
            QPainterPath clip;
            clip.addRect(bounds);
            outline = outline.intersected(clip);
        }
        if (outline.isEmpty())
            return snow_shot::ImageFrame::empty(output);
        outline.translate(-border.contentRect.topLeft());
        border.region = ScreenshotRegionGeometry::fromPath(outline, ScreenshotRegionType::Curve);
        border.cornerRadius = 0;
    }
    return border;
}

struct Appearance {
    QSize pixels;
    qreal scale;
    qreal opacity;
};

inline std::optional<Appearance> appearance(QSize pixels, QRectF canvas, double zoom, int opacity,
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
    return Appearance{pixels, scale, options.ignoreOpacity ? 1.0 : qBound(0, opacity, 100) / 100.0};
}
} // namespace screenshot_pinned_export
