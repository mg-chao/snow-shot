#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTSELECTIONPIN_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTSELECTIONPIN_H

#include "snow_shot/presentation/screenshotselectionexportworkflowports.h"
#include "snow_shot/image/screenshotselectionrasterplan.h"
#include "snow_shot/presentation/screenshotclipboardappearance.h"

class ScreenshotDisplaySession;

// Use the exact placement plan that produced the selection, including when the
// plan was computed on a document worker with its own layout cache.
[[nodiscard]] inline snow_shot::ImageFrame
screenshotSelectionBorderAppearance(const ScreenshotPinnedSelectionRequest& request) {
    if (request.rasterFrame)
        return *request.rasterFrame;
    return ScreenshotSelectionRasterPlan{request.selection.size(), 1.0, request.resultStyle,
                                         request.layoutPlan}
        .frame();
}

[[nodiscard]] inline bool
screenshotSelectionNeedsCheckerboard(const std::optional<snow_shot::ImageFrame>& appearance) {
    return appearance && (appearance->isEmpty() || !appearance->isRectangle());
}

[[nodiscard]] inline ScreenshotClipboardAppearance
screenshotSelectionClipboardAppearance(snow_shot::ImageFrame frame) {
    ScreenshotClipboardAppearance result;
    result.rasterSize = frame.sourceSize;
    result.borderAppearance = std::move(frame);
    result.checkerboardEnabled = screenshotSelectionNeedsCheckerboard(result.borderAppearance);
    return result;
}

[[nodiscard]] inline std::optional<ScreenshotClipboardAppearance>
screenshotRasterAppearance(const QSize& pixels, const std::optional<snow_shot::ImageFrame>& frame) {
    if (!frame)
        return {};
    auto result = screenshotSelectionClipboardAppearance(*frame);
    result.rasterSize = pixels;
    return result;
}

// Selection coordinates are independent of desktop placement. A document worker can
// prepare the same layout as a capture without access to a screen or a window.
[[nodiscard]] inline ScreenshotPinnedSelectionRequest
screenshotSelectionPinLayout(const QRect& selection, const ScreenshotResultStyle& style,
                             ScreenshotLayoutCompaction compaction = {}) {
    if (selection.isEmpty())
        return {};
    ScreenshotPinnedSelectionRequest request;
    request.resultStyle = ScreenshotResultCompositor::normalizedStyle(style);
    request.layoutCompaction = compaction.normalized();
    request.layoutPlan = ScreenshotResultCompositor::layoutCompactionForContent(
        selection.size(), request.resultStyle, request.layoutCompaction);
    if (request.layoutPlan && !request.layoutPlan->isValid())
        return {};
    const auto contentSize = request.layoutPlan ? request.layoutPlan->outputSize : selection.size();
    const auto layout =
        ScreenshotResultCompositor::layoutForContent(contentSize, request.resultStyle);
    if (!layout.isValid())
        return {};
    request.selection = selection;
    request.contentCanvasRect = QRectF(selection.topLeft(), contentSize);
    request.surfaceCanvasRect = request.contentCanvasRect.marginsAdded(layout.effectInsets);
    request.initialWindowSize = layout.outputRect.size();
    return request;
}

// Window geometry for one composited selection. Live Pin to Screen and history pins both
// use this request; the bitmap is mapped onto surfaceCanvasRect, whose size is the window.
[[nodiscard]] ScreenshotPinnedSelectionRequest
screenshotSelectionPinRequest(const ScreenshotDisplaySession& displays,
                              const ScreenshotGeometryMapper& geometry, const QRect& selection,
                              const ScreenshotResultStyle& style,
                              ScreenshotLayoutCompaction compaction = {});

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTSELECTIONPIN_H
