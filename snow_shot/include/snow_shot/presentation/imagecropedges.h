// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/imageeditingstrip.h"
#include <QImage>
#include <QTransform>
#include <functional>

namespace snow_shot::presentation {

// One retained edge. Clipping an existing edge changes its bounds, but never restarts its
// pattern. The local coordinates are distance along the original cut and distance into the image.
struct ImageCropEdge {
    QRect bounds;
    QTransform toLocal;
    ImageCropEffect effect;
    quint32 seed = 0;
    double spacing = 0;
    int minimum = 0;
    int amplitude = 0;
    bool reverse = false;

    double depth(double along) const;
    bool operator==(const ImageCropEdge&) const = default;
};

using ImageCropEdges = QList<ImageCropEdge>;

// New bands are in the source image, before closing the gap.
ImageCropEdges cropEdges(const ImageEditingStrip& strip, QSize size);
ImageCropEdges editCropEdges(const ImageCropEdges& existing, const ImageCropEdges& added,
                             const ImageEditingStrip& strip, QSize size);
ImageCropEdges transformCropEdges(const ImageCropEdges& edges, const QTransform& transform);
QImage::Format cropImageFormat(QImage::Format format);

// origin is the source pixel represented by target (0, 0), for both preview tiles and output.
bool paintCropEdge(QImage& target, QPoint origin, const ImageCropEdge& edge,
                   const ImageCropEdges& existing, const std::function<bool()>& cancelled = {});

} // namespace snow_shot::presentation
