#include "snow_draw_engine_qt/snow_canvas_image.h"
#include "snow_shot/presentation/screenshotcursorimagesource.h"
#include "snow_shot/presentation/screenshotsourceimagecomposer.h"

#include "snow_shot/presentation/screenshotdisplaysession.h"
#include "snow_shot/presentation/screenshotgeometry.h"

#include <QPainter>
#include <QColorSpace>

ScreenshotSourceImageSnapshot
snapshotScreenshotSourceSelection(const ScreenshotDisplaySession& displaySession,
                                  const QRect& selection) {
    ScreenshotSourceImageSnapshot snapshot;
    snapshot.spec = screenshotSelectionRenderSpec(displaySession, selection);
    if (snapshot.spec.isValid()) {
        displaySession.forEachImageSource([&](qsizetype, const CapturedDisplayModel& display) {
            const auto canvasRect = ScreenshotGeometryMapper::displayImageSourceCanvasRect(display);
            if (!display.image.isNull() && canvasRect.intersects(QRectF(selection)))
                snapshot.layers.append(
                    screenshotDisplayImageLayers(display, displaySession.cursorVisible));
        });
    }
    return snapshot;
}

QImage ScreenshotSourceImageSnapshot::render() const {
    if (!spec.isValid())
        return {};
    QImage image = snowCanvasAllocateImage(spec.pixelSize, QImage::Format_RGBA8888);
    if (image.isNull())
        return {};
    image.setColorSpace(QColorSpace::SRgb);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    painter.scale(spec.scale, spec.scale);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);

    const QPointF offset = -QPointF(spec.canvasRect.topLeft());
    for (const auto& layer : layers)
        painter.drawImage(layer.destinationCanvasRect.translated(offset), layer.image);
    return image;
}

QImage composeScreenshotSourceSelection(const ScreenshotDisplaySession& displaySession,
                                        const QRect& selection) {
    return snapshotScreenshotSourceSelection(displaySession, selection).render();
}
