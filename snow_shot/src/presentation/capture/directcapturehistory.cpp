#include "snow_shot/presentation/directcapturehistory.h"
#include "snow_shot/presentation/screenshotselectionpersistence.h"

#include "snow_draw_qt/snow_canvas_runtime.h"

namespace snow_shot::presentation {
namespace {
storage::CaptureHistoryDraft draftWithoutPayload(const DirectCaptureHistory& history) {
    const auto& request = history.request;
    const auto& frame = history.frame;
    storage::CaptureHistoryDraft draft;
    if (!frame.isValid() || request.historyMode == storage::CaptureHistoryMode::Disabled)
        return draft;
    draft.id = history.id;
    draft.createdUtc = request.requestedAt.toUTC();
    draft.selection.shadowColor = QColor(Qt::black);
    const QRect targetBounds = frame.sourceBounds();
    if (request.historyMode == storage::CaptureHistoryMode::ResultsOnly) {
        draft.contentKind = storage::CaptureHistoryContentKind::ResultOnly;
        draft.canvasBounds = QRect(QPoint(), targetBounds.size());
        draft.desktopGeometry = storage::CaptureHistoryDesktopGeometry{
            targetBounds.topLeft(), !frame.logicalBounds.isEmpty()};
    } else {
        if (frame.displays.isEmpty())
            return {};
        draft.cursorVisible = request.cursorVisible;
        const QRect desktop = frame.desktopBounds();
        draft.canvasBounds = QRect(QPoint(), desktop.size());
        draft.desktopGeometry = storage::CaptureHistoryDesktopGeometry{
            desktop.topLeft(), frame.displays.front().usesPoints()};
    }
    const QPoint offset = -draft.desktopGeometry->canvasOrigin;
    if (request.previousSelection) {
        auto params = *request.previousSelection;
        params.translate(offset);
        draft.selection = persistedSelection(params);
        draft.resultLayout = {frame.selectionRenderScale, params.layoutCompaction.normalized()};
    } else {
        draft.selection.rectangle = targetBounds.translated(offset);
    }
    switch (request.target) {
    case DirectCaptureTarget::PreviousSelection:
        draft.source = storage::CaptureHistorySource::RepeatLastCapture;
        break;
    case DirectCaptureTarget::FocusedWindow:
        draft.source = storage::CaptureHistorySource::FocusedWindow;
        break;
    case DirectCaptureTarget::CurrentMonitor:
        draft.source = storage::CaptureHistorySource::CurrentMonitor;
        break;
    }
    draft.scrolling = false;
    return draft;
}
} // namespace

std::optional<storage::CaptureHistoryRecord>
directCaptureHistoryMetadata(const DirectCaptureHistory& history) {
    const auto draft = draftWithoutPayload(history);
    if (draft.id.isEmpty())
        return std::nullopt;
    return storage::captureHistoryMetadata(draft);
}

storage::CaptureHistoryDraft
directCaptureHistoryDraft(const DirectCaptureHistory& history,
                          std::optional<storage::PreparedPngImage> png) {
    auto draft = draftWithoutPayload(history);
    if (draft.id.isEmpty())
        return {};
    const auto& request = history.request;
    const auto& frame = history.frame;
    if (request.fullHistory()) {
        // Direct capture owns a complete snapshot without consulting the live editor.
        SnowCanvasRuntime emptyDocument;
        draft.canvasHistory = emptyDocument.serializeDocumentHistory();
        for (const auto& display : frame.displays) {
            if (display.image.isNull() || display.physicalBounds.size() != display.image.size())
                return {};
            const bool points = display.usesPoints();
            const QRect bounds =
                display.desktopBounds().translated(-draft.desktopGeometry->canvasOrigin);
            draft.displays.push_back({display.stableId, display.name, display.image,
                                      bounds.topLeft(),
                                      points ? std::optional<QRect>(bounds) : std::nullopt, points,
                                      points ? display.backingScale : 0.0, display.nativeDisplayId,
                                      display.cursor.image, display.cursor.pixelRect});
            draft.cursorAvailable |= display.cursor.fits(display.image);
        }
    }
    // A prepared PNG already includes the cursor and any output scaling. Never pair
    // it with the clean monitor pixels or allocate a second full-size output for history.
    if (!png || !png->isValid()) {
        draft.resultImage =
            request.cursorVisible ? frame.cursor.composited(frame.image) : frame.image;
    } else if (png->pixelSize() == frame.image.size() &&
               !(request.cursorVisible && frame.cursor.fits(frame.image))) {
        draft.resultImage = frame.image;
    }
    draft.preparedResultImage = std::move(png);
    draft.pngCompressionLevel =
        ScreenshotImageFileService::encodeOptions(
            ScreenshotImageFileFormat::Png,
            ScreenshotImageEncodingOptions{100, request.copy.encoding.compressionLevel})
            .compression_level;
    draft.displayPngCompressionLevel =
        ScreenshotImageFileService::encodeOptions(
            ScreenshotImageFileFormat::Png,
            ScreenshotImageEncodingOptions{100, request.historyDisplayCompressionLevel})
            .compression_level;
    return draft;
}
} // namespace snow_shot::presentation
