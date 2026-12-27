// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/imagecropedges.h"

#include <QtMath>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>
#include <utility>
#include <variant>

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
    const double left = (1 - weight) * double(a.alphaF());
    const double right = weight * double(b.alphaF());
    const double alpha = left + right;
    if (alpha <= 0)
        return Qt::transparent;
    const auto channel = [=](float x, float y) {
        return static_cast<float>((double(x) * left + double(y) * right) / alpha);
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

// At a perpendicular crossing the old contour varies only across the new band.
// Cache its depth once per source pixel across that band, including the old phase
// and any rotation or reflection. Keep the table only while the crossing is active.
struct Crossing {
    const ImageCropEdge* edge;
    QList<double> depths;
    double normal;

    explicit Crossing(const ImageCropEdge* old)
        : edge(old), normal(old->rows() ? old->toLocal.m22() : old->toLocal.m12()) {
        const auto bounds = old->bounds;
        const auto first = QPointF(bounds.topLeft()) + QPointF(0.5, 0.5);
        const bool rows = old->rows();
        const int count = rows ? bounds.width() : bounds.height();
        depths.reserve(count);
        for (int i = 0; i < count; ++i) {
            const auto pixel = first + (rows ? QPointF(i, 0) : QPointF(0, i));
            depths.append(old->depth(old->toLocal.map(pixel).x()));
        }
    }

    double coverage(QPoint source) const {
        const bool rows = edge->rows();
        const int index = rows ? source.x() - edge->bounds.left() : source.y() - edge->bounds.top();
        const double distance =
            normal * ((rows ? source.y() : source.x()) + 0.5) + edge->toLocal.dy();
        return depths.at(index) - distance;
    }
};

// Sweep the scanlines in order. Only update the active contours at an endpoint,
// preserving the newest-first priority returned by the history even for overlapping cuts.
class CrossingSweep {
  public:
    CrossingSweep(ImageCropEdges edges, bool rows) : m_edges(std::move(edges)) {
        m_events.reserve(2 * m_edges.size());
        for (const auto& edge : m_edges) {
            const auto bounds = edge.bounds;
            m_events.append({rows ? bounds.left() : bounds.top(), &edge, true});
            m_events.append({(rows ? bounds.right() : bounds.bottom()) + 1, &edge, false});
        }
        std::ranges::sort(m_events, {}, &Event::position);
    }

    const QList<Crossing>& at(int position) {
        while (m_next < m_events.size() && m_events.at(m_next).position <= position) {
            const auto& event = m_events.at(m_next++);
            // The pointers all refer to the same immutable, contiguous edge array.
            auto it = std::ranges::lower_bound(m_active, event.edge, {}, &Crossing::edge);
            if (event.enter)
                m_active.insert(it, Crossing(event.edge));
            else
                m_active.erase(it);
        }
        return m_active;
    }

  private:
    struct Event {
        int position;
        const ImageCropEdge* edge;
        bool enter;
    };
    const ImageCropEdges m_edges;
    QList<Event> m_events;
    QList<Crossing> m_active;
    qsizetype m_next = 0;
};

// Use Qt's 16-bit premultiplication and rounding for the common screenshot format.
// Other formats keep QImage's native color handling, including floating-point pixels.
struct EdgePixel {
    QImage& image;
    QPoint point;
    QRgb* packed;

    QColor read() const {
        return packed ? QColor(QRgba64::fromArgb32(*packed).unpremultiplied())
                      : image.pixelColor(point);
    }

    void write(QColor color) const {
        if (packed)
            *packed = color.rgba64().premultiplied().toArgb32();
        else
            image.setPixelColor(point, color);
    }

    void blend(const QColor& gap, double fraction) const {
        if (packed && gap.alphaF() == 0) {
            // Fading into transparency preserves the straight RGB channels.
            auto color = QRgba64::fromArgb32(*packed).unpremultiplied();
            const auto alpha =
                static_cast<float>((1 - fraction) * double(color.alpha() / 65535.0f));
            color.setAlpha(static_cast<quint16>(qRound(alpha * 65535.0f)));
            *packed = color.premultiplied().toArgb32();
        } else {
            write(interpolate(read(), gap, fraction));
        }
    }
};

bool paintCorner(const EdgePixel& pixel, QPoint source, const ImageCropEdge& edge, double current,
                 const QList<Crossing>& crossings) {
    // The latest cut owns the pixels where parallel bands overlap.
    for (const auto& crossing : crossings) {
        const auto& old = *crossing.edge;
        if (!old.bounds.contains(source))
            continue;
        const double previous = crossing.coverage(source);
        if (previous > -0.5) {
            pixel.write(cornerColor(pixel.read(), source, old, previous, edge, current));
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

namespace {
ImageCropEdges cropEdges(const ImageEditingStrip& strip, QSize size) {
    const auto style = strip.effect.style;
    if (strip.expands() || style == Style::None)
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

QRect stripRect(bool rows, QSize size, int start, int count) {
    return rows ? QRect(0, start, size.width(), count) : QRect(start, 0, count, size.height());
}
} // namespace

ImageStripPlan ImageStripPlan::make(const ImageEditingStrip& strip, const QImage& source) {
    if (!strip.canApply(source.size()))
        return {};
    ImageStripPlan plan;
    plan.strip = strip;
    plan.sourceSize = source.size();
    plan.sourceFormat = source.format();
    const auto offset = plan.suffixOffset();
    plan.resultSize = source.size() + QSize(offset.x(), offset.y());
    plan.edges = cropEdges(strip, source.size());
    plan.resultFormat = plan.edges.isEmpty() ? source.format() : cropImageFormat(source.format());
    plan.insertBounds = stripRect(strip.rows(), source.size(), strip.start, strip.length());
    if (!strip.expands()) {
        for (const auto& edge : std::as_const(plan.edges))
            plan.insertBounds |= edge.bounds;
        // A format conversion can change untouched pixels too (e.g. duplicate palette entries).
        if (plan.needsConversion())
            plan.insertBounds = source.rect();
    }
    return plan;
}

QPoint ImageStripPlan::suffixOffset() const {
    return strip.rows() ? QPoint(0, strip.offset) : QPoint(strip.offset, 0);
}

bool ImageStripPlan::needsConversion() const {
    // Opaque RGB32 pixels already have the premultiplied ARGB32 layout.
    return sourceFormat != resultFormat && sourceFormat != QImage::Format_RGB32;
}

struct ImageCropHistory::Step {
    struct Cut {
        QRect prefix;
        QRect suffix;
        QPoint offset;
        ImageCropEdges edges;
    };
    std::shared_ptr<const Step> previous;
    std::variant<Cut, QTransform> operation;
    bool transparentOnly;
};

bool ImageCropHistory::hasOnlyTransparentGaps() const {
    return !m_latest || m_latest->transparentOnly;
}

void ImageCropHistory::append(const ImageStripPlan& plan) {
    if (!m_latest && plan.edges.isEmpty())
        return;
    const auto& strip = plan.strip;
    const int seam = strip.start + std::max(0, strip.offset);
    const int extent = imageStripExtent(strip.axis, plan.resultSize);
    const Step::Cut cut{stripRect(strip.rows(), plan.resultSize, 0, strip.start),
                        stripRect(strip.rows(), plan.resultSize, seam, extent - seam),
                        plan.suffixOffset(), plan.edges};
    const bool transparent = plan.edges.isEmpty() || strip.effect.gapColor.alphaF() == 0;
    m_latest = std::make_shared<Step>(m_latest, cut, transparent && hasOnlyTransparentGaps());
}

void ImageCropHistory::append(const QTransform& orientation) {
    if (m_latest)
        m_latest = std::make_shared<Step>(m_latest, orientation, hasOnlyTransparentGaps());
}

qsizetype ImageCropHistory::size() const {
    qsizetype count = 0;
    for (auto* step = m_latest.get(); step; step = step->previous.get())
        ++count;
    return count;
}

ImageCropEdges ImageCropHistory::crossings(QRect region, ImageStripAxis axis) const {
    if (!m_latest || region.isEmpty())
        return {};
    // Walk the requested pixels backwards through the surviving rectangles. Each piece
    // maps its historical coordinates back into the current image. Expanded pixels
    // have no ancestor. A quarter turn also exchanges the two strip axes.
    struct Piece {
        QRect bounds;
        QTransform toCurrent;
    };
    QList<Piece> pieces{{region, {}}};
    QList<Piece> previous;
    ImageCropEdges result;
    bool rows = axis == ImageStripAxis::Rows;
    for (auto* step = m_latest.get(); step && !pieces.isEmpty(); step = step->previous.get()) {
        if (const auto* turn = std::get_if<QTransform>(&step->operation)) {
            const auto inverse = turn->inverted();
            for (auto& piece : pieces) {
                piece.bounds = inverse.mapRect(piece.bounds);
                piece.toCurrent = *turn * piece.toCurrent;
            }
            if (turn->m11() == 0)
                rows = !rows;
            continue;
        }
        const auto& cut = std::get<Step::Cut>(step->operation);
        previous.clear();
        for (const auto& piece : std::as_const(pieces)) {
            const auto visit = [&](QRect retained, QPoint offset) {
                const auto part = piece.bounds.intersected(retained);
                if (part.isEmpty())
                    return;
                Piece parent{part.translated(-offset), piece.toCurrent};
                parent.toCurrent.translate(offset.x(), offset.y());
                previous.append(parent);
                for (const auto& edge : cut.edges) {
                    if (edge.rows() == rows)
                        continue;
                    const auto overlap = edge.bounds.intersected(parent.bounds);
                    if (overlap.isEmpty())
                        continue;
                    auto mapped = edge;
                    mapped.bounds = parent.toCurrent.mapRect(overlap);
                    mapped.toLocal = parent.toCurrent.inverted() * edge.toLocal;
                    result.append(mapped);
                }
            };
            visit(cut.prefix, {});
            visit(cut.suffix, cut.offset);
        }
        pieces.swap(previous);
    }
    return result;
}

bool paintCropEdge(QImage& target, QPoint origin, const ImageCropEdge& edge,
                   const ImageCropHistory& history, const std::function<bool()>& cancelled) {
    const auto region = edge.bounds.intersected(QRect(origin, target.size()));
    if (region.isEmpty())
        return true;
    const bool rows = edge.rows();
    const auto local = edge.toLocal.mapRect(region);
    const auto toImage = edge.toLocal.inverted();
    const auto color = edge.effect.gapColor;
    QImage fill(1, 1, target.format());
    if (fill.isNull())
        return false;
    fill.fill(color);
    const qsizetype bytes = target.depth() / 8;
    const bool packed = target.format() == QImage::Format_ARGB32_Premultiplied;
    // A prior colored gap can survive in the raster even underneath a newer cut.
    // With only transparent gaps the solid run always clears the entire pixel.
    const bool clearRun = packed && color.alphaF() == 0 && history.hasOnlyTransparentGaps();
    auto* data = target.bits();
    if (!data)
        return false;
    const auto step = rows ? target.bytesPerLine() : bytes;
    const auto stride = edge.reverse ? -step : step;

    // Only crossing edges can contribute to the same corner. Never infer gaps from colors
    // in the source raster, which may contain unrelated transparent or matching pixels.
    const auto axis = rows ? ImageStripAxis::Rows : ImageStripAxis::Columns;
    CrossingSweep crossings(history.crossings(region, axis), rows);
    const int direction = edge.reverse ? -1 : 1;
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
        auto* line = data + start.y() * target.bytesPerLine() + start.x() * bytes;
        const auto& active = crossings.at(i);
        const bool crosses = !active.isEmpty();
        int j = local.top();
        if (bytes == 4 && (!crosses || clearRun)) {
            const int count = std::min(qFloor(depth), stop) - j;
            if (count > 0) {
                fillRun32(line, stride, count, fill);
                j += count;
            }
        }
        for (; j < stop; ++j) {
            const int index = j - local.top();
            const auto offset = rows ? QPoint(0, direction * index) : QPoint(direction * index, 0);
            auto* address = line + index * stride;
            const EdgePixel destination{target, start + offset,
                                        packed ? reinterpret_cast<QRgb*>(address) : nullptr};
            if (crosses && paintCorner(destination, pixel + offset, edge, depth - j - 0.5, active))
                continue;
            if (depth - j >= 1) {
                std::memcpy(address, fill.constBits(), static_cast<size_t>(bytes));
            } else {
                destination.blend(color, depth - j);
            }
        }
    }
    return true;
}

} // namespace snow_shot::presentation
