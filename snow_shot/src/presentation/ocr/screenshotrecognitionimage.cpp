#include "snow_draw_engine_qt/snow_canvas_image.h"
#include "snow_shot/presentation/screenshotrecognitionimage.h"
#include "snow_shot/presentation/screenshotselectionbackground.h"
#include "snow_shot/presentation/screenshotocrtextlayout.h"
#include "snow_shot/presentation/screenshotocrvisuals.h"
#include "snow_shot/presentation/screenshotselectionshadowrenderer.h"
#include <QPainter>
#include <QScopeGuard>
#include <algorithm>
#include <cmath>
#include <utility>

bool paintScreenshotRecognitionOverlay(QPainter& painter,
                                       const ScreenshotRecognitionImageSnapshot& snapshot,
                                       const QTransform& canvasToPainter,
                                       const std::function<bool()>& cancelled,
                                       std::optional<Qt::TransformationMode> upscalingMode) {
    const auto stopped = [&] { return cancelled && cancelled(); };
    if (stopped())
        return false;
    if (!snapshot.filteredImage.isNull() && snapshot.filteredCanvasRect.isValid()) {
        painter.save();
        painter.setTransform(snapshot.filteredToCanvas * canvasToPainter, true);
        if (upscalingMode) {
            const auto device = painter.deviceTransform();
            // Measure along the raster axes so a quarter turn keeps each extent with its source.
            const QSizeF targetPixels(
                snapshot.filteredCanvasRect.width() * std::hypot(device.m11(), device.m12()),
                snapshot.filteredCanvasRect.height() * std::hypot(device.m21(), device.m22()));
            const QSize sourcePixels = snapshot.filteredImage.size();
            const bool smooth = targetPixels.toSize() != sourcePixels &&
                                !snowCanvasUsesNearestNeighborForUpscaling(
                                    *upscalingMode, sourcePixels, targetPixels);
            painter.setRenderHint(QPainter::SmoothPixmapTransform, smooth);
        }
        painter.drawImage(snapshot.filteredCanvasRect, snapshot.filteredImage);
        painter.restore();
    }
    ScreenshotOcrTextLayout layout;
    for (const ScreenshotOcrLine& line : snapshot.lines) {
        if (stopped())
            return false;
        if (!line.quad.boundingRect().intersects(snapshot.canvasRect))
            continue;
        QTransform textToPainter;
        if (!configureScreenshotOcrTextLayout(layout, line, canvasToPainter, snapshot.font,
                                              snapshot.textColor, {}, &textToPainter))
            continue;
        painter.save();
        painter.setTransform(textToPainter, true);
        layout.paint(&painter);
        painter.restore();
    }
    if (stopped())
        return false;
    return paintScreenshotTextAnnotations(painter, snapshot.textAnnotations, canvasToPainter,
                                          nullptr, cancelled);
}

QImage renderScreenshotRecognitionImage(const ScreenshotRecognitionImageSnapshot& snapshot,
                                        const std::function<bool()>& cancelled) {
    const auto releaseCaches = qScopeGuard([&] {
        ScreenshotSelectionShadowRenderer::resetCacheForCurrentThread();
        resetScreenshotLayoutCompactionCache();
        if (snapshot.resultStyle.region)
            snapshot.resultStyle.region->clearDerivedCache();
    });
    const auto stopped = [&]() { return cancelled && cancelled(); };
    const QRectF rect = snapshot.canvasRect;
    if (snapshot.image.isNull() || !rect.isValid() || rect.isEmpty() || !std::isfinite(rect.x()) ||
        !std::isfinite(rect.y()) || !std::isfinite(rect.width()) || !std::isfinite(rect.height()) ||
        stopped()) {
        return {};
    }
    if (snapshot.visibleCanvasRect) {
        auto full = snapshot;
        full.visibleCanvasRect.reset();
        // A viewport retains the source geometry; compacting it would relocate hidden text.
        full.layoutCompaction.enabled = false;
        const auto image = renderScreenshotRecognitionImage(full, cancelled);
        const auto visible = *snapshot.visibleCanvasRect;
        const qreal sx = snapshot.image.width() / rect.width();
        const qreal sy = snapshot.image.height() / rect.height();
        const auto style = ScreenshotResultCompositor::scaledStyle(snapshot.resultStyle, sx);
        const auto layout =
            ScreenshotResultCompositor::layoutForContent(snapshot.image.size(), style);
        const QRect pixels(qRound((visible.x() - rect.x()) * sx) - layout.outputRect.x(),
                           qRound((visible.y() - rect.y()) * sy) - layout.outputRect.y(),
                           std::max(1, qRound(visible.width() * sx)),
                           std::max(1, qRound(visible.height() * sy)));
        return image.isNull() ? QImage() : image.copy(pixels);
    }
    if (snapshot.displayedBackgroundOnly && snapshot.lines.isEmpty() &&
        (snapshot.filteredImage.isNull() || !snapshot.filteredCanvasRect.isValid()) &&
        snapshot.textAnnotations.empty()) {
        const auto style = ScreenshotResultCompositor::normalizedStyle(snapshot.resultStyle);
        if (!style.region && style.cornerRadius == 0 && style.effectWidth() == 0 &&
            style.backgroundOpacityPercent == 0 && snapshot.outputOpacity == 1.0)
            return snapshot.image;
    }
    const QImage background = ScreenshotResultCompositor::normalizeImage(snapshot.image);
    QImage image = background;
    if (!snowCanvasDetachImage(image))
        return {};
    image.setDevicePixelRatio(1.0);
    QPainter painter(&image);
    if (!painter.isActive())
        return {};
    const QTransform canvasToPixels(
        image.width() / rect.width(), 0.0, 0.0, image.height() / rect.height(),
        -rect.x() * image.width() / rect.width(), -rect.y() * image.height() / rect.height());
    painter.setClipRect(image.rect());
    std::optional<ScreenshotRecognitionImageSnapshot> prepared;
    if (!snapshot.displayedBackgroundOnly &&
        (snapshot.filteredImage.isNull() || !snapshot.filteredCanvasRect.isValid()) &&
        std::ranges::any_of(snapshot.lines, &ScreenshotOcrLine::smartMergeTranslation)) {
        // Translation image copies can prepare their background before the live filter arrives.
        prepared = snapshot;
        ScreenshotOcrPresentation presentation;
        presentation.lines = snapshot.lines;
        prepareScreenshotOcrTextColors(presentation, background, rect);
        if (stopped())
            return {};
        prepareScreenshotOcrFillColors(presentation, background, rect, false);
        QRect filteredPixels;
        prepared->filteredImage = renderScreenshotOcrFilteredImage(
            background, rect, presentation, {}, std::max<qreal>(1.0, canvasToPixels.m11()),
            &filteredPixels);
        prepared->filteredCanvasRect =
            screenshotOcrFilteredImageCanvasRect(rect, snapshot.image.size(), filteredPixels);
        prepared->lines = std::move(presentation.lines);
    }
    if (!paintScreenshotRecognitionOverlay(painter, prepared ? *prepared : snapshot, canvasToPixels,
                                           cancelled))
        return {};
    painter.end();
    auto style =
        ScreenshotResultCompositor::scaledStyle(snapshot.resultStyle, image.width() / rect.width());
    std::shared_ptr<const ScreenshotLayoutCompactionPlan> backgroundPlan;
    const QSize sourcePixelSize = image.size();
    if (snapshot.layoutCompaction.enabled && style.region) {
        const auto plan = ScreenshotResultCompositor::layoutCompactionForContent(
            image.size(), style, snapshot.layoutCompaction);
        backgroundPlan = plan;
        if (!plan->isValid())
            return {};
        if (plan->changed) {
            QImage compacted = snowCanvasAllocateZeroedImage(plan->outputSize, image.format());
            if (compacted.isNull())
                return {};
            compacted.setColorSpace(image.colorSpace());
            QPainter compactPainter(&compacted);
            for (const auto& tile : plan->tiles)
                compactPainter.drawImage(tile.destination, image, tile.source);
            compactPainter.end();
            image = std::move(compacted);
            style = compactedScreenshotResultStyle(style, *plan);
        }
    }
    if (!style.shouldRenderBackground())
        return stopped()
                   ? QImage{}
                   : ScreenshotResultCompositor::compose(image, style, 1.0, snapshot.outputOpacity);
    const auto sources = snapshot.backgroundSources.isEmpty()
                             ? QList<CanvasExportSource>{{background, rect}}
                             : snapshot.backgroundSources;
    return composeScreenshotSelectionWithBackground(image, sources, rect, sourcePixelSize, style,
                                                    backgroundPlan.get(), cancelled,
                                                    snapshot.outputOpacity);
}
