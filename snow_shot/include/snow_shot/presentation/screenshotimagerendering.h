#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTIMAGERENDERING_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTIMAGERENDERING_H

#include <QSizeF>

class QPainter;
class QImage;
class QRectF;
class QRegion;

[[nodiscard]] bool pinnedImageUsesLinearFiltering(const QSize& sourcePixels,
                                                  const QSizeF& targetPixels,
                                                  Qt::TransformationMode upscalingMode);

// Draw only exposed source slices, rebasing large image coordinates when required
// by the raster paint engine. Source pixels remain shared wherever possible.
// False means a source tile could not be prepared. Callers that cache the result
// must discard the partially painted frame in that case.
bool paintExposedScreenshotImage(QPainter& painter, const QRectF& targetRect, const QImage& image,
                                 const QRectF& sourceRect, const QRegion& exposedRegion);

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTIMAGERENDERING_H
