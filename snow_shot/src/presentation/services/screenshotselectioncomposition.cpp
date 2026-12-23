#include "snow_shot/presentation/screenshotselectioncomposition.h"
#include "snow_shot/presentation/screenshotselectionshadowrenderer.h"
#include "screenshotclipboardperfinstrumentation.h"
#include "../pinned/screenshotpintoperfinstrumentation.h"

#include <QColorSpace>

std::shared_ptr<const ScreenshotLayoutCompactionPlan>
screenshotSelectionExportPlan(const ScreenshotResultStyle& style,
                              const ScreenshotSelectionRenderSpec& spec,
                              ScreenshotLayoutCompaction compaction) {
    return ScreenshotResultCompositor::layoutCompactionForContent(spec.pixelSize, style, compaction,
                                                                  spec.scale);
}

bool validScreenshotSelectionExportSize(
    const ScreenshotResultStyle& style, const ScreenshotSelectionRenderSpec& spec,
    const std::shared_ptr<const ScreenshotLayoutCompactionPlan>& plan) {
    if (!spec.isValid() || (plan && !plan->isValid()))
        return false;
    const auto size = plan ? plan->outputSize : spec.pixelSize;
    const auto layout = ScreenshotResultCompositor::layoutForContent(
        size, ScreenshotResultCompositor::scaledStyle(style, spec.scale));
    return layout.isValid() && qint64(layout.outputRect.width()) * layout.outputRect.height() <=
                                   screenshot_selection_background::kMaximumRasterPixels;
}

void resetScreenshotSelectionRenderCaches(const ScreenshotResultStyle& style) {
    ScreenshotSelectionShadowRenderer::resetCacheForCurrentThread();
    resetScreenshotLayoutCompactionCache();
    if (style.region)
        style.region->clearDerivedCache();
}

QImage renderScreenshotSelection(SnowCanvasRuntime* runtime, const QRect& selection,
                                 const QSize& pixelSize, qreal scale,
                                 const ScreenshotResultStyle& style,
                                 const QList<CanvasExportSource>& sources,
                                 const ScreenshotLayoutCompactionPlan* plan) {
    if (selection.width() < 1 || selection.height() < 1) {
        qWarning(
            "Screenshot selection export failed: stage=selection_validation width=%d height=%d",
            selection.width(), selection.height());
        return {};
    }

    auto outputStyle = ScreenshotResultCompositor::scaledStyle(style, scale);
    if (plan && plan->changed)
        outputStyle = compactedScreenshotResultStyle(outputStyle, *plan);

    if (runtime && style.region && runtime->hasDocumentContent())
        return renderAnnotatedScreenshotSelection(*runtime, selection, pixelSize, sources,
                                                  outputStyle, plan);
    QImage content;
    {
        SNOW_SHOT_CLIPBOARD_PERF_SCOPE("export.render_canvas");
        SNOW_SHOT_PIN_PERF_SCOPE("export.render_canvas");
        if (!runtime) {
            // Moving tiles changes annotation coordinates, so the caller must
            // flatten the document when compaction actually moves content.
            if (plan && plan->changed)
                return {};
            content = SnowCanvasRuntime::renderImageSourcesToImage(selection, pixelSize, sources);
        } else if (plan && plan->changed) {
            QList<CanvasExportTile> tiles;
            tiles.reserve(plan->tiles.size());
            for (const auto& tile : plan->tiles)
                tiles.append({tile.source, tile.destination});
            content =
                runtime->renderTilesToImage(selection, pixelSize, plan->outputSize, tiles, sources);
        } else {
            content = runtime->renderToImage(QRectF(selection), pixelSize, sources);
        }
    }
    if (content.isNull()) {
        qWarning("Screenshot selection export failed: stage=render_canvas width=%d height=%d "
                 "sources=%lld",
                 selection.width(), selection.height(), static_cast<long long>(sources.size()));
        SNOW_SHOT_CLIPBOARD_PERF_COUNTER("export.failure.render_canvas", 1);
        return {};
    }
    // The canvas paints canonical sRGB capture sources and annotation colors.
    // Its generic renderer allocates a new raster without color metadata.
    content.setColorSpace(QColorSpace::SRgb);
    SNOW_SHOT_CLIPBOARD_PERF_COUNTER("export.rendered_bytes", content.sizeInBytes());
    SNOW_SHOT_CLIPBOARD_PERF_SCOPE("export.compose_result");
    SNOW_SHOT_PIN_PERF_SCOPE("export.compose_result");
    QImage result = composeScreenshotSelectionWithBackground(content, sources, selection, pixelSize,
                                                             outputStyle, plan);
    if (result.isNull()) {
        qWarning("Screenshot selection export failed: stage=compose_result width=%d height=%d",
                 content.width(), content.height());
    }
    return result;
}
