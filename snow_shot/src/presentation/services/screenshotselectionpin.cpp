#include "snow_shot/presentation/screenshotselectionpin.h"

#include "snow_shot/presentation/screenshotdisplaysession.h"
#include "snow_shot/presentation/screenshotresultcompositor.h"

ScreenshotPinnedSelectionRequest
screenshotSelectionPinRequest(const ScreenshotDisplaySession& displaySession,
                              const ScreenshotGeometryMapper& geometry, const QRect& selection,
                              const ScreenshotResultStyle& style,
                              ScreenshotLayoutCompaction compaction) {
    auto request = screenshotSelectionPinLayout(selection, style, compaction);
    if (request.initialWindowSize.isEmpty())
        return {};
    const auto inset = request.contentCanvasRect.topLeft() - request.surfaceCanvasRect.topLeft();
    const auto placement = geometry.pinnedImagePlacement(
        displaySession, selection, request.initialWindowSize, inset.toPoint());
    if (!placement.valid)
        return {};
    request.geometry = placement.geometry;
    request.geometry.canvasSourceRect = request.surfaceCanvasRect;
    request.screen = placement.screen;
    return request;
}
