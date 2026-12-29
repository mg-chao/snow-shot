// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/imageeditingstrip.h"
#include <QImage>
#include <QTransform>
#include <functional>
#include <memory>
#include <optional>

namespace snow_shot {
struct ImageContentGeometry;
}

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

class ImageCropCoverage;
struct ImageCropSourcePiece;

// Each raster state points to one immutable step and shares its predecessors.
// Undo, branching and in-flight workers therefore use the same history as the raster.
// Only the intersections with a requested tile are materialized.
class ImageCropHistory {
  public:
    ImageCropHistory() = default;
    // An unrestricted raster has a valid, empty history. Failure to admit a
    // restricted raster must never silently remove its outline.
    [[nodiscard]] static std::optional<ImageCropHistory>
    prepare(ImageContentGeometry geometry, const std::function<bool()>& cancelled = {});
    void append(const ImageStripPlan& plan);
    void append(const QTransform& orientation);
    qsizetype size() const;
    ImageCropEdges crossings(QRect region, ImageStripAxis axis) const;
    bool hasOutline() const {
        return bool(m_outline);
    }
    qint64 coverageBytes(const ImageCropEdge& edge) const;
    bool operator==(const ImageCropHistory&) const = default;
    bool hasOnlyTransparentGaps() const;

  private:
    struct Step;
    std::optional<QRect> directClip(const ImageCropEdge& edge, QRect region) const;
    ImageCropEdges project(QRect region, ImageStripAxis axis,
                           QList<ImageCropSourcePiece>* source) const;
    std::shared_ptr<const Step> m_latest;
    std::shared_ptr<const ImageCropCoverage> m_outline;
    friend class ImageCropRenderer;
};

// Reuse one renderer for the duration of a drag. Output uses the same rasterizer
// without retaining any coverage between bands.
class ImageCropRenderer {
  public:
    enum class Purpose { Output, Preview };
    explicit ImageCropRenderer(ImageCropHistory history = {}, Purpose purpose = Purpose::Output);
    ~ImageCropRenderer();
    ImageCropRenderer(ImageCropRenderer&&) noexcept;
    ImageCropRenderer& operator=(ImageCropRenderer&&) noexcept;
    const ImageCropHistory& history() const {
        return m_history;
    }
    // Origin is the source pixel represented by target (0, 0).
    bool paintEdge(QImage& target, QPoint origin, const ImageCropEdge& edge,
                   const std::function<bool()>& cancelled = {});

  private:
    struct PreviewCache;
    struct Band;
    bool prepareCoverage(Band& band, const ImageCropEdge& edge);
    bool paintBand(QImage& target, QPoint origin, const ImageCropEdge& edge, const Band& band,
                   const QImage& fill, const std::function<bool()>& cancelled) const;
    ImageCropHistory m_history;
    std::unique_ptr<PreviewCache> m_preview;
};

} // namespace snow_shot::presentation
