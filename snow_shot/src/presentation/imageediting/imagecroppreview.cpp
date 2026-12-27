// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/imagecroppreview.h"

#include <QPainter>
#include <QPainterStateGuard>
#include <algorithm>
#include <utility>

namespace snow_shot::presentation {
namespace {
// Round shared endpoints independently so neighboring clips partition whole pixels.
// At the perimeter include even partially covered pixels for Qt to antialias.
QRect deviceClip(QRect area, QRect image, const QTransform& toDevice) {
    const auto projected = toDevice.mapRect(QRectF(area));
    const int left =
        area.left() == image.left() ? qFloor(projected.left()) : qRound(projected.left());
    const int top = area.top() == image.top() ? qFloor(projected.top()) : qRound(projected.top());
    const int right =
        area.right() == image.right() ? qCeil(projected.right()) : qRound(projected.right());
    const int bottom =
        area.bottom() == image.bottom() ? qCeil(projected.bottom()) : qRound(projected.bottom());
    return {left, top, right - left, bottom - top};
}
} // namespace

QRegion ImageCropPreview::update(const QImage& image, const ImageEditingStrip& strip,
                                 const ImageCropHistory& history) {
    const auto plan = ImageStripPlan::make(strip, image);
    auto previous = std::exchange(m_bands, {});
    for (const auto& edge : plan.edges) {
        // Bilinear filtering extends each modified band by one source pixel.
        // If they overlap, the shared pixels must sample both contours together.
        const auto area = edge.bounds.adjusted(-1, -1, 1, 1).intersected(image.rect());
        if (!m_bands.isEmpty() && m_bands.last().coverage.intersects(area)) {
            auto& band = m_bands.last();
            band.edges.append(edge);
            band.coverage |= area;
        } else {
            m_bands.append(Band{{edge}, area, {}, {}});
        }
    }
    // A fixed edge reuses its pixels and the filtered tiles that depend on it.
    QRegion damage;
    for (auto& band : m_bands) {
        const auto found = std::ranges::find(previous, band.edges, &Band::edges);
        if (m_image.cacheKey() == image.cacheKey() && found != previous.end()) {
            band = std::move(*found);
            previous.erase(found);
        } else {
            damage += band.coverage;
        }
    }
    for (const auto& band : std::as_const(previous))
        damage += band.coverage;

    m_image = isEmpty() ? QImage{} : image;
    m_history = isEmpty() ? ImageCropHistory{} : history;
    m_format = plan.resultFormat;
    return damage;
}

bool ImageCropPreview::prepareTile(Band& band, const QRect& tile) const {
    if (band.tile.contains(tile))
        return true;
    auto pixels = m_image.copy(tile).convertToFormat(m_format);
    if (pixels.isNull())
        return false;
    for (const auto& edge : std::as_const(band.edges)) {
        if (!paintCropEdge(pixels, tile.topLeft(), edge, m_history))
            return false;
    }
    band.tile = tile;
    band.pixels = std::move(pixels);
    return true;
}

void ImageCropPreview::draw(QPainter& painter, const QTransform& imageToView,
                            const QRegion& exposed) {
    const QPainterStateGuard guard(&painter);
    const auto visible = imageToView.inverted()
                             .mapRect(QRectF(exposed.boundingRect()))
                             .adjusted(-1, -1, 1, 1)
                             .intersected(QRectF(m_image.rect()))
                             .toAlignedRect();
    painter.setTransform(imageToView, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    const auto world = painter.worldTransform();
    const auto toDevice = painter.deviceTransform();
    const auto fromDevice = toDevice.inverted();
    const auto clipPixels = [&](const QRegion& pixels) {
        painter.setWorldTransform(fromDevice, true);
        painter.setClipRegion(pixels, Qt::IntersectClip);
        painter.setWorldTransform(world);
    };
    // Replace the affected pixels in the base pass. Painting a transparent
    // preview on top of the original would leave the original visible.
    QRegion untouched(toDevice.mapRect(QRectF(m_image.rect())).toAlignedRect());
    for (auto& band : m_bands) {
        const auto area = band.coverage.intersected(visible);
        if (area.isEmpty())
            continue;
        const auto clip = deviceClip(area, m_image.rect(), toDevice);
        if (clip.isEmpty())
            continue;
        // Leave one device pixel for coverage and one source pixel for bilinear sampling.
        const auto tile = fromDevice.mapRect(QRectF(clip).adjusted(-1, -1, 1, 1))
                              .adjusted(-1, -1, 1, 1)
                              .toAlignedRect()
                              .intersected(m_image.rect());
        if (!prepareTile(band, tile))
            continue;
        painter.save();
        clipPixels(clip);
        painter.drawImage(band.tile.topLeft(), band.pixels);
        painter.restore();
        untouched -= clip;
    }
    clipPixels(untouched);
    painter.drawImage(QPoint(), m_image);
}

} // namespace snow_shot::presentation
