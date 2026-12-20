#include "snow_draw_qt/snow_canvas_image.h"
#include "snow_shot/presentation/screenshotrecognitionimage.h"
#include "snow_shot/image/screenshotdisplayimage.h"
#include "snow_shot/presentation/screenshotocrtextlayout.h"
#include "snow_shot/presentation/screenshotocrvisuals.h"
#include "snow_shot/presentation/screenshotocrtranslationspace.h"
#include <QPainter>
#include <algorithm>
#include <cmath>
#include <utility>

bool ScreenshotRecognitionImageSnapshot::fitTranslation(
    const snow_shot::presentation::TranslationLayoutInput& source,
    const std::function<bool()>& cancelled) {
    if (source.lines.size() != lines.size() || (cancelled && cancelled()))
        return false;
    if (!std::ranges::any_of(source.lines, &ScreenshotOcrLine::hasTranslationOutput))
        return true;

    // Contrast is resolved on the rendered background, which can be rotated or scaled.
    // Only transfer colors back to the source. The fitted rectangles are relative to each quad.
    ScreenshotOcrPresentation original;
    original.lines = source.lines;
    if (source.lines.constData() != lines.constData()) {
        ScreenshotOcrPresentation displayed;
        displayed.lines = lines;
        original.applyPreparedColors(displayed);
    }
    const auto space = source.resolveSpace(translationSpace, cancelled);
    const auto rects = snow_shot::presentation::TranslationFitter(space).fit(
        original.lines, font, textColor, source.pending, cancelled);
    if (cancelled && cancelled())
        return false;
    for (qsizetype i = 0; i < lines.size(); ++i) {
        const auto rect = rects.value(i);
        if (lines.at(i).translationRect != rect)
            lines[i].translationRect = rect;
    }
    return true;
}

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
        if (!line.displayQuad().boundingRect().intersects(snapshot.canvasRect))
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
        const auto image = renderScreenshotRecognitionImage(full, cancelled);
        const auto visible = *snapshot.visibleCanvasRect;
        const qreal sx = snapshot.image.width() / rect.width();
        const qreal sy = snapshot.image.height() / rect.height();
        const QRect pixels(
            qRound((visible.x() - rect.x()) * sx), qRound((visible.y() - rect.y()) * sy),
            std::max(1, qRound(visible.width() * sx)), std::max(1, qRound(visible.height() * sy)));
        return image.isNull() ? QImage() : image.copy(pixels);
    }
    if (snapshot.displayedBackgroundOnly && snapshot.lines.isEmpty() &&
        (snapshot.filteredImage.isNull() || !snapshot.filteredCanvasRect.isValid()) &&
        snapshot.textAnnotations.empty() && snapshot.outputOpacity == 1.0)
        return snapshot.image;
    QImage image = snow_shot::image::normalizeScreenshotDisplayImage(snapshot.image);
    if (image.isNull())
        return {};
    const QTransform canvasToPixels(
        image.width() / rect.width(), 0.0, 0.0, image.height() / rect.height(),
        -rect.x() * image.width() / rect.width(), -rect.y() * image.height() / rect.height());
    std::optional<ScreenshotRecognitionImageSnapshot> prepared;
    auto placement = snapshot.translationPlacement;
    if (!snapshot.displayedBackgroundOnly &&
        (snapshot.filteredImage.isNull() || !snapshot.filteredCanvasRect.isValid()) &&
        (snapshot.translationBackground ||
         std::ranges::any_of(snapshot.lines, &ScreenshotOcrLine::smartMergeTranslation))) {
        // Translation image copies can prepare their background before the live filter arrives.
        prepared = snapshot;
        ScreenshotOcrPresentation presentation;
        presentation.lines = snapshot.lines;
        presentation.colorCache = snapshot.colorCache;
        prepareScreenshotOcrTextColors(presentation, image, rect);
        if (stopped())
            return {};
        const auto background = snapshot.translationBackground.value_or(
            ScreenshotRecognitionImageSnapshot::TranslationBackground{});
        prepareScreenshotOcrFillColors(presentation, image, rect, background.solidFill);
        auto rendered = renderScreenshotOcrBackground(image, rect, presentation, background.tint);
        if (!rendered.applyContrast(presentation))
            return {};
        prepared->filteredImage = std::move(rendered.image);
        prepared->filteredCanvasRect = rendered.canvasRect;
        if (!placement)
            placement.emplace(snapshot.image, rect, presentation.lines);
        prepared->lines = std::move(presentation.lines);
    }
    if (placement) {
        if (!prepared)
            prepared = snapshot;
        if (!prepared->fitTranslation(*placement, cancelled))
            return {};
    }
    // Conversion may already own the destination. Detach only if it is still shared.
    if (!snowCanvasDetachImage(image))
        return {};
    QPainter painter(&image);
    if (!painter.isActive())
        return {};
    painter.setClipRect(image.rect());
    if (!paintScreenshotRecognitionOverlay(painter, prepared ? *prepared : snapshot, canvasToPixels,
                                           cancelled))
        return {};
    if (std::isfinite(snapshot.outputOpacity) && snapshot.outputOpacity < 1.0) {
        painter.setCompositionMode(QPainter::CompositionMode_DestinationIn);
        painter.fillRect(image.rect(),
                         QColor(0, 0, 0, qRound(std::max(0.0, snapshot.outputOpacity) * 255)));
    }
    painter.end();
    return stopped() ? QImage{} : image;
}
