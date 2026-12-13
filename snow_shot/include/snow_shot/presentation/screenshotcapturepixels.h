#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTCAPTUREPIXELS_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTCAPTUREPIXELS_H

#include <QImage>

#include <algorithm>

struct ScreenshotCapturePixel {
    int red;
    int green;
    int blue;
    int alpha;
};

[[nodiscard]] inline QPoint screenshotClampedCaptureImagePoint(const QImage& image,
                                                               const QPoint& imagePoint) {
    return {std::clamp(imagePoint.x(), 0, image.width() - 1),
            std::clamp(imagePoint.y(), 0, image.height() - 1)};
}

[[nodiscard]] inline bool screenshotCaptureCursorPatchFits(const QImage& image,
                                                           const QImage& cursorPatch,
                                                           const QRect& cursorPixelRect) {
    return !cursorPatch.isNull() && cursorPatch.size() == cursorPixelRect.size() &&
           image.rect().contains(cursorPixelRect);
}

[[nodiscard]] inline ScreenshotCapturePixel screenshotCapturePixelAt(const QImage& image,
                                                                     const QPoint& point) {
    if (image.format() == QImage::Format_RGBA8888) {
        const uchar* pixel = image.constScanLine(point.y()) + point.x() * 4;
        return {pixel[0], pixel[1], pixel[2], pixel[3]};
    }

    const QColor color = image.pixelColor(point).toRgb();
    return {color.red(), color.green(), color.blue(), color.alpha()};
}

[[nodiscard]] inline ScreenshotCapturePixel screenshotCapturePixelAt(const QImage& image,
                                                                     const QImage& cursorPatch,
                                                                     const QRect& cursorPixelRect,
                                                                     const QPoint& imagePoint) {
    if (!cursorPatch.isNull() && cursorPixelRect.contains(imagePoint)) {
        const auto patch =
            screenshotCapturePixelAt(cursorPatch, imagePoint - cursorPixelRect.topLeft());
        if (patch.alpha == 255)
            return patch;
        // Window overlays can have transparent holes and filtered edges after scaling.
        const auto base = screenshotCapturePixelAt(image, imagePoint);
        if (patch.alpha == 0)
            return base;
        const int foreground = patch.alpha * 255;
        const int background = base.alpha * (255 - patch.alpha);
        const int total = foreground + background;
        const auto blend = [=](int top, int bottom) {
            return (top * foreground + bottom * background + total / 2) / total;
        };
        return {blend(patch.red, base.red), blend(patch.green, base.green),
                blend(patch.blue, base.blue), (total + 127) / 255};
    }
    return screenshotCapturePixelAt(image, imagePoint);
}

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTCAPTUREPIXELS_H
