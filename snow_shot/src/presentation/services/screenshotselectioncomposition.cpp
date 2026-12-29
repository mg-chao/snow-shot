#include "snow_shot/presentation/screenshotselectioncomposition.h"
#include "snow_shot/presentation/screenshotselectionshadowrenderer.h"
#include "screenshotclipboardperfinstrumentation.h"
#include "../pinned/screenshotpintoperfinstrumentation.h"

#include <QColorSpace>

ScreenshotSelectionRasterPlan
screenshotSelectionExportPlan(const ScreenshotResultStyle& style,
                              const ScreenshotSelectionRenderSpec& spec,
                              ScreenshotLayoutCompaction compaction) {
    return ScreenshotSelectionRasterPlan::make(spec.pixelSize, spec.scale, style, compaction);
}

void resetScreenshotSelectionRenderCaches(const ScreenshotResultStyle& style) {
    ScreenshotSelectionShadowRenderer::resetCacheForCurrentThread();
    resetScreenshotLayoutCompactionCache();
    if (style.region)
        style.region->clearDerivedCache();
}

QImage renderScreenshotSelection(SnowCanvasRuntime* runtime, const QRect& selection,
                                 const ScreenshotSelectionRasterPlan& raster,
                                 const QList<CanvasExportSource>& sources) {
    const auto& pixelSize = raster.pixelSize;
    const auto& outputStyle = raster.outputStyle;
    const auto* plan = raster.layout.get();
    if (selection.width() < 1 || selection.height() < 1) {
        qWarning(
            "Screenshot selection export failed: stage=selection_validation width=%d height=%d",
            selection.width(), selection.height());
        return {};
    }

    if (runtime && outputStyle.region && runtime->hasDocumentContent())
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
