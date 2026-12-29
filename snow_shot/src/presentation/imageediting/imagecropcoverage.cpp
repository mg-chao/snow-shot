// SPDX-License-Identifier: GPL-3.0-or-later
#include "imagecropcoverage_p.h"
#include "snow_shot/image/imagecontentgeometry.h"
#include "snow_shot/presentation/collagedocument.h"
#include <QPainter>
#include <QRegion>
#include <new>
#include <utility>

namespace snow_shot::presentation {
std::optional<ImageCropHistory>
ImageCropHistory::prepare(ImageContentGeometry geometry,
                          const std::function<bool()>& cancelled) try {
    ImageCropHistory history;
    if (geometry.outline) {
        auto coverage = std::make_shared<ImageCropCoverage>();
        if (!coverage->prepare(std::move(geometry), cancelled))
            return std::nullopt;
        history.m_outline = std::move(coverage);
    }
    return history;
} catch (const std::bad_alloc&) {
    return std::nullopt;
}

qint64 ImageCropCoverage::storageBytes(qsizetype contourCount, qsizetype boundaryCount) const {
    return qint64(sizeof(*this)) + qint64(path.capacity()) * qint64(sizeof(QPainterPath::Element)) +
           contourCount * qint64(sizeof(Contour)) + boundaryCount * qint64(sizeof(QRectF));
}

bool ImageCropCoverage::prepare(ImageContentGeometry geometry,
                                const std::function<bool()>& cancelled) {
    path = std::move(*geometry.outline);
    radii = geometry.rasterCornerRadii;
    storage = reserveImageStitchingImport(storageBytes(0, 0));
    if (!storage || (cancelled && cancelled()))
        return false;
    if (!geometry.toRaster.isIdentity()) {
        path = geometry.toRaster.map(path);
        if (!storage->resize(storageBytes(0, 0)))
            return false;
    }
    bounds = path.boundingRect();
    if (path.isEmpty() || radii.isValid())
        return true;

    // Count segments before allocating either index. A move accounts for its
    // contour's closing line, and a cubic uses three elements but one boundary.
    qsizetype contourCount = 0;
    qsizetype boundaryCount = 0;
    for (int i = 0; i < path.elementCount(); ++i) {
        const auto element = path.elementAt(i);
        if (element.isMoveTo())
            ++contourCount;
        else if (element.isCurveTo())
            i += 2;
        ++boundaryCount;
    }
    if ((cancelled && cancelled()) || !storage->resize(storageBytes(contourCount, boundaryCount)))
        return false;
    contours.reserve(contourCount);
    boundaries.reserve(boundaryCount);
    if (!storage->resize(storageBytes(contours.capacity(), boundaries.capacity())))
        return false;
    // A Bezier stays inside the bounds of its control points. Include a
    // pixel of antialiasing margin and the implicit closing lines of fills.
    const auto around = [](QPointF point) { return QRectF(point.x() - 1, point.y() - 1, 2, 2); };
    auto start = QPointF(path.elementAt(0));
    auto last = start;
    auto contour = around(start);
    int first = 0;
    const auto line = [&](QPointF a, QPointF b) {
        // The outer bounds already clip these segments exactly. Including
        // them in the index would force a mask across an entire long edge.
        if ((a.x() == b.x() && (a.x() == bounds.left() || a.x() == bounds.right())) ||
            (a.y() == b.y() && (a.y() == bounds.top() || a.y() == bounds.bottom())))
            return;
        boundaries.append(around(a) | around(b));
    };
    const auto finish = [&](int end) {
        line(last, start);
        contours.append({contour, first, end});
    };
    for (int i = 1; i < path.elementCount(); ++i) {
        const auto element = path.elementAt(i);
        if (element.isMoveTo()) {
            finish(i);
            start = last = element;
            first = i;
            contour = around(start);
        } else if (element.isCurveTo()) {
            const auto control = around(element) | around(path.elementAt(i + 1));
            i += 2;
            const auto end = QPointF(path.elementAt(i));
            const auto segment = around(last) | control | around(end);
            boundaries.append(segment);
            contour |= segment;
            last = end;
        } else {
            line(last, element);
            contour |= around(element);
            last = element;
        }
    }
    finish(path.elementCount());
    return !cancelled || !cancelled();
}

// Skip whole contours whose control bounds miss the source piece. Keep
// enclosing contours, winding and implicit closing lines intact. A painter
// clip alone still makes Qt process every hole for every projected piece.
QPainterPath ImageCropCoverage::pathForPiece(const QRect& piece) const {
    if (contours.size() <= 1)
        return path;
    QPainterPath result;
    result.setFillRule(path.fillRule());
    for (const auto& contour : contours) {
        if (!contour.bounds.intersects(QRectF(piece)))
            continue;
        result.moveTo(path.elementAt(contour.first));
        for (int i = contour.first + 1; i < contour.end; ++i) {
            const auto element = path.elementAt(i);
            if (element.isCurveTo()) {
                result.cubicTo(element, path.elementAt(i + 1), path.elementAt(i + 2));
                i += 2;
            } else {
                result.lineTo(element);
            }
        }
    }
    return result;
}

// Nullopt means that the exact antialiased path is needed. An empty
// rectangle means that the entire piece is outside the screenshot.
std::optional<QRect> ImageCropCoverage::rectangularClip(QRect piece) const {
    const auto part = bounds.intersected(QRectF(piece));
    if (part.isEmpty())
        return QRect{};
    const auto aligned = part.toAlignedRect();
    if (QRectF(aligned) != part)
        return {};
    if (!radii.isValid()) {
        // Without an interior boundary the clipped piece has one fill value,
        // even for winding fills, holes and disconnected screenshot regions.
        for (const auto& boundary : boundaries)
            if (boundary.intersects(part))
                return {};
        return path.contains(part.center()) ? aligned : QRect{};
    }
    const bool straightX = part.left() >= bounds.left() + radii.width() &&
                           part.right() <= bounds.right() - radii.width();
    const bool straightY = part.top() >= bounds.top() + radii.height() &&
                           part.bottom() <= bounds.bottom() - radii.height();
    if (straightX || straightY)
        return aligned;
    return {};
}

// A rectangle is exact, including an empty intersection. Only boundaries
// that cannot be described by one rectangle require a raster mask.
ImageCropCoverage::Tile
ImageCropCoverage::coverage(const ImageCropEdge& edge, QRect area,
                            const QList<ImageCropSourcePiece>& pieces) const {
    // Expanded pixels have no ancestor and remain eligible. Most fragments of
    // a rectangular frame can be handled exactly by integer clipping, even
    // after a sequence of cuts and quarter turns.
    QRegion eligible(area);
    QList<ImageCropSourcePiece> curved;
    for (const auto& piece : pieces) {
        const auto rect = rectangularClip(piece.bounds);
        if (!rect) {
            curved.append(piece);
        } else if (*rect != piece.bounds) {
            eligible -=
                QRegion(piece.toCurrent.mapRect(piece.bounds)) - piece.toCurrent.mapRect(*rect);
        }
    }
    if (curved.isEmpty() && eligible.rectCount() <= 1)
        return eligible.boundingRect();

    const auto local = edge.toLocal.mapRect(area);
    QImage mask(local.size().transposed(), QImage::Format_Alpha8);
    if (mask.isNull())
        return QImage{};
    mask.fill(255);
    QPainter painter(&mask);
    if (!painter.isActive())
        return QImage{};
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    painter.setTransform(edge.toLocal * QTransform(0, 1, 1, 0, -local.top(), -local.left()));
    for (const auto& outside : QRegion(area) - eligible)
        painter.fillRect(outside, Qt::transparent);
    painter.setRenderHint(QPainter::Antialiasing);
    for (const auto& piece : std::as_const(curved)) {
        painter.save();
        painter.setTransform(piece.toCurrent, true);
        painter.setClipRect(piece.bounds);
        painter.fillRect(piece.bounds, Qt::transparent);
        painter.fillPath(pathForPiece(piece.bounds), Qt::white);
        painter.restore();
    }
    painter.end();
    return mask;
}

} // namespace snow_shot::presentation
