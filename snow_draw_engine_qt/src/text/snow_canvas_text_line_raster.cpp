#include "snow_canvas_text_line_raster.h"

#include "snow_draw_engine_qt/snow_canvas_image.h"

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <new>

namespace snow_canvas_text_render {
namespace {

constexpr int kTile = 512;
constexpr int kMaxFieldPixels = 512 * 1024;

QTransform pixelGrid(const QTransform& device) {
    return {device.m11(),
            device.m12(),
            device.m21(),
            device.m22(),
            device.dx() - std::floor(device.dx()),
            device.dy() - std::floor(device.dy())};
}

QRect checkedRect(const QRectF& rect) {
    constexpr double limit = std::numeric_limits<int>::max() / 4.0;
    if (!(rect.left() >= -limit && rect.right() <= limit && rect.top() >= -limit &&
          rect.bottom() <= limit))
        return {};
    return rect.toAlignedRect();
}

QRect tileRect(const QRect& bounds, int x, int y) {
    return QRect(bounds.x() + x * kTile, bounds.y() + y * kTile, kTile, kTile).intersected(bounds);
}

void drawNative(QPainter& painter, const LinePaint& line,
                const std::function<QTextLine(const QColor&)>& nativeOutline) {
    if (line.stroke) {
        nativeOutline(line.color).draw(&painter, -line.blockAnchor);
    } else {
        painter.setPen(line.color);
        line.line.draw(&painter, -line.blockAnchor);
    }
}

// Native Qt records the outline paths of the already shaped line. Replaying the recording
// preserves fallback runs and their overlap even when the stroke alpha changes.
void recordOutline(const LinePaint& line, LineResources& resources,
                   const std::function<QTextLine(const QColor&)>& nativeOutline,
                   PaintStatistics& stats) {
    if (resources.recordedWidth == line.strokeWidth && resources.strokeShape.size())
        return;
    resources.strokeShape = QPicture();
    QPainter recorder(&resources.strokeShape);
    nativeOutline(Qt::white).draw(&recorder, -line.blockAnchor);
    recorder.end();
    resources.recordedWidth = line.strokeWidth;
    ++stats.outlineBuilds;
}

bool prepareDistance(const LinePaint& line, LineResources& resources, const QRectF& exposed,
                     qreal deviceScale, PaintStatistics& stats) {
    const qreal radius = line.strokeWidth / 2;
    const qreal bucket = std::exp2(std::ceil(std::log2(qMax(1.0, radius))));
    const qreal scale = qMin(qMin(2.0, deviceScale), 48.0 / bucket);
    if (!(scale > 0))
        return false;
    const QTransform toField = QTransform::fromScale(scale, scale);
    const int pad = qMax(12, qCeil(bucket * scale) + 3);
    const QRect ink = checkedRect(toField.mapRect(line.ink));
    if (ink.isEmpty())
        return false;
    QRect region = ink.adjusted(-pad, -pad, pad, pad);
    if (qint64(region.width()) * region.height() > kMaxFieldPixels) {
        const QRect needed = checkedRect(toField.mapRect(exposed)).adjusted(-pad, -pad, pad, pad);
        region = region.intersected(needed);
    }
    if (region.isEmpty() || qint64(region.width()) * region.height() > kMaxFieldPixels)
        return false;
    if (!resources.distance.isNull() && resources.fieldScale == scale &&
        resources.fieldPixels.contains(region))
        return true;
    QImage seed = snowCanvasAllocateZeroedImage(region.size(), QImage::Format_ARGB32_Premultiplied);
    QImage distance = snowCanvasAllocateImage(region.size(), QImage::Format_Grayscale16);
    if (seed.isNull() || distance.isNull())
        return false;
    {
        QPainter p(&seed);
        p.setRenderHint(QPainter::TextAntialiasing);
        p.translate(-region.topLeft());
        p.scale(scale, scale);
        p.setPen(Qt::white);
        line.line.draw(&p, -line.blockAnchor);
    }
    cv::Mat binary(region.height(), region.width(), CV_8U);
    for (int y = 0; y < seed.height(); ++y) {
        const auto* pixels = reinterpret_cast<const QRgb*>(seed.constScanLine(y));
        auto* row = binary.ptr<uchar>(y);
        for (int x = 0; x < seed.width(); ++x)
            row[x] = qAlpha(pixels[x]) >= 96 ? 255 : 0;
    }
    cv::Mat inside, outside;
    cv::distanceTransform(binary, inside, cv::DIST_L2, cv::DIST_MASK_5);
    cv::bitwise_not(binary, binary);
    cv::distanceTransform(binary, outside, cv::DIST_L2, cv::DIST_MASK_5);
    for (int y = 0; y < distance.height(); ++y) {
        auto* dst = reinterpret_cast<quint16*>(distance.scanLine(y));
        const auto* in = inside.ptr<float>(y);
        const auto* out = outside.ptr<float>(y);
        const auto* seedRow = reinterpret_cast<const QRgb*>(seed.constScanLine(y));
        for (int x = 0; x < distance.width(); ++x) {
            const int alpha = qAlpha(seedRow[x]);
            const double d = alpha > 0 && alpha < 255 ? 0.5 - alpha / 255.0
                             : out[x] > 0             ? static_cast<double>(out[x]) - 0.5
                                                      : 0.5 - static_cast<double>(in[x]);
            dst[x] = static_cast<quint16>(32768 + qRound(qBound(-511.0, d, 511.0) * 64));
        }
    }
    resources.distance = std::move(distance);
    resources.fieldPixels = region;
    resources.fieldScale = scale;
    ++stats.distanceFields;
    return true;
}

QImage previewCoverage(const LinePaint& line, LineResources& resources, const LineLayer& layer,
                       const QRect& tile, PaintStatistics& stats) {
    const auto inverse = layer.grid.inverted();
    const qreal scale = std::hypot(layer.grid.m11(), layer.grid.m12());
    if (!prepareDistance(line, resources, inverse.mapRect(QRectF(tile)), scale, stats))
        return {};
    QImage result = snowCanvasAllocateZeroedImage(tile.size(), QImage::Format_Alpha8);
    if (result.isNull())
        return {};
    const qreal fs = resources.fieldScale;
    const auto& field = resources.distance;
    const QPointF step(inverse.m11() * fs, inverse.m12() * fs);
    const qreal radius = line.strokeWidth * fs / 2;
    const qreal aa = fs / scale;
    for (int y = 0; y < result.height(); ++y) {
        auto pos = inverse.map(QPointF(tile.x() + 0.5, tile.y() + y + 0.5)) * fs -
                   resources.fieldPixels.topLeft() - QPointF(0.5, 0.5);
        auto* dst = result.scanLine(y);
        for (int x = 0; x < result.width(); ++x, pos += step) {
            const int ix = qFloor(pos.x()), iy = qFloor(pos.y());
            if (ix < 0 || iy < 0 || ix + 1 >= field.width() || iy + 1 >= field.height())
                continue;
            const auto* a = reinterpret_cast<const quint16*>(field.constScanLine(iy)) + ix;
            const auto* b = reinterpret_cast<const quint16*>(field.constScanLine(iy + 1)) + ix;
            const qreal fx = pos.x() - ix, fy = pos.y() - iy;
            const qreal d = ((1 - fy) * (a[0] + fx * (a[1] - a[0])) +
                             fy * (b[0] + fx * (b[1] - b[0])) - 32768) /
                            64;
            dst[x] = static_cast<uchar>(qRound(qBound(0.0, (radius - std::abs(d)) / aa + 0.5, 1.0) *
                                               line.color.alpha() * layer.opacity));
        }
    }
    return result;
}

QImage tint(const QImage& coverage, QRgb rgb) {
    QImage image = snowCanvasAllocateImage(coverage.size(), QImage::Format_ARGB32_Premultiplied);
    if (image.isNull())
        return {};
    QRgb palette[256];
    for (int i = 0; i < 256; ++i)
        palette[i] = qPremultiply((rgb & 0x00ffffffu) | (static_cast<QRgb>(i) << 24));
    for (int y = 0; y < image.height(); ++y) {
        const auto* src = coverage.constScanLine(y);
        auto* dst = reinterpret_cast<QRgb*>(image.scanLine(y));
        for (int x = 0; x < image.width(); ++x)
            dst[x] = palette[src[x]];
    }
    return image;
}

LineTile rasterize(const LinePaint& line, LineResources& resources, const LineLayer& layer,
                   const QRect& rect, const std::function<QTextLine(const QColor&)>& nativeOutline,
                   PaintStatistics& stats) {
    LineTile tile;
    if (layer.approximate) {
        try {
            tile.coverage = previewCoverage(line, resources, layer, rect, stats);
        } catch (const cv::Exception&) {
            // OpenCV can reject a scratch allocation. Use the native path below.
        } catch (const std::bad_alloc&) {
        }
        if (!tile.coverage.isNull())
            ++stats.previewTiles;
    }
    if (tile.coverage.isNull()) {
        tile.image =
            snowCanvasAllocateZeroedImage(rect.size(), QImage::Format_ARGB32_Premultiplied);
        if (tile.image.isNull())
            return {};
        QPainter p(&tile.image);
        p.setRenderHints(layer.hints);
        p.translate(-rect.topLeft());
        p.setTransform(layer.grid, true);
        if (line.stroke) {
            recordOutline(line, resources, nativeOutline, stats);
            p.setOpacity(layer.opacity * static_cast<qreal>(line.color.alphaF()));
            // QPicture playback scales by the target's logical DPI.
            p.scale(qreal(resources.strokeShape.logicalDpiX()) / tile.image.logicalDpiX(),
                    qreal(resources.strokeShape.logicalDpiY()) / tile.image.logicalDpiY());
            p.drawPicture(QPointF(), resources.strokeShape);
            p.end();
            tile.coverage = tile.image.convertToFormat(QImage::Format_Alpha8);
            if (tile.coverage.isNull())
                return {};
            ++stats.outlineTiles;
        } else {
            p.setOpacity(layer.opacity);
            drawNative(p, line, nativeOutline);
            ++stats.foregroundTiles;
            return tile;
        }
    }
    if (!tile.coverage.isNull()) {
        tile.rgb = line.color.rgb();
        tile.image = tint(tile.coverage, tile.rgb);
    }
    return tile;
}

} // namespace

std::size_t LineTile::bytes() const {
    return sizeof(LineTile) + 64 +
           static_cast<std::size_t>(coverage.sizeInBytes() + image.sizeInBytes());
}

std::size_t LineResources::bytes() const {
    return sizeof(LineResources) + foreground.bytes + outline.bytes + strokeShape.size() +
           static_cast<std::size_t>(distance.sizeInBytes());
}

bool paintLine(QPainter& painter, const LinePaint& line, LineResources& resources,
               const std::function<QTextLine(const QColor&)>& nativeOutline,
               PaintStatistics& stats) {
    auto& layer = line.stroke ? resources.outline : resources.foreground;
    const QTransform grid = pixelGrid(painter.deviceTransform());
    const qreal opacity = painter.opacity();
    const bool styleMatches =
        layer.em > 0 && layer.opacity == opacity && layer.hints == painter.renderHints() &&
        (line.stroke
             ? layer.strokeWidth == line.styleWidth && qAlpha(layer.color) == line.color.alpha()
             : layer.color == line.color.rgba());
    const bool transformPreview = line.quality == PaintQuality::Transform;
    const bool exactGrid = layer.grid == grid && layer.em == line.em;
    // Reflow can move the baseline of an otherwise identical shaped line
    // onto a different subpixel. Reposition those pixels until editing settles.
    const bool reposition = line.quality == PaintQuality::Edit && layer.em == line.em &&
                            layer.grid.m11() == grid.m11() && layer.grid.m22() == grid.m22() &&
                            layer.grid.m12() == grid.m12() && layer.grid.m21() == grid.m21();
    const bool reuse = styleMatches && (exactGrid || transformPreview || reposition) &&
                       (!layer.approximate || line.quality != PaintQuality::Exact);
    auto startLayer = [&] {
        // A color/opacity change can replay the recorded outline at its new alpha.
        const bool recolor = line.stroke && resources.recordedWidth == line.strokeWidth &&
                             resources.strokeShape.size() && exactGrid;
        if (!line.stroke)
            ++stats.foregroundLines;
        layer = {};
        layer.grid = grid;
        layer.advance = line.advance;
        layer.em = line.em;
        layer.opacity = opacity;
        layer.strokeWidth = line.styleWidth;
        layer.color = line.color.rgba();
        layer.hints = painter.renderHints();
        layer.approximate = line.stroke && line.quality != PaintQuality::Exact && !recolor;
        const qreal radius = line.stroke ? line.strokeWidth / 2 : 0;
        layer.bounds = checkedRect(grid.mapRect(line.ink.adjusted(-radius, -radius, radius, radius))
                                       .adjusted(-2, -2, 2, 2));
    };
    if (!reuse)
        startLayer();

    if (layer.bounds.isEmpty()) {
        painter.save();
        drawNative(painter, line, nativeOutline);
        painter.restore();
        return false;
    }
    QTransform sourceToLocal;
    QRect visible;
    // Missing tiles of a transformed source must be rasterized from today's layout.
    for (int attempt = 0; attempt < 2; ++attempt) {
        const qreal sy = line.em / layer.em;
        const qreal sx = layer.advance > 0 ? line.advance / layer.advance : sy;
        sourceToLocal = layer.grid.inverted() * QTransform::fromScale(sx, sy);
        visible = layer.bounds;
        if (painter.hasClipping()) {
            visible &= checkedRect(sourceToLocal.inverted()
                                       .mapRect(painter.clipBoundingRect())
                                       .adjusted(-1, -1, 1, 1));
        } else if (painter.device()) {
            const QRectF deviceRect(0, 0, painter.device()->width(), painter.device()->height());
            visible &= checkedRect((sourceToLocal * painter.deviceTransform())
                                       .inverted()
                                       .mapRect(deviceRect)
                                       .adjusted(-1, -1, 1, 1));
        }
        if (visible.isEmpty())
            break;
        if (!reuse || exactGrid || attempt > 0)
            break;
        bool missing = false;
        for (int y = (visible.top() - layer.bounds.y()) / kTile;
             y <= (visible.bottom() - layer.bounds.y()) / kTile && !missing; ++y)
            for (int x = (visible.left() - layer.bounds.x()) / kTile;
                 x <= (visible.right() - layer.bounds.x()) / kTile; ++x)
                if (layer.tiles.find({x, y}) == layer.tiles.end()) {
                    missing = true;
                    break;
                }
        if (!missing)
            break;
        startLayer();
    }
    if (line.stroke && !layer.approximate && line.quality == PaintQuality::Exact) {
        resources.distance = {};
        resources.fieldScale = 0;
        resources.fieldPixels = {};
    }
    const bool soft = layer.approximate || layer.grid != grid || layer.em != line.em;
    if (visible.isEmpty())
        return soft;

    // On Windows Qt blends LCD glyph coverage separately into each destination
    // color channel. A transparent ARGB image cannot represent that operation.
    // The shaped QTextLine reuses Qt's native glyph masks on the final grid.
#ifdef Q_OS_WIN
    const bool nativeForeground = !line.stroke && !soft;
#else
    constexpr bool nativeForeground = false;
#endif
    painter.save();
    painter.setTransform(sourceToLocal, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, soft);
    painter.setOpacity(1);
    for (int y = (visible.top() - layer.bounds.y()) / kTile;
         y <= (visible.bottom() - layer.bounds.y()) / kTile; ++y) {
        for (int x = (visible.left() - layer.bounds.x()) / kTile;
             x <= (visible.right() - layer.bounds.x()) / kTile; ++x) {
            const QRect rect = tileRect(layer.bounds, x, y);
            auto [it, inserted] = layer.tiles.try_emplace({x, y});
            auto& tile = it->second;
            if (inserted) {
                tile = rasterize(line, resources, layer, rect, nativeOutline, stats);
                layer.bytes += tile.bytes();
            } else if (line.stroke && tile.rgb != line.color.rgb()) {
                layer.bytes -= tile.bytes();
                tile.image = tint(tile.coverage, line.color.rgb());
                layer.bytes += tile.bytes();
                tile.rgb = line.color.rgb();
            }
            tile.lastUse = ++layer.clock;
            if (!tile.image.isNull()) {
                if (!nativeForeground)
                    painter.drawImage(rect.topLeft(), tile.image);
            } else {
                painter.save();
                painter.setClipRect(rect, Qt::IntersectClip);
                painter.setTransform(sourceToLocal.inverted(), true);
                painter.setOpacity(opacity);
                if (!nativeForeground)
                    drawNative(painter, line, nativeOutline);
                painter.restore();
                layer.bytes -= tile.bytes();
                layer.tiles.erase(it);
            }
            // A very long line can cross thousands of device tiles. Keep only
            // a bounded window even while rasterizing a single large viewport.
            constexpr std::size_t layerLimit = 4u * 1024u * 1024u;
            while (layer.bytes > layerLimit) {
                auto oldest = std::min_element(layer.tiles.begin(), layer.tiles.end(),
                                               [](const auto& a, const auto& b) {
                                                   return a.second.lastUse < b.second.lastUse;
                                               });
                layer.bytes -= oldest->second.bytes();
                layer.tiles.erase(oldest);
            }
        }
    }
    painter.restore();
    if (nativeForeground) {
        painter.save();
        drawNative(painter, line, nativeOutline);
        painter.restore();
    }
    return soft;
}

} // namespace snow_canvas_text_render
