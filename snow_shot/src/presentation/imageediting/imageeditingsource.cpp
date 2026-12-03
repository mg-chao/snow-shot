// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/imageeditingdocument.h"
#include "snow_shot/presentation/screenshotimagesource.h"
#include <QColorSpace>
#include <QCoreApplication>
#include <algorithm>

namespace snow_shot::presentation {
namespace {
QString loadError() {
    return QCoreApplication::translate("ImageEditingWindow", "The image could not be loaded");
}
} // namespace

QImage renderImageEditingBaseImage(const ScreenshotImageSource& source, const QRectF& canvasRect,
                                   const QSize& pixelSize) {
    if (!source.isValid())
        return {};
    QList<CanvasExportSource> sources;
    if (source.isMaterialized()) {
        sources.append({source.materializedImage, source.materializedCanvasRect, {}});
    } else {
        sources.reserve(source.layers.size());
        for (const auto& layer : source.layers) {
            const auto visible = layer.imageCanvasRect.intersected(canvasRect);
            if (visible.isEmpty())
                continue;
            // The output already clips the selection. Avoid an additional rounded clip at
            // fractional source edges unless the layer excludes pixels inside the output.
            const auto coverage = layer.destinationCanvasRect.contains(visible)
                                      ? QRectF{}
                                      : layer.destinationCanvasRect;
            sources.append({layer.image, layer.imageCanvasRect, coverage});
        }
    }
    auto image = SnowCanvasRuntime::renderImageSourcesToImage(canvasRect, pixelSize, sources);
    image.setColorSpace(QColorSpace::SRgb);
    return image;
}

void restrictImageEditingSource(ImageEditingSource& source, const QRectF& visible) {
    const QRectF full = source.canvasRect;
    if (source.image.isNull())
        source.image = renderImageEditingBaseImage(source.layeredImage, full, source.pixelSize);
    if (source.image.isNull() || full.isEmpty() || visible.isEmpty())
        return;
    const auto colorSpace = source.image.colorSpace();
    const qreal sx = source.image.width() / full.width();
    const qreal sy = source.image.height() / full.height();
    source.samplingSources.append({source.image, full});
    QRectF rasterBounds = full;
    if (source.resultStyle) {
        // Bake text marks before masking the full backdrop. Painting them after the crop
        // would restore transparent pixels outside the pin's rounded or shaped selection.
        if (!source.textAnnotations.empty()) {
            source.image =
                renderScreenshotTextAnnotations(source.image, full, source.textAnnotations);
            if (source.image.isNull()) {
                source.error = loadError();
                return;
            }
            source.textAnnotations = {};
        }
        const auto style = ScreenshotResultCompositor::scaledStyle(*source.resultStyle, sx);
        const auto layout =
            ScreenshotResultCompositor::layoutForContent(source.image.size(), style);
        source.image = ScreenshotResultCompositor::compose(source.image, style);
        rasterBounds =
            QRectF(full.x() + layout.outputRect.x() / sx, full.y() + layout.outputRect.y() / sy,
                   layout.outputRect.width() / sx, layout.outputRect.height() / sy);
        source.resultStyle.reset();
    }
    source.image = SnowCanvasRuntime::renderImageSourcesToImage(
        visible,
        QSize(std::max(1, qRound(visible.width() * sx)),
              std::max(1, qRound(visible.height() * sy))),
        {{source.image, rasterBounds}});
    source.image.setColorSpace(colorSpace);
    source.canvasRect = visible;
    source.pixelSize = source.image.size();
    source.layeredImage = {};
}

ImageEditingSource readImageEditingHistory(storage::CaptureHistoryRepository& repository,
                                           const storage::CaptureHistoryRecord& record) {
    return completeImageEditingComposite(
        {}, repository.loadResultImagePreservingRecord(record).value_or(QImage()));
}
ImageEditingSource readImageEditingPinned(storage::PinnedWindowRecord record,
                                          const ScreenshotPinnedRenderPreparation& preparation) {
    const auto name = record.originalFileName;
    auto rendered = renderScreenshotPinnedImageRecord(std::move(record), preparation, {}, {},
                                                      ScreenshotPinnedRenderMode::SourceResolution);
    ImageEditingSource result;
    result.originalFileName = name;
    result.error = std::move(rendered.error);
    return completeImageEditingComposite(std::move(result), std::move(rendered.image));
}

ImageEditingSource readImageEditingPinned(storage::PinnedWindowRecord record,
                                          const ScreenshotPinnedTextPreparation& preparation) {
    ScreenshotPinnedRenderPreparation rendering;
    rendering.text = preparation;
    rendering.font = QFont();
    rendering.textColor = Qt::black;
    rendering.backgroundColor = preparation.baseColor;
    rendering.exportOptions = storage::pinnedImageExportOptions();
    return readImageEditingPinned(std::move(record), rendering);
}

ScreenshotExportSource imageEditingCompositeSource(const ImageEditingSource& source) {
    if (!source.resultStyle)
        return {};
    return imageEditingExportSource(source);
}

ScreenshotExportSource imageEditingExportSource(const ImageEditingSource& source) {
    auto outputStyle = source.resultStyle.value_or(ScreenshotResultStyle{});
    const qreal scale =
        source.canvasRect.width() > 0 ? source.image.width() / source.canvasRect.width() : 1.0;
    outputStyle = ScreenshotResultCompositor::scaledStyle(outputStyle, scale);
    ScreenshotPinnedViewportExportSource viewport{source.canvasSession, source.image,
                                                  source.canvasRect,    source.image.size(),
                                                  outputStyle,          source.smartErase};
    viewport.samplingSources = source.samplingSources;
    viewport.textAnnotations = source.textAnnotations;
    return ScreenshotExportSource::fromPinnedViewport(std::move(viewport));
}

ImageEditingSource completeImageEditingComposite(ImageEditingSource source, QImage image) {
    source.image = std::move(image);
    source.layeredImage = {};
    source.pixelSize = source.image.size();
    source.canvasRect = QRectF(QPointF(), QSizeF(source.pixelSize));
    source.canvasSession.clear();
    source.canvasHistory.clear();
    source.smartErase = {};
    source.samplingSources.clear();
    source.recognition = {};
    source.resultStyle.reset();
    source.textAnnotations = {};
    source.flattened = true;
    if (source.image.isNull())
        source.error = loadError();
    return source;
}
} // namespace snow_shot::presentation
