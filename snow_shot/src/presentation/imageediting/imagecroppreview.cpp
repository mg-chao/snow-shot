// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/imagecroppreview.h"
#include "imagecroppixels_p.h"
#include "snow_draw_qt/snow_canvas_image.h"

#include <QPainter>
#include <QPainterStateGuard>
#include <algorithm>
#include <utility>

namespace snow_shot::presentation {
namespace {
// A moved band needs new pixels, but can usually keep its allocation. Convert
// opaque byte formats into the destination rows directly, as for a committed cut.
bool copyTile(QImage& pixels, const QImage& source, const QRect& tile, QImage::Format format) {
    const crop::PixelSource from{source, format};
    if (!from.convert && source.format() != format && source.format() != QImage::Format_RGB32) {
        pixels = snowCanvasConvertImage(snowCanvasCopyImage(source, tile), format);
        return !pixels.isNull();
    }
    if (pixels.size() != tile.size() || pixels.format() != format || !pixels.isDetached()) {
        pixels = from.allocate(tile.size());
        if (pixels.isNull())
            return false;
    }
    return crop::copyRows(pixels, {}, [&](uchar* out, qsizetype stride, int first, int last) {
        from.copyRect(out, stride, {tile.left(), tile.top() + first, tile.width(), last - first});
    });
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
    const bool reuse = m_image.cacheKey() == image.cacheKey() && m_renderer.history() == history;
    QRegion damage;
    for (auto& band : m_bands) {
        const auto found = std::ranges::find(previous, band.edges, &Band::edges);
        if (reuse && found != previous.end()) {
            band = std::move(*found);
            previous.erase(found);
        } else {
            damage += band.coverage;
        }
    }
    for (auto& old : previous) {
        damage += old.coverage;
        if (reuse) {
            const auto empty = std::ranges::find_if(
                m_bands, [](const Band& band) { return band.pixels.isNull(); });
            if (empty != m_bands.end())
                empty->pixels = std::move(old.pixels);
        }
    }

    if (!damage.isEmpty())
        m_combined = {};
    m_image = isEmpty() ? QImage{} : image;
    if (isEmpty())
        m_renderer = ImageCropRenderer{};
    else if (!reuse)
        m_renderer = ImageCropRenderer(history, ImageCropRenderer::Purpose::Preview);
    m_format = plan.resultFormat;
    return damage;
}

bool ImageCropPreview::prepareTile(Band& band, QRect tile) {
    if (band.tile.contains(tile))
        return true;
    // Rounding the clip to the device grid can change its source size every
    // frame. Refill the existing tile when the extra area is small.
    const auto size = band.pixels.size();
    if (size.width() >= tile.width() && size.height() >= tile.height() &&
        qint64(size.width()) * size.height() <= qint64(tile.width()) * tile.height() * 3 / 2) {
        tile.setSize(size);
        if (tile.right() >= m_image.width())
            tile.moveRight(m_image.width() - 1);
        if (tile.bottom() >= m_image.height())
            tile.moveBottom(m_image.height() - 1);
    }
    band.tile = {};
    if (!copyTile(band.pixels, m_image, tile, m_format))
        return false;
    for (const auto& edge : std::as_const(band.edges)) {
        if (!m_renderer.paintEdge(band.pixels, tile.topLeft(), edge))
            return false;
    }
    band.tile = tile;
    return true;
}

void ImageCropPreview::draw(QPainter& painter, const QTransform& imageToView,
                            const QRegion& exposed) {
    const QPainterStateGuard guard(&painter);
    painter.setTransform(imageToView, true);
    const auto toDevice = painter.deviceTransform();
    // Both the reference image and integer-translated filter surfaces share
    // the source pixel grid. Blit their dirty spans directly.
    if (imageToView.isIdentity() && toDevice.type() <= QTransform::TxTranslate &&
        toDevice.dx() == qRound(toDevice.dx()) && toDevice.dy() == qRound(toDevice.dy())) {
        auto untouched = exposed.intersected(m_image.rect());
        for (auto& band : m_bands) {
            const auto area = untouched.intersected(band.coverage);
            if (area.isEmpty() || !prepareTile(band, area.boundingRect()))
                continue;
            for (const auto& part : area)
                painter.drawImage(part.topLeft(), band.pixels,
                                  part.translated(-band.tile.topLeft()));
            untouched -= area;
        }
        for (const auto& part : untouched)
            painter.drawImage(part.topLeft(), m_image, part);
        return;
    }
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    const auto image = m_image.rect();
    const auto fromDevice = toDevice.inverted();
    // Leave a device pixel for polygon rounding and one for antialiasing at
    // the image perimeter. Clip to the exposed area before creating scanlines
    // since even one source pixel can span many screens at high zoom.
    const auto footprint = fromDevice.mapRect(QRectF(0, 0, 1, 1));
    const auto dx = 2 * footprint.width();
    const auto dy = 2 * footprint.height();
    const QMarginsF margin(dx, dy, dx, dy);
    const auto visible = imageToView.inverted().mapRect(QRectF(exposed.boundingRect())) + margin;
    const auto combined = [&]() -> Band& {
        if (m_combined.edges.isEmpty()) {
            for (const auto& band : std::as_const(m_bands)) {
                m_combined.edges.append(band.edges);
                m_combined.coverage |= band.coverage;
            }
        }
        return m_combined;
    };
    // Qt can round downsampled pixels differently when a horizontal scanline is
    // split into very short spans. Sample small downscaled images in one pass.
    constexpr qsizetype tileBytes = 256 * 1024;
    if ((footprint.width() > 1 || footprint.height() > 1) &&
        snowCanvasImageStorageBytes(m_image.size(), m_format) <= tileBytes &&
        prepareTile(combined(), image)) {
        painter.drawImage(QPoint(), m_combined.pixels);
        return;
    }
    const auto world = painter.worldTransform();
    const auto clipPixels = [&](const QRegion& pixels) {
        painter.setWorldTransform(fromDevice, true);
        painter.setClipRegion(pixels, Qt::IntersectClip);
        painter.setWorldTransform(world);
    };
    // Partition device pixels using the actual projected bands. This also
    // prevents a transparent edge from revealing an earlier draw of the source.
    QRegion untouched(toDevice.mapRect(visible).toAlignedRect());
    const auto drawBand = [&](Band& band) {
        const auto area = (QRectF(band.coverage) + margin).intersected(visible);
        if (area.isEmpty())
            return;
        const auto region = toDevice.isRotating()
                                ? QRegion(toDevice.map(QPolygonF(area)).toPolygon())
                                : QRegion(toDevice.mapRect(area).toAlignedRect());
        const auto clip = region & untouched;
        // Include samples on the far side of a rounded clip edge for bilinear filtering.
        const auto tile = (area + margin).adjusted(-1, -1, 1, 1).intersected(image).toAlignedRect();
        if (clip.isEmpty() || !prepareTile(band, tile))
            return;
        painter.save();
        clipPixels(clip);
        painter.drawImage(band.tile.topLeft(), band.pixels);
        painter.restore();
        untouched -= clip;
    };
    // A narrow cut can put both contours in the same device pixel.
    if (m_bands.size() == 2 && (QRectF(m_bands.first().coverage) + margin)
                                   .intersects(QRectF(m_bands.last().coverage) + margin)) {
        drawBand(combined());
    } else {
        for (auto& band : m_bands)
            drawBand(band);
    }
    clipPixels(untouched);
    painter.drawImage(QPoint(), m_image);
}

} // namespace snow_shot::presentation
