#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTSELECTIONPIN_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTSELECTIONPIN_H

#include "snow_shot/presentation/screenshotselectionexportworkflowports.h"
#include "snow_shot/storage/pinnedwindowtypes.h"
#include "snow_shot/presentation/screenshotclipboardappearance.h"

class ScreenshotDisplaySession;

// The image already contains its effects. Retain their outline independently.
[[nodiscard]] inline snow_shot::storage::PinnedBorderAppearance
screenshotSelectionBorderAppearance(const QSize& contentSize, const ScreenshotResultStyle& style,
                                    ScreenshotLayoutCompaction compaction = {}) {
    const auto normalized = ScreenshotResultCompositor::normalizedStyle(style);
    if (compaction.enabled && style.region) {
        const auto plan = ScreenshotResultCompositor::layoutCompactionForContent(
            contentSize, normalized, compaction);
        if (!plan->isValid())
            return {};
        if (plan->changed)
            return screenshotSelectionBorderAppearance(
                plan->outputSize, compactedScreenshotResultStyle(style, *plan));
    }
    const auto layout = ScreenshotResultCompositor::layoutForContent(contentSize, normalized);
    return {layout.outputRect.size(),
            QRectF(layout.contentRect),
            static_cast<qreal>(normalized.cornerRadius),
            normalized.borderType == ScreenshotSelectionBorderType::Shadow &&
                normalized.shadowWidth > 0,
            normalized.region,
            normalized.borderType == ScreenshotSelectionBorderType::Border &&
                normalized.borderWidth > 0};
}

// Use the exact placement plan that produced the selection, including when the
// plan was computed on a document worker with its own layout cache.
[[nodiscard]] inline snow_shot::storage::PinnedBorderAppearance
screenshotSelectionBorderAppearance(const ScreenshotPinnedSelectionRequest& request) {
    if (request.layoutChanged())
        return screenshotSelectionBorderAppearance(
            request.layoutPlan->outputSize,
            compactedScreenshotResultStyle(request.resultStyle, *request.layoutPlan));
    return screenshotSelectionBorderAppearance(request.selection.size(), request.resultStyle);
}

[[nodiscard]] inline bool screenshotSelectionNeedsCheckerboard(
    const std::optional<snow_shot::storage::PinnedBorderAppearance>& appearance) {
    return appearance && appearance->region &&
           (appearance->region->custom() || appearance->region->rectCount() != 1 ||
            appearance->region->boundingRect() !=
                QRect(QPoint(), appearance->contentRect.size().toSize()));
}

// Snapshot the presentation of an already composited selection. Raster size is
// finalized by the export worker, independently of the platform window units.
[[nodiscard]] inline ScreenshotClipboardAppearance
screenshotSelectionClipboardAppearance(const QSize& contentSize, const ScreenshotResultStyle& style,
                                       ScreenshotLayoutCompaction compaction = {}) {
    ScreenshotClipboardAppearance result;
    result.borderAppearance = screenshotSelectionBorderAppearance(contentSize, style, compaction);
    result.rasterSize = result.borderAppearance->sourceSize;
    result.checkerboardEnabled = screenshotSelectionNeedsCheckerboard(result.borderAppearance);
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
