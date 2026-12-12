#pragma once

#include "snow_draw_engine_qt/snow_canvas_image_source_types.h"

#include <QList>
#include <QRegion>
#include <vector>

class SnowCanvasDisplayCache;

namespace snow_canvas_damage {

// Retain the geometry needed to invalidate removed layers without keeping their images alive.
struct BaseImageSamplingFootprint {
    QRectF canvasRect;
    QRectF coverage;
    QSize pixelSize;
};

using ImageFootprints = std::vector<BaseImageSamplingFootprint>;
ImageFootprints baseImageSamplingFootprints(const QList<SnowCanvasBaseImageSource>& sources);

// Accepts unfiltered changes in this display's coordinate system. Scene patches already
// include filter dependencies. Supply original image footprints only for base image edits.
QRegion backdropDamage(const SnowCanvasDisplayCache& cache, double devicePixelRatio,
                       const QRegion& damage, const ImageFootprints& originals = {});

} // namespace snow_canvas_damage
