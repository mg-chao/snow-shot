#pragma once

#include "snow_shot/presentation/screenshotselectionbackground.h"
#include "snow_draw_engine_qt/snow_canvas_runtime.h"

#include <utility>

// Draw annotations over an already composed capture. The selection mask belongs
// only to the capture; document pixels may occupy gaps inside the content bounds.
template <typename Draw>
inline QImage renderScreenshotSelectionAnnotations(QImage result,
                                                   const ScreenshotResultLayout& layout,
                                                   Draw draw) {
    if (result.isNull() || !layout.isValid() || result.size() != layout.outputRect.size())
        return {};
    QImage backdrop =
        layout.contentRect == result.rect() ? result : result.copy(layout.contentRect);
    if (backdrop.isNull())
        return {};
    const QImage annotated = draw(backdrop);
    backdrop = {};
    if (annotated.isNull())
        return {};
    QPainter painter(&result);
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    painter.drawImage(layout.contentRect.topLeft(), annotated);
    painter.end();
    return result;
}

inline QImage renderScreenshotSelectionAnnotations(
    SnowCanvasRuntime& runtime, const QRectF& selection, const QSize& pixelSize,
    const QList<CanvasExportSource>& sources, QImage result, const ScreenshotResultLayout& layout,
    const ScreenshotLayoutCompactionPlan* plan = nullptr) {
    return renderScreenshotSelectionAnnotations(
        std::move(result), layout, [&](const QImage& backdrop) {
            if (plan && plan->changed) {
                QList<CanvasExportTile> tiles;
                tiles.reserve(plan->tiles.size());
                for (const auto& tile : plan->tiles)
                    tiles.append({tile.source, tile.destination});
                return runtime.renderTilesToImage(selection, pixelSize, plan->outputSize, tiles,
                                                  sources, backdrop);
            }
            return runtime.renderToImage(selection, pixelSize, sources, backdrop);
        });
}

// Region masks describe captured pixels, not document annotations. Compose the
// capture first, then draw the document inside the overall content rectangle.
// The style is already scaled to output pixels and, if needed, compacted.
inline QImage
renderAnnotatedScreenshotSelection(SnowCanvasRuntime& runtime, const QRectF& selection,
                                   const QSize& pixelSize, const QList<CanvasExportSource>& sources,
                                   const ScreenshotResultStyle& outputStyle,
                                   const ScreenshotLayoutCompactionPlan* plan = nullptr) {
    auto captureStyle = outputStyle;
    captureStyle.backgroundOpacityPercent = 100;
    captureStyle.backgroundBlurPercent = 0;
    auto background =
        renderScreenshotSelectionBackground(sources, selection, pixelSize, captureStyle, plan);
    const auto layout = ScreenshotResultCompositor::layoutForContent(
        plan ? plan->outputSize : pixelSize, outputStyle);
    if (background.isNull() || !layout.isValid())
        return {};
    const auto capture = background.copy(layout.contentRect);
    if (outputStyle.backgroundOpacityPercent > 0 && outputStyle.backgroundBlurPercent > 0) {
        background = {};
        background =
            renderScreenshotSelectionBackground(sources, selection, pixelSize, outputStyle, plan);
        if (background.isNull())
            return {};
    }
    QImage result = ScreenshotResultCompositor::compose(capture, outputStyle, 1.0, 1.0, background);
    return renderScreenshotSelectionAnnotations(runtime, selection, pixelSize, sources,
                                                std::move(result), layout, plan);
}
