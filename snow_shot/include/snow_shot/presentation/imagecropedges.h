// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/imageeditingstrip.h"
#include <QImage>
#include <QTransform>
#include <functional>
#include <memory>

namespace snow_shot::presentation {

// Local coordinates are distance along the original cut and distance into the image.
// Clipping the band must never restart the pattern.
struct ImageCropEdge {
    QRect bounds;
    QTransform toLocal;
    ImageCropEffect effect;
    quint32 seed = 0;
    double spacing = 0;
    int minimum = 0;
    int amplitude = 0;
    bool reverse = false;

    bool rows() const {
        return toLocal.m11() != 0;
    }
    double depth(double along) const;
    bool operator==(const ImageCropEdge&) const = default;
};

using ImageCropEdges = QList<ImageCropEdge>;

// Geometry is always defined in the forward direction, including during undo.
// Bands are in source coordinates so that preview and commit sample the same contours.
struct ImageStripPlan {
    ImageEditingStrip strip;
    QSize sourceSize;
    QSize resultSize;
    QImage::Format sourceFormat = QImage::Format_Invalid;
    QImage::Format resultFormat = QImage::Format_Invalid;
    // The inserted pixels on expansion, or the original pixels needed to undo a cut.
    QRect insertBounds;
    ImageCropEdges edges;

    static ImageStripPlan make(const ImageEditingStrip& strip, const QImage& source);
    QPoint suffixOffset() const;
    bool needsConversion() const;
};

// Each raster state points to one immutable step and shares its predecessors.
// Undo, branching and in-flight workers therefore use the same history as the raster.
// Only the intersections with a requested tile are materialized.
class ImageCropHistory {
  public:
    void append(const ImageStripPlan& plan);
    void append(const QTransform& orientation);
    qsizetype size() const;
    ImageCropEdges crossings(QRect region, ImageStripAxis axis) const;
    bool hasOnlyTransparentGaps() const;

  private:
    struct Step;
    std::shared_ptr<const Step> m_latest;
};

// origin is the source pixel represented by target (0, 0), for both preview tiles and output.
bool paintCropEdge(QImage& target, QPoint origin, const ImageCropEdge& edge,
                   const ImageCropHistory& history, const std::function<bool()>& cancelled = {});

} // namespace snow_shot::presentation
