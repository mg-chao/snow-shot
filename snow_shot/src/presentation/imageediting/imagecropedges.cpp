// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/imagecropedges.h"

#include "imagecroppixels_p.h"
#include "imagecropcoverage_p.h"
#include <array>
#include <QtMath>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>
#include <optional>
#include <utility>
#include <variant>

namespace snow_shot::presentation {
namespace {
using Style = ImageCropEffect::Style;
// Keep coverage on a fixed source grid. A moving edge intersects at most
// two tiles across its depth. Adjacent positions reuse the same boundaries
// without rasterizing a hole again as it moves across the band.
struct CoverageGrid {
    bool rows;
    int length;
    int depth;
    // Amortize painter setup and parallel dispatch on long screenshots.
    // A 4096 by 100 Alpha8 tile needs at most 400 KiB.
    int tileLength = length >= 8192 ? 4096 : 2048;

    explicit CoverageGrid(const ImageCropEdge& edge)
        : rows(edge.rows()), length(rows ? edge.bounds.width() : edge.bounds.height()),
          depth(rows ? edge.bounds.height() : edge.bounds.width()) {}

    QRect tile(int start, int offset) const {
        const int count = std::min(tileLength, length - start);
        return rows ? QRect(start, offset, count, depth) : QRect(offset, start, depth, count);
    }

    qint64 peakBytes() const {
        // QImage aligns each 8-bit scanline to four bytes.
        return qint64((depth + 3) & ~3) * std::min(length, tileLength);
    }
};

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
                   const ImageCropEdge& edge, double current, int coverage) {
    const auto color = edge.effect.gapColor;
    // A transparent cut erases the whole edge. Only a reconstructed old
    // fill needs the frame's fractional coverage. The input pixel already
    // includes it, and colored cuts apply it once at the final blend.
    auto oldFill = old.effect.gapColor;
    if (color.alphaF() == 0 && coverage < 255)
        oldFill.setAlphaF(oldFill.alphaF() * (float(coverage) / 255.0f));
    if (previous < 0.5 && current < 0.5) {
        const double fraction = uncoveredFraction(old, edge, at);
        if (fraction < 1)
            return interpolate(pixel, color, fraction);
        return interpolate(oldFill, color, (current + 0.5) / (current + previous + 1));
    }
    // A fully covered pixel contains only gap colors. Blend by distance into
    // each cut, preserving alpha even if one of the edges is antialiased.
    if (previous <= 0)
        return color;
    if (current <= 0)
        return pixel;
    return interpolate(previous >= 0.5 ? pixel : oldFill, color, current / (previous + current));
}

// At a perpendicular crossing the old contour varies only across the new band.
// Cache its depth once per source pixel across that band, including the old phase
// and any rotation or reflection. Keep the table only while the crossing is active.
struct Crossing {
    const ImageCropEdge* edge;
    QList<double> depths;
    double normal;
    double distance = 0;
    double maximum = 0;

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
            maximum = std::max(maximum, depths.last());
        }
    }

    int indexAt(QPoint source) const {
        return edge->rows() ? source.x() - edge->bounds.left() : source.y() - edge->bounds.top();
    }

    // The distance to this old seam is constant along the entire new run.
    // Find the first pixel touched by its actual contour, including antialiasing.
    int clearPrefix(QPoint start, int direction, int count) const {
        if (maximum - distance <= -0.5)
            return count;
        const int size = static_cast<int>(depths.size());
        int index = indexAt(start);
        int skipped = std::max(0, direction > 0 ? -index : index - size + 1);
        index += skipped * direction;
        for (; skipped < count && index >= 0 && index < size; ++skipped, index += direction) {
            if (depths.at(index) - distance > -0.5)
                return skipped;
        }
        return count;
    }

    double coverage(QPoint source) const {
        const int index = indexAt(source);
        return index >= 0 && index < depths.size() ? depths.at(index) - distance : -0.5;
    }
};

// Sweep the scanlines in order. Only update the active contours at an endpoint,
// preserving the newest-first priority returned by the history even for overlapping cuts.
class CrossingSweep {
  public:
    CrossingSweep(const ImageCropEdges& edges, bool rows, int begin, int end) {
        m_events.reserve(2 * edges.size());
        for (const auto& edge : edges) {
            const auto bounds = edge.bounds;
            const int enter = rows ? bounds.left() : bounds.top();
            const int leave = (rows ? bounds.right() : bounds.bottom()) + 1;
            if (enter < end && leave > begin) {
                m_events.append({enter, &edge, true});
                m_events.append({leave, &edge, false});
            }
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
        if (!m_active.isEmpty()) {
            for (auto& crossing : m_active)
                crossing.distance =
                    crossing.normal * (position + 0.5) + crossing.edge->toLocal.dy();
        }
        return m_active;
    }

  private:
    struct Event {
        int position;
        const ImageCropEdge* edge;
        bool enter;
    };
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

std::optional<QColor> crossingColor(const EdgePixel& pixel, QPoint source,
                                    const ImageCropEdge& edge, double current,
                                    const QList<Crossing>& crossings, int coverage) {
    // The latest cut owns the pixels where parallel bands overlap.
    for (const auto& crossing : crossings) {
        const auto& old = *crossing.edge;
        if (!coverage && old.effect.gapColor.alphaF() > 0)
            continue;
        const double previous = crossing.coverage(source);
        if (previous > -0.5)
            return cornerColor(pixel.read(), source, old, previous, edge, current, coverage);
    }
    return {};
}

// Repeat the native pixel Qt encoded for this format. Fractional pixels
// and intersections still use the color interpolation path.
template <typename Pixel>
void fillRun(uchar* line, qsizetype stride, int count, const QImage& fill) {
    const auto value = *reinterpret_cast<const Pixel*>(fill.constBits());
    auto* pixels = reinterpret_cast<Pixel*>(line);
    const qsizetype step = stride / qsizetype(sizeof(Pixel));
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
    // Conservative summaries in the current axes. A subsequent cut can remove
    // an old edge, so the exact test still happens after projection.
    struct Contours {
        bool any = false;
        bool colored = false;
    };
    Contours rows, columns;
};

bool ImageCropHistory::hasOnlyTransparentGaps() const {
    return !m_latest || (!m_latest->rows.colored && !m_latest->columns.colored);
}

std::optional<QRect> ImageCropHistory::directClip(const ImageCropEdge& edge, QRect region) const {
    if (!m_outline)
        return region;
    if (edge.effect.gapColor.alphaF() == 0) {
        if (!m_latest || !(edge.rows() ? m_latest->columns : m_latest->rows).colored)
            return region;
    } else if (!m_latest) {
        return m_outline->rectangularClip(region);
    }
    return std::nullopt;
}

qint64 ImageCropHistory::coverageBytes(const ImageCropEdge& edge) const {
    if (directClip(edge, edge.bounds))
        return 0;
    return CoverageGrid(edge).peakBytes();
}

void ImageCropHistory::append(const ImageStripPlan& plan) {
    if (!m_latest && !m_outline && plan.edges.isEmpty())
        return;
    const auto& strip = plan.strip;
    const int seam = strip.start + std::max(0, strip.offset);
    const int extent = imageStripExtent(strip.axis, plan.resultSize);
    const Step::Cut cut{stripRect(strip.rows(), plan.resultSize, 0, strip.start),
                        stripRect(strip.rows(), plan.resultSize, seam, extent - seam),
                        plan.suffixOffset(), plan.edges};
    auto rows = m_latest ? m_latest->rows : Step::Contours{};
    auto columns = m_latest ? m_latest->columns : Step::Contours{};
    if (!plan.edges.isEmpty()) {
        auto& contours = strip.rows() ? rows : columns;
        contours.any = true;
        contours.colored |= strip.effect.gapColor.alphaF() > 0;
    }
    m_latest = std::make_shared<Step>(m_latest, cut, rows, columns);
}

void ImageCropHistory::append(const QTransform& orientation) {
    if (!m_latest && !m_outline)
        return;
    auto rows = m_latest ? m_latest->rows : Step::Contours{};
    auto columns = m_latest ? m_latest->columns : Step::Contours{};
    if (orientation.m11() == 0)
        std::swap(rows, columns);
    m_latest = std::make_shared<Step>(m_latest, orientation, rows, columns);
}

qsizetype ImageCropHistory::size() const {
    qsizetype count = 0;
    for (auto* step = m_latest.get(); step; step = step->previous.get())
        ++count;
    return count;
}

ImageCropEdges ImageCropHistory::crossings(QRect region, ImageStripAxis axis) const {
    return project(region, axis, nullptr);
}

ImageCropEdges ImageCropHistory::project(QRect region, ImageStripAxis axis,
                                         QList<ImageCropSourcePiece>* source) const {
    bool rows = axis == ImageStripAxis::Rows;
    if (region.isEmpty() ||
        (!source && (!m_latest || !(rows ? m_latest->columns : m_latest->rows).any)))
        return {};
    // Walk the requested pixels backwards through the surviving rectangles. Each piece
    // maps its historical coordinates back into the current image. Expanded pixels
    // have no ancestor. A quarter turn also exchanges the two strip axes.
    QList<ImageCropSourcePiece> pieces{{region, {}}};
    QList<ImageCropSourcePiece> previous;
    ImageCropEdges result;
    for (auto* step = m_latest.get(); step && !pieces.isEmpty(); step = step->previous.get()) {
        if (!source && !(rows ? step->columns : step->rows).any)
            break;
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
                ImageCropSourcePiece parent{part.translated(-offset), piece.toCurrent};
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
    if (source)
        *source = std::move(pieces);
    return result;
}

struct ImageCropRenderer::PreviewCache {
    struct DepthProfile {
        ImageCropEdge edge;
        int first = 0;
        QList<double> samples;
    };
    struct Coverage {
        QRect bounds;
        bool rows;
        bool reverse;
        ImageCropEdges crossings;
        ImageCropCoverage::Tile clip;

        qsizetype bytes() const {
            const auto* mask = std::get_if<QImage>(&clip);
            return (mask ? mask->sizeInBytes() : 0) +
                   crossings.capacity() * qsizetype(sizeof(ImageCropEdge));
        }
    };
    std::array<DepthProfile, 2> profiles;
    QList<Coverage> tiles;
    qsizetype retainedBytes = 0;

    const Coverage* find(QRect area, const ImageCropEdge& edge) const {
        for (const auto& tile : tiles)
            if (tile.bounds == area && tile.rows == edge.rows() && tile.reverse == edge.reverse)
                return &tile;
        return nullptr;
    }

    void remember(Coverage tile) {
        // Bound the masks and the projected history together. A long sequence
        // of edits may produce arbitrarily many crossings in a single tile.
        constexpr qsizetype budget = 5 * 1024 * 1024;
        const auto bytes = tile.bytes();
        if (bytes > budget)
            return;
        while (tiles.size() >= 32 || retainedBytes + bytes > budget) {
            retainedBytes -= tiles.constFirst().bytes();
            tiles.removeFirst();
        }
        retainedBytes += bytes;
        tiles.append(std::move(tile));
    }

    const DepthProfile* depthProfile(const ImageCropEdge& edge, QRect region) {
        // The phase along a moving cut is unchanged. Cache just the visible interval
        // for each side, with a combined limit of 512 KiB for long screenshots.
        const auto local = edge.toLocal.mapRect(region);
        if (local.width() > 32768)
            return nullptr;
        auto& profile = profiles[edge.reverse ? 1 : 0];
        const auto& old = profile.edge;
        if (old.effect.style != edge.effect.style || old.spacing != edge.spacing ||
            old.seed != edge.seed || old.minimum != edge.minimum ||
            old.amplitude != edge.amplitude || local.left() < profile.first ||
            local.right() >= profile.first + profile.samples.size()) {
            profile.edge = edge;
            profile.first = local.left();
            profile.samples.resizeForOverwrite(local.width());
            for (int i = 0; i < local.width(); ++i)
                profile.samples[i] = edge.depth(profile.first + i + 0.5);
        }
        return &profile;
    }
};

struct ImageCropRenderer::Band {
    QRect region;
    ImageCropEdges crossings;
    QImage mask;
    QPoint maskOrigin;
    const PreviewCache::DepthProfile* profile = nullptr;
};

ImageCropRenderer::ImageCropRenderer(ImageCropHistory history, Purpose purpose)
    : m_history(std::move(history)),
      m_preview(purpose == Purpose::Preview ? std::make_unique<PreviewCache>() : nullptr) {}

ImageCropRenderer::~ImageCropRenderer() = default;
ImageCropRenderer::ImageCropRenderer(ImageCropRenderer&&) noexcept = default;
ImageCropRenderer& ImageCropRenderer::operator=(ImageCropRenderer&&) noexcept = default;

bool ImageCropRenderer::prepareCoverage(Band& band, const ImageCropEdge& edge) {
    const auto area = band.region;
    const bool colored = edge.effect.gapColor.alphaF() > 0;
    // Cache only source geometry. Which side of the crossing to restrict
    // depends on the current gap color and is resolved after the lookup.
    ImageCropCoverage::Tile coverage;
    const auto* cached = m_preview ? m_preview->find(area, edge) : nullptr;
    if (cached) {
        band.crossings = cached->crossings;
        coverage = cached->clip;
    } else {
        const auto axis = edge.rows() ? ImageStripAxis::Rows : ImageStripAxis::Columns;
        QList<ImageCropSourcePiece> pieces;
        band.crossings = m_history.project(area, axis, &pieces);
        if (!colored && std::ranges::none_of(band.crossings, [](const ImageCropEdge& old) {
                return old.effect.gapColor.alphaF() > 0;
            }))
            return true;
        coverage = m_history.m_outline->coverage(edge, area, pieces);
        if (const auto* mask = std::get_if<QImage>(&coverage); mask && mask->isNull())
            return false;
        if (m_preview)
            m_preview->remember({area, edge.rows(), edge.reverse, band.crossings, coverage});
    }
    if (const auto* inside = std::get_if<QRect>(&coverage)) {
        if (colored) {
            band.region &= *inside;
        } else {
            // Transparent cuts erase the entire edge. Only old colored gaps
            // are restricted to the outline, including at mixed crossings.
            for (auto& old : band.crossings)
                if (old.effect.gapColor.alphaF() > 0)
                    old.bounds &= *inside;
            band.crossings.removeIf([](const auto& old) { return old.bounds.isEmpty(); });
        }
        return true;
    }

    band.mask = std::get<QImage>(coverage);
    band.maskOrigin = edge.toLocal.mapRect(area).topLeft();
#ifdef SNOW_SHOT_CROP_BENCHMARK
    if (cached)
        ++cropMaskCounters.hits;
    else
        ++cropMaskCounters.builds;
#endif
    return true;
}

bool ImageCropRenderer::paintBand(QImage& target, QPoint origin, const ImageCropEdge& edge,
                                  const Band& band, const QImage& fill,
                                  const std::function<bool()>& cancelled) const {
    const bool rows = edge.rows();
    const auto local = edge.toLocal.mapRect(band.region);
    const auto first = edge.reverse ? band.region.bottomRight() : band.region.topLeft();
    const auto color = edge.effect.gapColor;
    const bool colored = color.alphaF() > 0;
    const qsizetype bytes = target.depth() / 8;
    const bool packed = target.format() == QImage::Format_ARGB32_Premultiplied;
    // A prior colored gap can survive in the raster even underneath a newer cut.
    // With only transparent gaps the solid run always clears the entire pixel.
    const bool clearRun = packed && !colored && m_history.hasOnlyTransparentGaps();
    auto* data = target.bits();
    if (!data)
        return false;
    const auto step = rows ? target.bytesPerLine() : bytes;
    const auto stride = edge.reverse ? -step : step;

    // Only crossing edges can contribute to the same corner. Never infer gaps from colors
    // in the source raster, which may contain unrelated transparent or matching pixels.
    const auto pitch = target.bytesPerLine();
    const bool wide = bytes == 8 && quintptr(data) % alignof(quint64) == 0 &&
                      pitch % static_cast<qsizetype>(alignof(quint64)) == 0;
    const int direction = edge.reverse ? -1 : 1;
    const auto paint = [&](int from, int to) {
        const int begin = local.left() + from;
        const int finish = local.left() + to;
        CrossingSweep crossings(band.crossings, rows, begin, finish);
        for (int i = begin; i < finish; ++i) {
            const double depth = band.profile ? band.profile->samples.at(i - band.profile->first)
                                              : edge.depth(i + 0.5);
            const int stop = std::min(local.bottom() + 1, qCeil(depth));
            if (stop <= local.top())
                continue;
            const QPoint pixel = rows ? QPoint(i, first.y()) : QPoint(first.x(), i);
            const auto start = pixel - origin;
            auto* line = data + start.y() * pitch + start.x() * bytes;
            const auto& active = crossings.at(i);
            const bool crosses = !active.isEmpty();
            const auto* coverage = band.mask.isNull()
                                       ? nullptr
                                       : band.mask.constScanLine(i - band.maskOrigin.x()) +
                                             (local.top() - band.maskOrigin.y());
            if (coverage && colored) {
                const auto* end = coverage + (stop - local.top());
                if (!*coverage && std::all_of(coverage, end, [](uchar value) { return !value; }))
                    continue;
                if (std::all_of(coverage, end, [](uchar value) { return value == 255; }))
                    coverage = nullptr;
            }
            int j = local.top();
            if ((bytes == 4 || wide) && (!coverage || !colored)) {
                int count = std::min(qFloor(depth), stop) - j;
                if (!clearRun) {
                    for (const auto& crossing : active) {
                        count = crossing.clearPrefix(pixel, direction, count);
                        if (!count)
                            break;
                    }
                }
                if (count > 0) {
                    if (bytes == 4)
                        fillRun<quint32>(line, stride, count, fill);
                    else
                        fillRun<quint64>(line, stride, count, fill);
                    j += count;
                }
            }
            for (; j < stop; ++j) {
                const int index = j - local.top();
                const int alpha = coverage ? coverage[index] : 255;
                if (colored && !alpha)
                    continue;
                const double fraction = colored ? alpha / 255.0 : 1.0;
                const auto offset =
                    rows ? QPoint(0, direction * index) : QPoint(direction * index, 0);
                auto* address = line + index * stride;
                const EdgePixel destination{target, start + offset,
                                            packed ? reinterpret_cast<QRgb*>(address) : nullptr};
                if (crosses) {
                    if (const auto corner = crossingColor(destination, pixel + offset, edge,
                                                          depth - j - 0.5, active, alpha)) {
                        if (fraction == 1)
                            destination.write(*corner);
                        else
                            destination.blend(*corner, fraction);
                        continue;
                    }
                }
                if (fraction == 1 && depth - j >= 1) {
                    std::memcpy(address, fill.constBits(), static_cast<size_t>(bytes));
                } else {
                    destination.blend(color, fraction * std::min(1.0, depth - j));
                }
            }
        }
    };
    // Packed pixels use detached storage exclusively. Other formats call
    // QImage::setPixelColor and must stay on the calling thread.
    // Clipped tiles can be only a few pixels deep. Avoid dispatching
    // workers when the scanlines amount to less than one 32-pixel band.
    const bool parallel =
        packed && local.width() >= 1024 && qint64(local.width()) * local.height() >= 32768;
    return crop::forRanges(local.width(), 256, parallel, cancelled, paint);
}

bool ImageCropRenderer::paintEdge(QImage& target, QPoint origin, const ImageCropEdge& edge,
                                  const std::function<bool()>& cancelled) {
    auto region = edge.bounds.intersected(QRect(origin, target.size()));
    const auto direct = m_history.directClip(edge, region);
    if (direct)
        region = *direct;
    if (region.isEmpty())
        return true;
    QImage fill(1, 1, target.format());
    if (fill.isNull())
        return false;
    fill.fill(edge.effect.gapColor);

    const auto* profile = m_preview ? m_preview->depthProfile(edge, region) : nullptr;
    if (direct) {
        if (cancelled && cancelled())
            return false;
        Band band;
        band.region = region;
        band.profile = profile;
        band.crossings = m_history.crossings(region, edge.rows() ? ImageStripAxis::Rows
                                                                 : ImageStripAxis::Columns);
        return paintBand(target, origin, edge, band, fill, cancelled);
    }

    // Qt can round antialiased curves differently for different device
    // clips. Use the same grid for whole, partial and cached repaints.
    const CoverageGrid grid(edge);
    const QRect visible =
        grid.rows ? region : QRect(region.y(), region.x(), region.height(), region.width());
    const auto align = [](int coordinate, int unit) { return coordinate / unit * unit; };
    const int length = grid.tileLength;
    for (int start = align(visible.left(), length); start <= visible.right(); start += length) {
        for (int offset = align(visible.top(), grid.depth); offset <= visible.bottom();
             offset += grid.depth) {
            if (cancelled && cancelled())
                return false;
            Band band;
            band.profile = profile;
            band.region = grid.tile(start, offset);
            if (!prepareCoverage(band, edge))
                return false;
            band.region &= region;
            if (!band.region.isEmpty() && !paintBand(target, origin, edge, band, fill, cancelled))
                return false;
        }
    }
    return true;
}

} // namespace snow_shot::presentation
