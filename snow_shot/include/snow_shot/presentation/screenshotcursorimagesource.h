#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTCURSORIMAGESOURCE_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTCURSORIMAGESOURCE_H

#include "snow_shot/presentation/screenshotgeometry.h"
#include "snow_shot/presentation/screenshotcursorpatch.h"
#include "snow_shot/presentation/screenshotdisplaysession.h"
#include "snow_shot/presentation/screenshotimagesource.h"
#include "snow_shot/presentation/screenshottypes.h"

[[nodiscard]] inline QRectF screenshotCursorCanvasRect(const CapturedDisplayModel& display) {
    return ScreenshotCursorPatch{display.cursorPatch, display.cursorPixelRect}.canvasRect(
        display.image, ScreenshotGeometryMapper::displayImageSourceCanvasRect(display));
}

[[nodiscard]] inline QList<ScreenshotImageLayer>
screenshotDisplayImageLayers(const CapturedDisplayModel& display, bool cursorVisible) {
    const QRectF rect = ScreenshotGeometryMapper::displayImageSourceCanvasRect(display);
    QList<ScreenshotImageLayer> layers;
    if (!display.image.isNull())
        layers.push_back({display.image, rect, rect});
    if (cursorVisible) {
        const QRectF cursor = screenshotCursorCanvasRect(display);
        if (!cursor.isEmpty())
            layers.push_back({display.cursorPatch, cursor, cursor, false});
    }
    return layers;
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

#endif
