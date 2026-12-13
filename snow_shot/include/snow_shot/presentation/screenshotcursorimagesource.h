#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTCURSORIMAGESOURCE_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTCURSORIMAGESOURCE_H

#include "snow_shot/presentation/screenshotgeometry.h"
#include "snow_shot/presentation/screenshotcursorlayers.h"
#include "snow_shot/presentation/screenshotdisplaysession.h"
#include "snow_shot/presentation/screenshotimagesource.h"
#include "snow_shot/presentation/screenshottypes.h"
#include "snow_draw_qt/snow_canvas_export_types.h"

[[nodiscard]] inline ScreenshotCursorPatch
screenshotDisplayCursor(const CapturedDisplayModel& display) {
    return {display.cursorPatch, display.cursorPixelRect};
}

[[nodiscard]] inline QRectF screenshotCursorCanvasRect(const CapturedDisplayModel& display) {
    return screenshotDisplayCursor(display).canvasRect(
        display.image, ScreenshotGeometryMapper::displayImageSourceCanvasRect(display));
}

// Sample the clean image and its cursor in the same native pixel grid. Restored
// documents can occupy only part of the live display or have a different scale.
[[nodiscard]] inline QPoint screenshotCaptureImagePoint(const ScreenshotGeometryMapper& geometry,
                                                        const CapturedDisplayModel& display,
                                                        const QPoint& physicalPoint) {
    const auto bounds = ScreenshotGeometryMapper::displayImageSourceCanvasRect(display);
    if (bounds.isEmpty() || (display.image.size() == display.physicalRect.size() &&
                             bounds == ScreenshotGeometryMapper::displayCanvasRect(display)))
        return physicalPoint - display.physicalRect.topLeft();
    const auto offset =
        geometry.canvasPositionForPhysicalPoint(display, physicalPoint) - bounds.topLeft();
    return {qFloor(offset.x() * display.image.width() / bounds.width()),
            qFloor(offset.y() * display.image.height() / bounds.height())};
}

[[nodiscard]] inline QList<ScreenshotImageLayer>
screenshotDisplayImageLayers(const CapturedDisplayModel& display, bool cursorVisible,
                             const QRectF& selection = {}, const QSizeF& output = {}) {
    return screenshotImageLayers(
        display.image, ScreenshotGeometryMapper::displayImageSourceCanvasRect(display),
        screenshotDisplayCursor(display), cursorVisible, selection, output);
}

[[nodiscard]] inline ScreenshotImageSource
screenshotDisplayImageSource(const CapturedDisplayModel& display, bool cursorVisible) {
    if (cursorVisible && !screenshotCursorCanvasRect(display).isEmpty())
        return ScreenshotImageSource::fromLayers(screenshotDisplayImageLayers(display, true));
    return ScreenshotImageSource::fromImage(
        display.image, ScreenshotGeometryMapper::displayImageSourceCanvasRect(display));
}

[[nodiscard]] inline ScreenshotImageSource
screenshotDisplaySessionImageSource(const ScreenshotDisplaySession& displays) {
    QList<ScreenshotImageLayer> layers;
    displays.forEachImageSource([&](qsizetype, const CapturedDisplayModel& display) {
        layers.append(screenshotDisplayImageLayers(display, displays.cursorVisible));
    });
    return ScreenshotImageSource::fromLayers(std::move(layers));
}

// A magnifier inside the selection can sample another display outside the crop.
[[nodiscard]] inline QList<CanvasExportSource>
screenshotDisplayExportSources(const ScreenshotDisplaySession& displays, const QRectF& selection,
                               const QSize& output) {
    QList<CanvasExportSource> sources;
    sources.reserve(displays.size());
    displays.forEachImageSource([&](qsizetype, const CapturedDisplayModel& display) {
        for (const auto& layer :
             screenshotDisplayImageLayers(display, displays.cursorVisible, selection, output))
            sources.append({layer.image, layer.imageCanvasRect, layer.coverage()});
    });
    return sources;
}

#endif
