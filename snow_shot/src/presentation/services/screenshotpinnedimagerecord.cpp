// SPDX-License-Identifier: GPL-3.0-or-later
#include "../pinned/screenshotpinnedexportgeometry.h"
#include "../pinned/screenshotpinnedopacity.h"
#include "screenshotpinnedrenderbytes_p.h"
#include "snow_shot/presentation/screenshotpinnedrenderpreparation.h"
#include "snow_shot/presentation/screenshotpinnedrecognition.h"
#include "snow_shot/presentation/screenshotocrvisuals.h"
#include "snow_shot/presentation/screenshotocrlayout.h"
#include "snow_shot/presentation/screenshotrecognitionimage.h"
#include "snow_shot/presentation/screenshottextannotationgeometry.h"
#include "snow_draw_qt/snow_canvas_image.h"
#include "snow_draw_qt/snow_canvas_runtime.h"
#include <QCoreApplication>
#include <QTextDocument>
#include <limits>
#include <utility>

namespace snow_shot::presentation {
namespace {
QString loadError() {
    return QCoreApplication::translate("ScreenshotPinnedWindow", "The image could not be loaded");
}

struct PreparedPinnedImage final {
    ScreenshotPinnedViewportExportSource viewport;
    ScreenshotPinnedImageSnapshot snapshot;
    bool ready = false;
};

PreparedPinnedImage
preparePinnedImageRecord(storage::PinnedWindowRecord record,
                         const ScreenshotPinnedRenderPreparation& preparation,
                         const ScreenshotClipboardContentReader::CancellationCheck& cancelled,
                         const ScreenshotClipboardContentReader::AllocationCheck& allocate,
                         ScreenshotPinnedRenderMode mode) {
    PreparedPinnedImage prepared;
    auto& result = prepared.viewport;
    auto& snapshot = prepared.snapshot;
    snapshot.label = record.id;
    snapshot.originalFileName = record.originalFileName;
    snapshot.createdUtc = record.createdUtc;
    const auto stopped = [&] { return cancelled && cancelled(); };
    if (stopped())
        return prepared;
    std::shared_ptr<QTextDocument> formattedDocument;
    qreal formattedDpi = 1;
    if (record.sourceKind == storage::PinnedWindowSourceKind::ClipboardText) {
        ScreenshotClipboardOriginalContent original;
        original.html = record.originalHtml;
        original.text = record.originalText;
        original.textStyle = record.textStyle;
        original.textFormat = record.textFormat;
        const auto rendered = ScreenshotClipboardContentReader::renderOriginalText(
            original, record.firstCreationTextDpi,
            {.baseColor = preparation.text.baseColor,
             .allocate = allocate,
             .cancelled = cancelled,
             .colorSwatchStyle = preparation.text.colorSwatchStyle});
        if (!rendered)
            return prepared;
        record.image = rendered->image;
        formattedDocument = rendered->formattedDocument;
        formattedDpi = rendered->formattedTextDevicePixelRatio;
    } else if (record.animationSource)
        record.image = record.animationSource->firstFrame;
    if (record.image.isNull() || stopped())
        return prepared;
    auto options = preparation.exportOptions;
    if (mode == ScreenshotPinnedRenderMode::SourceResolution) {
        options.ignoreScale = true;
        options.ignoreOpacity = true;
    }
    const auto geometry = screenshot_pinned_export::geometry(
        record.image.size(), record.canvasSourceRect, record.contentCanvasRect,
        record.imageTransform, record.cropRect, options.ignoreTransform);
    const auto& orientation = geometry.orientation;
    const QSize oriented = geometry.pixels;
    const qint64 sourceBytes = record.image.sizeInBytes();
    const auto orientedBytes = screenshot_pinned_render::rasterBytes(oriented);
    const auto transformedBytes =
        screenshot_pinned_render::rasterBytes(oriented, std::max(32, record.image.depth()));
    qint64 transformBytes = sourceBytes;
    if (!orientedBytes || !transformedBytes ||
        !screenshot_pinned_render::addBytes(transformBytes, *orientedBytes) ||
        (!orientation.isIdentity() &&
         (!screenshot_pinned_render::addBytes(transformBytes, *transformedBytes) ||
          !screenshot_pinned_render::addBytes(transformBytes, *transformedBytes))) ||
        (allocate && !allocate(transformBytes)))
        return prepared;
    result.backgroundImage = ScreenshotResultCompositor::normalizeImage(
        snowCanvasTransformImage(record.image, orientation, Qt::SmoothTransformation));
    if (result.backgroundImage.isNull() || stopped())
        return prepared;
    result.backgroundCanvasRect = geometry.canvas;
    result.visibleCanvasRect = geometry.crop;
    double zoom = 100;
    if (!options.ignoreScale) {
        const auto crop = geometry.crop ? record.cropRect : std::nullopt;
        const QSizeF baseline = screenshotPinnedScaleReferenceSize(
            record.initialWindowSize, record.exactInitialWindowSize, record.quarterTurns, crop,
            record.image.size());
        const QSize encodedSize =
            record.thumbnailMode && record.preThumbnailPlacement.isValid()
                ? record.preThumbnailPlacement.windowSize
            : record.thumbnailMode && record.preThumbnailNativeGeometry.isValid()
                ? record.preThumbnailNativeGeometry.size()
            : record.placement.isValid() ? record.placement.windowSize
                                         : record.nativeGeometry.size();
        if (!baseline.isEmpty() && !encodedSize.isEmpty())
            zoom = screenshotPinnedRestoredScalePercent(
                baseline, encodedSize, record.scalePercent,
                crop || !record.exactInitialWindowSize.isEmpty());
    }
    using namespace screenshot_pinned_opacity;
    const int opacity = qBound(record.hideToTopMode ? kMinimumOpacityPercent : 1,
                               record.opacityPercent, kMaximumOpacityPercent);
    const auto appearance =
        screenshot_pinned_export::appearance(oriented, geometry.canvas, zoom, opacity, options);
    if (!appearance)
        return prepared;
    result.contentPixelSize = appearance->pixels;
    result.outputOpacity = appearance->opacity;
    if (!options.ignoreScale)
        result.upscalingMode = preparation.upscalingMode;
    bool needsDrawingDonor = false;
    if (!record.animationSource && !record.canvasSession.isEmpty()) {
        SnowCanvasRuntime validator;
        if (!validator.isValid() || !validator.restoreDocumentSession(record.canvasSession))
            return prepared;
        if (validator.hasDocumentContent()) {
            result.canvas = validator.captureRenderSnapshot();
            if (result.canvas.document.isEmpty())
                return prepared;
            result.documentToCanvas = geometry.displayedToCanvas;
            needsDrawingDonor =
                !result.documentToCanvas.isIdentity() && validator.usesImageSampling();
        }
    }
    const bool recognitionVisible =
        record.recognitionVisible && !record.thumbnailMode && !record.hideToTopMode &&
        record.sourceKind != storage::PinnedWindowSourceKind::ClipboardText &&
        !record.animationSource;
    auto recognition =
        decodeScreenshotPinnedRecognition(record.recognitionResults, preparation.font);
    ScreenshotTextAnnotationDocument textAnnotations;
    if (!record.textAnnotations.isEmpty() && textAnnotations.restore(record.textAnnotations)) {
        QVector<int> sourceLengths;
        if (textAnnotations.source() == ScreenshotTextAnnotationSource::Formatted &&
            formattedDocument) {
            sourceLengths.append(formattedDocument->characterCount() - 1);
        } else if (textAnnotations.source() == ScreenshotTextAnnotationSource::Ocr &&
                   recognition.text && recognition.text->presentation) {
            for (const auto& line : recognition.text->presentation->lines)
                sourceLengths.append(static_cast<int>(line.text.size()));
        }
        if (!textAnnotations.validForSource(sourceLengths))
            textAnnotations.clear();
        QTransform pixelsToCanvas;
        pixelsToCanvas.translate(result.backgroundCanvasRect.left(),
                                 result.backgroundCanvasRect.top());
        pixelsToCanvas.scale(result.backgroundCanvasRect.width() / result.backgroundImage.width(),
                             result.backgroundCanvasRect.height() /
                                 result.backgroundImage.height());
        const QTransform orientedPixels =
            QImage::trueMatrix(orientation, record.image.width(), record.image.height()) *
            pixelsToCanvas;
        if (textAnnotations.source() == ScreenshotTextAnnotationSource::Formatted &&
            formattedDocument &&
            textAnnotations.fingerprint() ==
                screenshotFormattedTextAnnotationFingerprint(*formattedDocument)) {
            result.textAnnotations = screenshotFormattedTextAnnotationSnapshot(
                textAnnotations, *formattedDocument,
                QTransform::fromScale(formattedDpi, formattedDpi) * orientedPixels);
        } else if (textAnnotations.source() == ScreenshotTextAnnotationSource::Ocr &&
                   recognition.text && recognition.text->presentation &&
                   textAnnotations.fingerprint() ==
                       screenshotOcrTextAnnotationFingerprint(*recognition.text->presentation) &&
                   !record.canvasSourceRect.isEmpty()) {
            QTransform sourceToPixels;
            sourceToPixels.scale(record.image.width() / record.canvasSourceRect.width(),
                                 record.image.height() / record.canvasSourceRect.height());
            sourceToPixels.translate(-record.canvasSourceRect.left(),
                                     -record.canvasSourceRect.top());
            result.textAnnotations = screenshotOcrTextAnnotationSnapshot(
                textAnnotations, *recognition.text->presentation, sourceToPixels * orientedPixels,
                preparation.font);
        }
    }
    // Overlay presence affects crop planning even before the filter pixels are prepared.
    if (recognitionVisible)
        result.recognitionOverlay.emplace();
    const auto plan = screenshotPinnedViewportRenderPlan(result);
    if (!plan)
        return prepared;
    if (record.borderAppearance) {
        ScreenshotClipboardAppearance frame;
        frame.rasterSize = plan->outputSize();
        frame.borderAppearance = screenshot_pinned_export::borderForViewport(
            record.borderAppearance, orientation, geometry.canvas, plan->renderCanvasRect,
            frame.rasterSize);
        result.clipboardAppearance = std::move(frame);
    }
    snapshot.outputSize = plan->outputSize();
    snapshot.renderingBytes = plan->workingBytes;
    qint64 renderingBytes = sourceBytes;
    if (!screenshot_pinned_render::addBytes(renderingBytes, *orientedBytes) ||
        !screenshot_pinned_render::addBytes(renderingBytes, plan->workingBytes))
        return prepared;
    // Filtering owns source-sized copies and bounded blur scratch independently of zoom/crop.
    if (recognitionVisible)
        for (int index = 0; index < 4; ++index)
            if (!screenshot_pinned_render::addBytes(renderingBytes, *orientedBytes))
                return prepared;
    if (needsDrawingDonor && (!screenshot_pinned_render::addBytes(renderingBytes, *orientedBytes) ||
                              !screenshot_pinned_render::addBytes(renderingBytes, *orientedBytes)))
        return prepared;
    if ((allocate && !allocate(std::max(transformBytes, renderingBytes))) || stopped())
        return prepared;
    if (needsDrawingDonor) {
        auto donor = snowCanvasTransformImage(result.backgroundImage, record.imageTransform,
                                              Qt::FastTransformation);
        if (donor.isNull() || stopped())
            return prepared;
        result.samplingSources.append(
            {std::move(donor), result.documentToCanvas.inverted().mapRect(geometry.canvas)});
    }
    if (recognitionVisible) {
        if (!recognition.text || !recognition.text->error.isEmpty() ||
            !recognition.text->presentation)
            return prepared;
        const bool translated = snow_shot::app::edition::textTranslation &&
                                record.textType == storage::PinnedTextType::TranslationResults;
        auto presentation =
            translated ? recognition.translatedText : recognition.text->presentation;
        if (!presentation || (translated && !ocrTranslationSourceIndices(
                                                *presentation, *recognition.text->presentation)))
            return prepared;
        prepareScreenshotOcrTextColors(*presentation, record.image, record.canvasSourceRect);
        prepareScreenshotOcrFillColors(*presentation, record.image, record.canvasSourceRect,
                                       preparation.backgroundFill);
        // Saved pins store the source quads. Reconstruct placement after the displayed
        // background has established the ink, keeping orientation out of the space analysis.
        std::optional<TranslationLayoutInput> placement;
        if (translated)
            placement.emplace(record.image, record.canvasSourceRect, presentation->lines);
        recognition = transformScreenshotPinnedRecognition(
            std::move(recognition), record.canvasSourceRect, record.image.size(), orientation,
            result.backgroundImage.size(), result.backgroundCanvasRect);
        presentation = translated ? recognition.translatedText : recognition.text->presentation;
        ScreenshotRecognitionImageSnapshot overlay;
        overlay.canvasRect = result.backgroundCanvasRect;
        overlay.font = preparation.font;
        overlay.textColor = preparation.textColor;
        auto rendered =
            renderScreenshotOcrBackground(result.backgroundImage, result.backgroundCanvasRect,
                                          *presentation, preparation.backgroundColor);
        if (!rendered.applyContrast(*presentation))
            return prepared;
        overlay.filteredImage = std::move(rendered.image);
        overlay.filteredCanvasRect = rendered.canvasRect;
        overlay.lines = std::move(presentation->lines);
        if (placement && !overlay.fitTranslation(*placement, cancelled))
            return prepared;
        result.recognitionOverlay = std::move(overlay);
    }
    prepared.ready = !stopped();
    return prepared;
}
} // namespace

ScreenshotPinnedImageSnapshot
readScreenshotPinnedImageSnapshot(storage::PinnedWindowRecord record,
                                  const ScreenshotPinnedRenderPreparation& preparation,
                                  ScreenshotClipboardContentReader::CancellationCheck cancelled,
                                  ScreenshotClipboardContentReader::AllocationCheck allocate) {
    auto prepared = preparePinnedImageRecord(std::move(record), preparation, cancelled, allocate,
                                             ScreenshotPinnedRenderMode::WindowAppearance);
    if (prepared.ready)
        prepared.snapshot.source =
            ScreenshotExportSource::fromPinnedViewport(std::move(prepared.viewport));
    else
        prepared.snapshot.error = loadError();
    return std::move(prepared.snapshot);
}

ScreenshotExportImageResult renderScreenshotPinnedImageRecord(
    storage::PinnedWindowRecord record, const ScreenshotPinnedRenderPreparation& preparation,
    ScreenshotClipboardContentReader::CancellationCheck cancelled,
    ScreenshotClipboardContentReader::AllocationCheck allocate, ScreenshotPinnedRenderMode mode) {
    auto prepared =
        preparePinnedImageRecord(std::move(record), preparation, cancelled, allocate, mode);
    if (!prepared.ready)
        return {{}, loadError()};
    auto image = renderScreenshotPinnedViewport(prepared.viewport, cancelled);
    return image.isNull()
               ? ScreenshotExportImageResult{{}, loadError()}
               : ScreenshotExportImageResult{
                     std::move(image), {}, std::move(prepared.viewport.clipboardAppearance)};
}

} // namespace snow_shot::presentation
