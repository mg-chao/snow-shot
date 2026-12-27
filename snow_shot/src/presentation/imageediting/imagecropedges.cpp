// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/imagecropedges.h"

#include <QtMath>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>

namespace snow_shot::presentation {
namespace {
using Style = ImageCropEffect::Style;

// Address random values by vertex, so a clipped repaint needs no generator state.
double vertex(quint32 seed, int index) {
    quint32 x = seed + 0x9e3779b9u * static_cast<quint32>(index);
    x = (x ^ (x >> 16)) * 0x7feb352du;
    x = (x ^ (x >> 15)) * 0x846ca68bu;
    x ^= x >> 16;
    return double(x) / 4294967296.0;
}

QColor interpolate(const QColor& a, const QColor& b, double weight) {
    // Interpolate in premultiplied space. A transparent gap removes the source pixels.
    const double left = (1 - weight) * a.alphaF();
    const double right = weight * b.alphaF();
    const double alpha = left + right;
    if (alpha <= 0)
        return Qt::transparent;
    const auto channel = [=](float x, float y) {
        return static_cast<float>((x * left + y * right) / alpha);
    };
    return QColor::fromRgbF(channel(a.redF(), b.redF()), channel(a.greenF(), b.greenF()),
                            channel(a.blueF(), b.blueF()), static_cast<float>(alpha));
}

// Both contours pass through this pixel. Count only the part of the new cut that
// wasn't covered by the first. In particular, complementary 45-degree segments
// cover the whole pixel, whereas two passes of 50% coverage would leave a seam.
double uncoveredFraction(const ImageCropEdge& old, const ImageCropEdge& edge, QPoint at) {
    int remaining = 0;
    int cut = 0;
    // Different sample counts avoid placing samples on the diagonals.
    for (int y = 0; y < 5; ++y) {
        for (int x = 0; x < 4; ++x) {
            const QPointF sample(at.x() + (x + 0.5) / 4, at.y() + (y + 0.5) / 5);
            const auto a = old.toLocal.map(sample);
            if (a.y() < old.depth(a.x()))
                continue;
            ++remaining;
            const auto b = edge.toLocal.map(sample);
            if (b.y() < edge.depth(b.x()))
                ++cut;
        }
    }
    return remaining ? double(cut) / remaining : 0;
}

QColor cornerColor(const QColor& pixel, QPoint at, const ImageCropEdge& old, double previous,
                   const ImageCropEdge& edge, double current) {
    const auto color = edge.effect.gapColor;
    if (previous < 0.5 && current < 0.5) {
        const double fraction = uncoveredFraction(old, edge, at);
        if (fraction < 1)
            return interpolate(pixel, color, fraction);
        return interpolate(old.effect.gapColor, color, (current + 0.5) / (current + previous + 1));
    }
    // A fully covered pixel contains only gap colors. Blend by distance into
    // each cut, preserving alpha even if one of the edges is antialiased.
    if (previous <= 0)
        return color;
    if (current <= 0)
        return pixel;
    return interpolate(previous >= 0.5 ? pixel : old.effect.gapColor, color,
                       current / (previous + current));
}

bool paintCorner(QImage& target, QPoint point, QPoint source, const ImageCropEdge& edge,
                 double current, const QList<const ImageCropEdge*>& crossings) {
    // The latest cut owns the pixels where parallel bands overlap.
    for (auto it = crossings.crbegin(); it != crossings.crend(); ++it) {
        const auto& old = **it;
        if (!old.bounds.contains(source))
            continue;
        const auto p = old.toLocal.map(QPointF(source) + QPointF(0.5, 0.5));
        const double previous = old.depth(p.x()) - p.y();
        if (previous > -0.5) {
            target.setPixelColor(
                point, cornerColor(target.pixelColor(point), source, old, previous, edge, current));
            return true;
        }
    }
    return false;
}

// The common 32-bit formats can fill a solid run with a single packed color. Only the
// last fractional pixel and the short spans at intersections need color conversion.
void fillRun32(uchar* line, qsizetype stride, int count, const QImage& fill) {
    const auto value = *reinterpret_cast<const quint32*>(fill.constBits());
    auto* pixels = reinterpret_cast<quint32*>(line);
    const qsizetype step = stride / 4;
    if (step == 1 || step == -1) {
        std::fill_n(step > 0 ? pixels : pixels - (count - 1), count, value);
    } else {
        for (int i = 0; i < count; ++i)
            pixels[i * step] = value;
    }
}

void appendTranslated(ImageCropEdges& result, const ImageCropEdge& edge, QRect region,
                      QPoint offset) {
    const auto part = edge.bounds.intersected(region);
    if (part.isEmpty())
        return;
    auto mapped = edge;
    mapped.bounds = part.translated(offset);
    mapped.toLocal.translate(-offset.x(), -offset.y());
    result.append(mapped);
}
} // namespace

double ImageCropEdge::depth(double along) const {
    const double phase = along / spacing;
    double value = 0;
    if (effect.style == Style::Wave) {
        value = (1 - std::cos(std::numbers::pi * phase)) / 2;
    } else {
        const int index = static_cast<int>(phase);
        const double fraction = phase - index;
        if (effect.style == Style::Sawtooth)
            value = index & 1 ? 1 - fraction : fraction;
        else
            value = std::lerp(vertex(seed, index), vertex(seed, index + 1), fraction);
    }
    return minimum + amplitude * (reverse ? 1 - value : value);
}

ImageCropEdges cropEdges(const ImageEditingStrip& strip, QSize size) {
    const auto style = strip.effect.style;
    if (strip.expands() || style == Style::None || !strip.canApply(size))
        return {};
    const int depth =
        std::clamp(strip.effect.size, ImageCropEffect::minimumSize, ImageCropEffect::maximumSize);
    const int length = strip.rows() ? size.width() : size.height();
    const int end = strip.start + strip.length();
    const int before = std::clamp(strip.start - 1, 0, depth);
    const int after = std::clamp(imageStripExtent(strip.axis, size) - end - 1, 0, depth);
    const bool matched = style != Style::TornPaper && before > 0 && after > 0;
    // Leave room for some variation even if both pieces are very narrow.
    const int gap = std::min(depth, before + after - (std::min(before, after) + 1) / 2);
    const int step = depth * (style == Style::Wave ? 5 : style == Style::TornPaper ? 2 : 1);
    const double spacing = style == Style::Wave
                               ? double(length) / std::max(1, qRound(double(length) / step))
                               : std::min(double(step), std::max(1.0, length / 2.0));
    ImageCropEdges edges;
    const auto add = [&](bool first, int capacity, int other) {
        if (!capacity)
            return;
        const int base = matched ? std::max(0, gap - other) : 0;
        const int maximum = matched ? std::min(gap, capacity) : capacity;
        const int boundary = first ? strip.start : end;
        const int start = first ? boundary - maximum : boundary;
        const int sign = first ? -1 : 1;
        ImageCropEdge edge;
        edge.bounds =
            strip.rows() ? QRect(0, start, length, maximum) : QRect(start, 0, maximum, length);
        edge.toLocal = strip.rows() ? QTransform(1, 0, 0, sign, 0, -sign * boundary)
                                    : QTransform(0, sign, 1, 0, 0, -sign * boundary);
        edge.effect = strip.effect;
        edge.seed = first ? strip.seed : strip.seed ^ 0xa511e9b3u;
        edge.spacing = spacing;
        edge.minimum = base;
        edge.amplitude = maximum - base;
        edge.reverse = first;
        edges.append(edge);
    };
    add(true, before, after);
    add(false, after, before);
    return edges;
}

ImageCropEdges editCropEdges(const ImageCropEdges& existing, const ImageCropEdges& added,
                             const ImageEditingStrip& strip, QSize size) {
    ImageCropEdges result;
    const int second = strip.start + (strip.expands() ? 0 : strip.length());
    const int extent = imageStripExtent(strip.axis, size);
    const QRect prefix = strip.rows() ? QRect(0, 0, size.width(), strip.start)
                                      : QRect(0, 0, strip.start, size.height());
    const QRect suffix = strip.rows() ? QRect(0, second, size.width(), extent - second)
                                      : QRect(second, 0, extent - second, size.height());
    const QPoint offset = strip.rows() ? QPoint(0, strip.offset) : QPoint(strip.offset, 0);
    const auto append = [&](const ImageCropEdges& edges) {
        for (const auto& edge : edges) {
            appendTranslated(result, edge, prefix, {});
            appendTranslated(result, edge, suffix, offset);
        }
    };
    append(existing);
    append(added);
    return result;
}

ImageCropEdges transformCropEdges(const ImageCropEdges& edges, const QTransform& transform) {
    auto result = edges;
    const auto inverse = transform.inverted();
    for (auto& edge : result) {
        edge.bounds = transform.mapRect(edge.bounds);
        edge.toLocal = inverse * edge.toLocal;
    }
    return result;
}

QImage::Format cropImageFormat(QImage::Format format) {
    switch (format) {
    case QImage::Format_ARGB32:
    case QImage::Format_ARGB32_Premultiplied:
    case QImage::Format_RGBA8888:
    case QImage::Format_RGBA8888_Premultiplied:
    case QImage::Format_RGBA64:
    case QImage::Format_RGBA64_Premultiplied:
    case QImage::Format_RGBA16FPx4:
    case QImage::Format_RGBA16FPx4_Premultiplied:
    case QImage::Format_RGBA32FPx4:
    case QImage::Format_RGBA32FPx4_Premultiplied:
        return format;
    case QImage::Format_RGBX16FPx4:
        return QImage::Format_RGBA16FPx4;
    case QImage::Format_RGBX32FPx4:
        return QImage::Format_RGBA32FPx4;
    case QImage::Format_Grayscale16:
    case QImage::Format_RGBX64:
    case QImage::Format_RGB30:
    case QImage::Format_BGR30:
    case QImage::Format_A2RGB30_Premultiplied:
    case QImage::Format_A2BGR30_Premultiplied:
        return QImage::Format_RGBA64_Premultiplied;
    default:
        return QImage::Format_ARGB32_Premultiplied;
    }
}

bool paintCropEdge(QImage& target, QPoint origin, const ImageCropEdge& edge,
                   const ImageCropEdges& existing, const std::function<bool()>& cancelled) {
    const auto region = edge.bounds.intersected(QRect(origin, target.size()));
    if (region.isEmpty())
        return true;
    const bool rows = edge.toLocal.m11() != 0;
    const auto local = edge.toLocal.mapRect(region);
    const auto toImage = edge.toLocal.inverted();
    const auto color = edge.effect.gapColor;
    QImage fill(1, 1, target.format());
    if (fill.isNull())
        return false;
    fill.fill(color);
    const auto bytes = static_cast<size_t>(target.depth() / 8);
    const auto step = rows ? target.bytesPerLine() : target.depth() / 8;
    const auto stride = edge.reverse ? -step : step;

    // Only crossing edges can contribute to the same corner. Never infer gaps from colors
    // in the source raster, which may contain unrelated transparent or matching pixels.
    QList<const ImageCropEdge*> crossings;
    for (const auto& old : existing)
        if (old.bounds.intersects(region) && (old.toLocal.m11() != 0) != rows)
            crossings.append(&old);
    for (int i = local.left(); i <= local.right(); ++i) {
        if ((i & 255) == 0 && cancelled && cancelled())
            return false;
        const double depth = edge.depth(i + 0.5);
        const int stop = std::min(local.bottom() + 1, qCeil(depth));
        if (stop <= local.top())
            continue;
        const auto center = toImage.map(QPointF(i + 0.5, local.top() + 0.5));
        const QPoint pixel(qFloor(center.x()), qFloor(center.y()));
        const auto start = pixel - origin;
        auto* line = target.scanLine(start.y()) + start.x() * bytes;
        const int direction = edge.reverse ? -1 : 1;
        const bool crosses = std::ranges::any_of(crossings, [rows, i](const ImageCropEdge* old) {
            return rows ? old->bounds.left() <= i && i <= old->bounds.right()
                        : old->bounds.top() <= i && i <= old->bounds.bottom();
        });
        int j = local.top();
        if (!crosses && bytes == 4) {
            const int count = std::min(qFloor(depth), stop) - j;
            if (count > 0) {
                fillRun32(line, stride, count, fill);
                j += count;
            }
        }
        for (; j < stop; ++j) {
            const int index = j - local.top();
            const auto offset = rows ? QPoint(0, direction * index) : QPoint(direction * index, 0);
            if (crosses && paintCorner(target, start + offset, pixel + offset, edge,
                                       depth - j - 0.5, crossings))
                continue;
            if (depth - j >= 1) {
                std::memcpy(line + index * stride, fill.constBits(), bytes);
            } else {
                const auto point = start + offset;
                target.setPixelColor(point,
                                     interpolate(target.pixelColor(point), color, depth - j));
            }
        }
    }
    return true;
}

} // namespace snow_shot::presentation
