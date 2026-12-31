#pragma once

#include "snow_shot/image/screenshotselectionrasterplan.h"
#include "snow_draw_qt/snow_canvas_export_types.h"
#include "snow_draw_qt/snow_canvas_image.h"
#include "snow_draw_qt/snow_canvas_region_filter.h"

#include <QColorSpace>
#include <QPainter>
#include <algorithm>
#include <cmath>
#include <functional>

namespace screenshot_selection_background {
enum class CaptureArea { FullResult, Content };

struct Span {
    qint64 sourceBegin;
    int destinationBegin;
    int destinationEnd;
};

// Extend each occupied crop into the spacing at its native scale. Adjacent
// crops meet at a hard midpoint clip; an odd extra pixel goes right/bottom.
// Keep axes separate so sparse selections need no Cartesian tile list or
// uncompressed source raster.
inline QVector<Span> spans(const QVector<screenshot_layout_compaction::Band>& bands,
                           int sourceExtent, int leading, int trailing, int samplingPadding) {
    if (bands.isEmpty())
        return {{-qint64(leading) - samplingPadding, -samplingPadding,
                 sourceExtent + leading + trailing + samplingPadding}};
    QVector<Span> result;
    result.reserve(bands.size());
    int begin = -leading - samplingPadding;
    for (qsizetype i = 0; i < bands.size(); ++i) {
        const auto& band = bands[i];
        const int bandEnd = band.destination + band.end - band.begin;
        const int end = i + 1 < bands.size() ? bandEnd + (bands[i + 1].destination - bandEnd) / 2
                                             : bandEnd + trailing + samplingPadding;
        result.append(
            {qint64(band.begin) + begin - band.destination, begin + leading, end + leading});
        begin = end;
    }
    return result;
}

inline bool paintCapture(QImage& image, const QPoint& imageOrigin,
                         const QList<CanvasExportSource>& sources, const QRectF& selection,
                         const QSizeF& canvasUnitsPerPixel, const QVector<Span>& columns,
                         const QVector<Span>& rows, const std::function<bool()>& cancelled) {
    const QRect imageBounds(imageOrigin, image.size());
    const auto firstSpan = [](const QVector<Span>& spans, int start) {
        return std::lower_bound(
            spans.cbegin(), spans.cend(), start,
            [](const Span& span, int pixel) { return span.destinationEnd <= pixel; });
    };
    const auto firstColumn = firstSpan(columns, imageBounds.left());
    const qreal sx = canvasUnitsPerPixel.width();
    const qreal sy = canvasUnitsPerPixel.height();
    QPainter painter(&image);
    painter.translate(-QPointF(imageOrigin));
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    for (auto row = firstSpan(rows, imageBounds.top());
         row != rows.cend() && row->destinationBegin <= imageBounds.bottom(); ++row) {
        for (auto column = firstColumn;
             column != columns.cend() && column->destinationBegin <= imageBounds.right();
             ++column) {
            if (cancelled && cancelled())
                return false;
            const QRectF destination(column->destinationBegin, row->destinationBegin,
                                     column->destinationEnd - column->destinationBegin,
                                     row->destinationEnd - row->destinationBegin);
            const QRectF source(selection.x() + static_cast<qreal>(column->sourceBegin) * sx,
                                selection.y() + static_cast<qreal>(row->sourceBegin) * sy,
                                destination.width() * sx, destination.height() * sy);
            painter.setClipRect(destination);
            for (const auto& layer : sources) {
                if (layer.image.isNull() || layer.canvasRect.isEmpty())
                    continue;
                const QRectF intersection = source.intersected(layer.canvasRect);
                if (intersection.isEmpty())
                    continue;
                const QRectF from(
                    (intersection.x() - layer.canvasRect.x()) * layer.image.width() /
                        layer.canvasRect.width(),
                    (intersection.y() - layer.canvasRect.y()) * layer.image.height() /
                        layer.canvasRect.height(),
                    intersection.width() * layer.image.width() / layer.canvasRect.width(),
                    intersection.height() * layer.image.height() / layer.canvasRect.height());
                const auto toPixels = [&](const QRectF& rect) {
                    return QRectF(destination.x() + (rect.x() - source.x()) / sx,
                                  destination.y() + (rect.y() - source.y()) / sy, rect.width() / sx,
                                  rect.height() / sy);
                };
                if (!layer.coverage.isEmpty()) {
                    // Keep the full sampling transform, including any guard pixels,
                    // while restricting the layer to its share of the capture.
                    const auto clip = layer.coverage.intersected(intersection);
                    if (clip.isEmpty())
                        continue;
                    painter.save();
                    painter.setClipRect(toPixels(clip), Qt::IntersectClip);
                }
                painter.drawImage(toPixels(intersection), layer.image, from);
                if (!layer.coverage.isEmpty())
                    painter.restore();
            }
        }
    }
    return true;
}

// Keep the reduced sampling phase shared by every crop of the same raster.
inline QImage blurTile(const QImage& source, const QRect& pixels, const QPoint& sourceOrigin,
                       SnowCanvasRegionFilterParameters parameters,
                       SnowCanvasRegionFilterScratch& scratch) {
    auto result = snowCanvasAllocateImage(pixels.size(), QImage::Format_ARGB32_Premultiplied);
    parameters.gridOriginInImage = QPointF(std::round(parameters.gridOriginInImage.x()),
                                           std::round(parameters.gridOriginInImage.y())) -
                                   QPointF(sourceOrigin);
    if (result.isNull() ||
        !applySnowCanvasGaussianBlurCrop(source, result, pixels.translated(-sourceOrigin),
                                         parameters, &scratch))
        return {};
    result.setColorSpace(source.colorSpace());
    return result;
}
} // namespace screenshot_selection_background

// Compute sampling spans in full-result coordinates even for content-only
// captures. Removing the insets from the spans would change edge filtering.
inline QImage renderScreenshotSelectionBackground(
    const QList<CanvasExportSource>& sources, const QRectF& selection, const QSize& sourcePixelSize,
    const ScreenshotResultStyle& outputStyle, const ScreenshotLayoutCompactionPlan* plan = nullptr,
    const std::function<bool()>& cancelled = {},
    screenshot_selection_background::CaptureArea area =
        screenshot_selection_background::CaptureArea::FullResult) {
    using namespace screenshot_selection_background;
    // Annotated exports also use this sampler to obtain their foreground.
    if ((area == CaptureArea::FullResult && !outputStyle.shouldRenderBackground()) ||
        selection.isEmpty() || sourcePixelSize.isEmpty() || (plan && !plan->isValid()))
        return {};
    const QSize contentSize = plan ? plan->outputSize : sourcePixelSize;
    if (!std::isfinite(selection.x()) || !std::isfinite(selection.y()) ||
        !std::isfinite(selection.width()) || !std::isfinite(selection.height()) ||
        (plan && plan->sourceSize != sourcePixelSize) || (cancelled && cancelled()))
        return {};
    const auto layout = ScreenshotResultCompositor::layoutForContent(contentSize, outputStyle);
    if (!layout.isValid() || qint64(layout.outputRect.width()) * layout.outputRect.height() >
                                 ScreenshotSelectionRasterPlan::maximumRasterPixels)
        return {};
    const QSizeF canvasUnitsPerPixel(selection.width() / sourcePixelSize.width(),
                                     selection.height() / sourcePixelSize.height());
    if (canvasUnitsPerPixel.isEmpty())
        return {};
    const int blurPercent = std::clamp(outputStyle.backgroundBlurPercent, 0, 100);
    SnowCanvasRegionFilterParameters parameters;
    int support = 0;
    if (blurPercent > 0) {
        parameters = snowCanvasGaussianBlurParameters(blurPercent / 100.0,
                                                      1.0 / canvasUnitsPerPixel.width());
        const qreal sigma = parameters.logicalSigma * parameters.devicePixelRatio;
        // Even a one-pixel tile would exceed the raster budget with this much support.
        if (!std::isfinite(sigma) ||
            sigma * sigma > ScreenshotSelectionRasterPlan::maximumRasterPixels)
            return {};
        support = snowCanvasRegionFilterSupportPixels(parameters);
        parameters.gridOriginInImage = QPointF(layout.contentRect.topLeft()) -
                                       QPointF(selection.x() / canvasUnitsPerPixel.width(),
                                               selection.y() / canvasUnitsPerPixel.height());
    }
    const auto insets = layout.effectInsets;
    const bool compacted = plan && plan->changed;
    const auto columns =
        spans(compacted ? plan->columns : QVector<screenshot_layout_compaction::Band>{},
              sourcePixelSize.width(), insets.left(), insets.right(), support);
    const auto rows = spans(compacted ? plan->rows : QVector<screenshot_layout_compaction::Band>{},
                            sourcePixelSize.height(), insets.top(), insets.bottom(), support);
    const QRect target = area == CaptureArea::Content ? layout.contentRect : layout.outputRect;
    QImage result =
        snowCanvasAllocateZeroedImage(target.size(), QImage::Format_ARGB32_Premultiplied);
    if (result.isNull())
        return {};
    result.setColorSpace(QColorSpace::SRgb);
    if (support == 0)
        return paintCapture(result, target.topLeft(), sources, selection, canvasUnitsPerPixel,
                            columns, rows, cancelled)
                   ? result
                   : QImage{};

    constexpr int tileSide = 512;
    SnowCanvasRegionFilterScratch scratch;
    QPainter painter(&result);
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    for (int y = 0; y < result.height(); y += tileSide) {
        for (int x = 0; x < result.width(); x += tileSide) {
            if (cancelled && cancelled())
                return {};
            const QRect tile = QRect(x, y, tileSide, tileSide).intersected(result.rect());
            const QRect targetTile = tile.translated(target.topLeft());
            const QRect samples = targetTile.adjusted(-support, -support, support, support);
            if (qint64(samples.width()) * samples.height() >
                ScreenshotSelectionRasterPlan::maximumRasterPixels)
                return {};
            auto source = snowCanvasAllocateZeroedImage(samples.size(), result.format());
            if (source.isNull() || !paintCapture(source, samples.topLeft(), sources, selection,
                                                 canvasUnitsPerPixel, columns, rows, cancelled))
                return {};
            const auto filtered =
                blurTile(source, targetTile, samples.topLeft(), parameters, scratch);
            if (filtered.isNull() || (cancelled && cancelled()))
                return {};
            painter.drawImage(tile.topLeft(), filtered);
        }
    }
    painter.end();
    return result;
}

inline QImage composeScreenshotSelectionWithBackground(
    const QImage& content, const QList<CanvasExportSource>& sources, const QRectF& selection,
    const QSize& sourcePixelSize, const ScreenshotResultStyle& outputStyle,
    const ScreenshotLayoutCompactionPlan* plan = nullptr,
    const std::function<bool()>& cancelled = {}, qreal outputOpacity = 1.0) {
    if (cancelled && cancelled())
        return {};
    QImage background;
    if (outputStyle.shouldRenderBackground()) {
        background = renderScreenshotSelectionBackground(sources, selection, sourcePixelSize,
                                                         outputStyle, plan, cancelled);
        if (background.isNull() || (cancelled && cancelled()))
            return {};
    }
    return ScreenshotResultCompositor::compose(content, outputStyle, 1.0, outputOpacity,
                                               background);
}
