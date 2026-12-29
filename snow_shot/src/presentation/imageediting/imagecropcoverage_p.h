// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/imagecropedges.h"
#include <QPainterPath>
#include <variant>

namespace snow_shot::presentation {

class ImageStitchingImportReservation;

#ifdef SNOW_SHOT_CROP_BENCHMARK
struct CropMaskCounters {
    qint64 hits = 0;
    qint64 builds = 0;
};
inline thread_local CropMaskCounters cropMaskCounters;
#endif

struct ImageCropSourcePiece {
    QRect bounds;
    QTransform toCurrent;
};

// Immutable source-space coverage shared by undo states, workers and previews.
class ImageCropCoverage {
  public:
    using Tile = std::variant<QRect, QImage>;
    // An empty rectangle excludes the piece. Nullopt requires rasterization.
    std::optional<QRect> rectangularClip(QRect piece) const;
    Tile coverage(const ImageCropEdge& edge, QRect area,
                  const QList<ImageCropSourcePiece>& pieces) const;

  private:
    friend class ImageCropHistory;
    bool prepare(ImageContentGeometry geometry, const std::function<bool()>& cancelled);
    qint64 storageBytes(qsizetype contourCount, qsizetype boundaryCount) const;

    // Workers and undo states can outlive both the document and its source frame.
    std::shared_ptr<ImageStitchingImportReservation> storage;
    QPainterPath path;
    QRectF bounds;
    QSizeF radii;
    // A contour is one complete subpath. Keeping element indices avoids
    // duplicating the path or allocating a QPainterPath for every hole.
    struct Contour {
        QRectF bounds;
        int first;
        int end;
    };
    QList<Contour> contours;
    QList<QRectF> boundaries;

    QPainterPath pathForPiece(const QRect& piece) const;
};

} // namespace snow_shot::presentation
