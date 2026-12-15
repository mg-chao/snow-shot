#include "snow_draw_qt/snow_canvas_image.h"
#include "snow_shot/presentation/screenshotocrvisuals.h"

#include "snow_draw_qt/snow_canvas_region_filter.h"
#include "snow_shot/platform/applicationqos.h"
#include "snow_shot/presentation/screenshotimagesource.h"
#include "screenshotocrsourcepartition.h"
#include "screenshotocrluminance.h"

#include <QHash>
#include <QPainter>
#include <QPolygon>
#include <QPolygonF>
#include <QSemaphore>
#include <QThread>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace {
constexpr qreal kOcrRegionExpansionFraction = 0.15;
constexpr qreal kOcrRegionExpansionMinimum = 2.0;
constexpr qreal kOcrRegionExpansionMaximum = 6.0;
constexpr qreal kBackgroundBlendAmount = 0.5;

// Work is independent of the image/paragraph area: 4 sides * 3 bands * 24 positions,
// plus an 8 * 8 interior grid. Only four histogram seeds are refined, never all pairs.
constexpr int kSamplesPerSide = 24;
constexpr int kInteriorGrid = 8;
constexpr int kMaxBackgroundSamples = 4 * 3 * kSamplesPerSide + kInteriorGrid * kInteriorGrid;
constexpr float kColorRadius = 0.025f;
constexpr float kColorRadiusSquared = kColorRadius * kColorRadius;
constexpr int kTextBackgroundTolerance = 12;

int rgbDistance(QRgb a, QRgb b) {
    return std::max({std::abs(qRed(a) - qRed(b)), std::abs(qGreen(a) - qGreen(b)),
                     std::abs(qBlue(a) - qBlue(b))});
}

struct BackgroundSample {
    QRgb rgb;
    std::array<float, 3> lab;
    int weight;
};

std::array<float, 3> perceptualColor(QRgb rgb) {
    static const auto linear = [] {
        std::array<float, 256> values{};
        for (int i = 0; i < 256; ++i) {
            const float value = static_cast<float>(i) / 255.0f;
            values[static_cast<std::size_t>(i)] =
                value <= 0.04045f ? value / 12.92f : std::pow((value + 0.055f) / 1.055f, 2.4f);
        }
        return values;
    }();
    const float r = linear[static_cast<std::size_t>(qRed(rgb))],
                g = linear[static_cast<std::size_t>(qGreen(rgb))],
                b = linear[static_cast<std::size_t>(qBlue(rgb))];
    // OKLab separates perceptual lightness from chroma, including dark and saturated panels.
    const float l = std::cbrt(0.4122214708f * r + 0.5363325363f * g + 0.0514459929f * b);
    const float m = std::cbrt(0.2119034982f * r + 0.6806995451f * g + 0.1073969566f * b);
    const float s = std::cbrt(0.0883024619f * r + 0.2817188376f * g + 0.6299787005f * b);
    return {0.2104542553f * l + 0.7936177850f * m - 0.0040720468f * s,
            1.9779984951f * l - 2.4285922050f * m + 0.4505937099f * s,
            0.0259040371f * l + 0.7827717662f * m - 0.8086757660f * s};
}

float colorDistanceSquared(const std::array<float, 3>& a, const std::array<float, 3>& b) {
    const float l = a[0] - b[0], u = a[1] - b[1], v = a[2] - b[2];
    return l * l + u * u + v * v;
}

bool finitePoint(const QPointF& point) {
    // Keep rounding and QRegion arithmetic away from integer overflow as well as NaNs.
    constexpr qreal limit = std::numeric_limits<int>::max() / 4.0;
    return std::isfinite(point.x()) && std::isfinite(point.y()) && std::abs(point.x()) < limit &&
           std::abs(point.y()) < limit;
}

bool finitePolygon(const QPolygonF& polygon) {
    return std::all_of(polygon.cbegin(), polygon.cend(), finitePoint);
}

QPolygon clippedPolygon(const QPolygonF& polygon, const QSize& size) {
    const QRectF bounds{QPointF(), QSizeF(size)};
    // Clip vectors before scan conversion: a huge slanted OCR quad must never allocate a
    // QRegion proportional to its off-image extent. Ordinary in-image geometry stays identical.
    return bounds.contains(polygon.boundingRect())
               ? polygon.toPolygon()
               : polygon.intersected(QPolygonF(bounds)).toPolygon();
}

bool convexQuad(const QPolygonF& quad) {
    if (quad.size() != 4 || !finitePolygon(quad)) {
        return false;
    }
    qreal winding = 0;
    for (int i = 0; i < 4; ++i) {
        const QPointF a = quad[(i + 1) % 4] - quad[i];
        const QPointF b = quad[(i + 2) % 4] - quad[(i + 1) % 4];
        const qreal cross = a.x() * b.y() - a.y() * b.x();
        if (QPointF::dotProduct(a, a) < 1e-12 || std::abs(cross) < 1e-8 ||
            (i > 0 && cross * winding <= 0)) {
            return false;
        }
        winding = cross;
    }
    return true;
}

bool quadIntersectsImage(const QPolygonF& quad, const QSize& size) {
    if (!convexQuad(quad)) {
        return false;
    }
    const QRectF imageRect{QPointF(), QSizeF(size)};
    const QRectF bounds = quad.boundingRect();
    return bounds.intersects(imageRect) &&
           (imageRect.contains(bounds) || !quad.intersected(QPolygonF(imageRect)).isEmpty());
}

// QRegion::contains scans banded raster rectangles; on skewed pages its cost grows with the
// entire page for every sample. A balanced bounding-volume tree keeps storage proportional to
// OCR block count and tests the four original edges only for nearby candidates.
class TextRegionIndex {
    struct Entry {
        QRectF bounds;
        qsizetype quad;
    };
    struct Node {
        QRectF bounds;
        qsizetype quad = -1;
        std::size_t left = 0;
        std::size_t right = 0;
    };

  public:
    TextRegionIndex(const QVector<QPolygonF>& quads, const QRect& imageRect) : m_quads(quads) {
        m_entries.reserve(static_cast<std::size_t>(quads.size()));
        for (qsizetype i = 0; i < quads.size(); ++i) {
            const QRectF bounds = quads[i].boundingRect().intersected(QRectF(imageRect));
            if (!bounds.isEmpty()) {
                m_entries.push_back({bounds, i});
            }
        }
        m_nodes.reserve(m_entries.size() * 2);
        if (!m_entries.empty()) {
            build(0, m_entries.size());
        }
    }

    // A perimeter has many sample points but usually very few nearby lines. Keep
    // exact polygon testing, falling back to the full tree for crowded regions.
    class Neighborhood {
      public:
        bool contains(const QPoint& pixel) const {
            const QPointF point = QPointF(pixel) + QPointF(0.5, 0.5);
            if (m_count > m_nodes.size())
                return m_index.contains(0, point);
            for (std::size_t i = 0; i < m_count; ++i) {
                if (m_index.contains(m_nodes[i], point))
                    return true;
            }
            return false;
        }

      private:
        friend class TextRegionIndex;
        explicit Neighborhood(const TextRegionIndex& index) : m_index(index) {}
        const TextRegionIndex& m_index;
        std::array<std::size_t, 8> m_nodes{};
        std::size_t m_count = 0;
    };

    Neighborhood nearby(const QPolygonF& quad, qreal distance) const {
        Neighborhood result(*this);
        // The test uses pixel centers. Include rounding and exact boundary contacts.
        const qreal pad = distance + 0.51;
        if (!m_nodes.empty())
            gather(0, quad.boundingRect().adjusted(-pad, -pad, pad, pad), quad, result);
        return result;
    }

  private:
    void gather(std::size_t index, const QRectF& bounds, const QPolygonF& quad,
                Neighborhood& result) const {
        const auto& node = m_nodes[index];
        if (result.m_count > result.m_nodes.size() || !node.bounds.intersects(bounds))
            return;
        if (node.quad < 0) {
            gather(node.left, bounds, quad, result);
            gather(node.right, bounds, quad, result);
        } else if (&m_quads.at(node.quad) != &quad) {
            // Exterior samples are at least 1.5 pixels outside the current convex quad.
            if (result.m_count < result.m_nodes.size())
                result.m_nodes[result.m_count] = index;
            ++result.m_count;
        }
    }

    std::size_t build(std::size_t begin, std::size_t end) {
        QRectF bounds = m_entries[begin].bounds;
        for (std::size_t i = begin + 1; i < end; ++i) {
            bounds = bounds.united(m_entries[i].bounds);
        }
        const std::size_t index = m_nodes.size();
        m_nodes.push_back({bounds});
        if (end - begin == 1) {
            m_nodes[index].quad = m_entries[begin].quad;
            return index;
        }
        const std::size_t middle = begin + (end - begin) / 2;
        const bool horizontal = bounds.width() >= bounds.height();
        std::nth_element(m_entries.begin() + static_cast<std::ptrdiff_t>(begin),
                         m_entries.begin() + static_cast<std::ptrdiff_t>(middle),
                         m_entries.begin() + static_cast<std::ptrdiff_t>(end),
                         [horizontal](const Entry& a, const Entry& b) {
                             const qreal first =
                                 horizontal ? a.bounds.center().x() : a.bounds.center().y();
                             const qreal second =
                                 horizontal ? b.bounds.center().x() : b.bounds.center().y();
                             return first == second ? a.quad < b.quad : first < second;
                         });
        m_nodes[index].left = build(begin, middle);
        m_nodes[index].right = build(middle, end);
        return index;
    }

    bool contains(std::size_t index, const QPointF& point) const {
        const Node& node = m_nodes[index];
        if (!node.bounds.contains(point)) {
            return false;
        }
        return node.quad >= 0 ? m_quads[node.quad].containsPoint(point, Qt::OddEvenFill)
                              : contains(node.left, point) || contains(node.right, point);
    }

    const QVector<QPolygonF>& m_quads;
    std::vector<Entry> m_entries;
    std::vector<Node> m_nodes;
};

// Cache the read-only view once. Only opaque pixels can be compared directly in
// premultiplied formats. Uncommon layouts retain QImage's pixel conversion.
struct SampledImage {
    const QImage& image;
    const int width = image.width();
    const int height = image.height();
    const QImage::Format format = image.format();
    const uchar* data = image.constBits();
    const qsizetype stride = image.bytesPerLine();
    const bool native = format == QImage::Format_RGB32 || format == QImage::Format_ARGB32 ||
                        format == QImage::Format_ARGB32_Premultiplied;

    bool contains(int x, int y) const {
        return x >= 0 && x < width && y >= 0 && y < height;
    }

    QRgb pixel(int x, int y) const {
        const auto* row = data + stride * y;
        if (native)
            return reinterpret_cast<const QRgb*>(row)[x];
        switch (format) {
        case QImage::Format_RGBA8888:
        case QImage::Format_RGBA8888_Premultiplied:
        case QImage::Format_RGBX8888: {
            const auto* channels = row + x * 4;
            return qRgba(channels[0], channels[1], channels[2],
                         format == QImage::Format_RGBX8888 ? 255 : channels[3]);
        }
        case QImage::Format_RGB888:
        case QImage::Format_BGR888: {
            const auto* channels = row + x * 3;
            return format == QImage::Format_RGB888 ? qRgb(channels[0], channels[1], channels[2])
                                                   : qRgb(channels[2], channels[1], channels[0]);
        }
        default:
            return image.pixelColor(x, y).rgba();
        }
    }
};

bool flatPixel(const SampledImage& image, const QPoint& point, QRgb& rgb) {
    rgb = image.pixel(point.x(), point.y());
    // Partially transparent premultiplied pixels cannot identify an opaque background.
    if (qAlpha(rgb) != 255) {
        return false;
    }
    const std::array<QPoint, 4> offsets{QPoint(-1, 0), QPoint(1, 0), QPoint(0, -1), QPoint(0, 1)};
    return std::all_of(offsets.begin(), offsets.end(), [&](const QPoint& offset) {
        const QPoint neighbor = point + offset;
        if (!image.contains(neighbor.x(), neighbor.y())) {
            return true;
        }
        const QRgb other = image.pixel(neighbor.x(), neighbor.y());
        return qAlpha(other) == 255 && std::abs(qRed(rgb) - qRed(other)) <= 18 &&
               std::abs(qGreen(rgb) - qGreen(other)) <= 18 &&
               std::abs(qBlue(rgb) - qBlue(other)) <= 18;
    });
}

template <typename SampleExterior>
QRgb dominantColor(const BackgroundSample* samples, int count, SampleExterior sampleExterior) {
    const QRgb first = samples[0].rgb;
    if (std::all_of(samples, samples + count,
                    [first](const BackgroundSample& entry) { return entry.rgb == first; })) {
        return first;
    }
    struct ColorCluster {
        int weight = 0;
        std::array<double, 3> sum{};

        void add(const BackgroundSample& sample) {
            weight += sample.weight;
            for (std::size_t i = 0; i < sum.size(); ++i) {
                sum[i] += static_cast<double>(sample.lab[i]) * sample.weight;
            }
        }

        std::array<float, 3> center() const {
            return {static_cast<float>(sum[0] / weight), static_cast<float>(sum[1] / weight),
                    static_cast<float>(sum[2] / weight)};
        }
    };
    // Keep each bin narrower than the clustering radius in OKLab. A coarse RGB bin can
    // combine black and near-black samples whose RGB average is too far from either color.
    const auto channelBin = [](float value) {
        const int bin = static_cast<int>(std::floor(value / (kColorRadius / 2.0f)));
        // Each OKLab coordinate of an sRGB pixel fits in one signed bin byte.
        return static_cast<quint32>(bin) & 0xffu;
    };
    QHash<quint32, ColorCluster> histogram;
    histogram.reserve(count);
    for (int i = 0; i < count; ++i) {
        const auto& entry = samples[i];
        const auto& [lightness, a, b] = entry.lab;
        const quint32 key = (channelBin(lightness) << 16) | (channelBin(a) << 8) | channelBin(b);
        histogram[key].add(entry);
    }
    auto seeds = histogram.keys();
    constexpr qsizetype maxSeeds = 4;
    const auto seedEnd = seeds.begin() + std::min(maxSeeds, seeds.size());
    std::partial_sort(seeds.begin(), seedEnd, seeds.end(), [&](quint32 lhs, quint32 rhs) {
        const int leftWeight = histogram.constFind(lhs)->weight;
        const int rightWeight = histogram.constFind(rhs)->weight;
        return leftWeight != rightWeight ? leftWeight > rightWeight : lhs < rhs;
    });
    struct Candidate {
        std::array<float, 3> lab;
        QRgb rgb;
    };
    std::array<Candidate, maxSeeds> winners;
    std::size_t winnerCount = 0;
    int bestSupport = -1;
    for (auto seed = seeds.begin(); seed != seedEnd; ++seed) {
        auto lab = histogram.constFind(*seed)->center();
        // Fixed mean-shift steps merge compression noise across quantization boundaries.
        for (int step = 0; step < 2; ++step) {
            ColorCluster cluster;
            for (int i = 0; i < count; ++i) {
                const auto& sample = samples[i];
                if (colorDistanceSquared(sample.lab, lab) <= kColorRadiusSquared) {
                    cluster.add(sample);
                }
            }
            if (cluster.weight == 0) {
                break;
            }
            lab = cluster.center();
        }
        int support = 0;
        float nearestDistance = std::numeric_limits<float>::max();
        QRgb representative = first;
        for (int i = 0; i < count; ++i) {
            const float distance = colorDistanceSquared(samples[i].lab, lab);
            if (distance <= kColorRadiusSquared) {
                support += samples[i].weight;
                // Return an observed color, not the mean of distinct background blocks.
                if (distance < nearestDistance ||
                    (distance == nearestDistance && samples[i].rgb < representative)) {
                    nearestDistance = distance;
                    representative = samples[i].rgb;
                }
            }
        }
        if (support > bestSupport) {
            bestSupport = support;
            winnerCount = 0;
        }
        if (support == bestSupport)
            winners[winnerCount++] = {lab, representative};
    }

    // Several seeds can converge on the same representative. Only a tie between
    // different colors can justify sampling the perimeter and querying the spatial index.
    const auto tied = std::span(winners).first(winnerCount);
    QRgb bestRgb = tied.front().rgb;
    if (std::ranges::all_of(tied, [bestRgb](const Candidate& c) { return c.rgb == bestRgb; }))
        return bestRgb;

    const auto exterior = sampleExterior();
    int bestExteriorSupport = -1;
    for (const auto& candidate : tied) {
        int support = 0;
        for (const auto& sample : exterior) {
            if (colorDistanceSquared(sample.lab, candidate.lab) <= kColorRadiusSquared)
                support += sample.weight;
        }
        if (support > bestExteriorSupport ||
            (support == bestExteriorSupport && candidate.rgb < bestRgb)) {
            bestExteriorSupport = support;
            bestRgb = candidate.rgb;
        }
    }
    return bestRgb;
}

// Pixel coordinates are nonnegative. Reserve zero for empty slots and keep the
// full coordinate on collisions, even for very wide screenshots.
class BackgroundPixels {
  public:
    bool insert(QPoint pixel) {
        const quint64 key =
            (static_cast<quint64>(pixel.y()) << 32) + static_cast<quint32>(pixel.x()) + 1;
        constexpr auto bits = std::bit_width(capacity - 1);
        auto slot = static_cast<std::size_t>((key * 11400714819323198485ULL) >> (64 - bits));
        while (m_keys[slot] != 0) {
            if (m_keys[slot] == key)
                return false;
            slot = (slot + 1) & (capacity - 1);
        }
        m_keys[slot] = key;
        return true;
    }

  private:
    static constexpr auto capacity = std::bit_ceil(2U * kMaxBackgroundSamples);
    std::array<quint64, capacity> m_keys{};
};

template <typename GetRegions>
QColor estimateBackground(const SampledImage& pixels, const QPolygonF& quad, GetRegions getRegions,
                          const QColor& sourceInk = {}) {
    const auto& source = pixels.image;
    if (!quadIntersectsImage(quad, source.size())) {
        return {};
    }
    std::array<BackgroundSample, kMaxBackgroundSamples> samples;
    int count = 0;
    BackgroundPixels visited;
    // The same few opaque colors often alternate at glyph edges. Only reuse exact
    // RGB matches. A collision just replaces the cached conversion.
    std::array<QRgb, 32> keys{};
    std::array<std::array<float, 3>, 32> labs;
    const auto labFor = [&](QRgb rgb) {
        const auto slot = (rgb * 2654435761U) >> 27;
        if (keys[slot] != rgb) {
            keys[slot] = rgb;
            labs[slot] = perceptualColor(rgb);
        }
        return labs[slot];
    };
    const auto sample = [&](const QPointF& point, const TextRegionIndex::Neighborhood* neighbors) {
        if (point.x() < 0 || point.y() < 0 || point.x() >= pixels.width ||
            point.y() >= pixels.height) {
            return;
        }
        const QPoint pixel(static_cast<int>(point.x()), static_cast<int>(point.y()));
        if ((neighbors && neighbors->contains(pixel)) || !visited.insert(pixel))
            return;
        QRgb rgb;
        const bool flat = flatPixel(pixels, pixel, rgb);
        if (qAlpha(rgb) == 0) {
            return;
        }
        if (qAlpha(rgb) != 255) {
            // QImage handles premultiplied and uncommon formats without converting the frame.
            rgb = source.pixelColor(pixel).rgb();
        }
        samples[static_cast<std::size_t>(count++)] = {rgb, labFor(rgb), flat ? 4 : 1};
    };
    const bool clipped = !QRectF(source.rect()).contains(quad.boundingRect());
    const QRectF interiorBounds =
        clipped ? quad.intersected(QPolygonF(QRectF(source.rect()))).boundingRect()
                : quad.boundingRect();
    for (int y = 0; y < kInteriorGrid; ++y) {
        for (int x = 0; x < kInteriorGrid; ++x) {
            // One sample per area cell, with row/column-dependent offsets, avoids lining every
            // observation up with periodic glyph strokes. Mirrored offsets preserve winding ties.
            const qreal xPhase = (std::min(y, kInteriorGrid - 1 - y) + 0.5) / (kInteriorGrid / 2.0);
            const qreal yPhase = (std::min(x, kInteriorGrid - 1 - x) + 0.5) / (kInteriorGrid / 2.0);
            const qreal u = (x + (x < kInteriorGrid / 2 ? xPhase : 1 - xPhase)) / kInteriorGrid;
            const qreal v = (y + (y < kInteriorGrid / 2 ? yPhase : 1 - yPhase)) / kInteriorGrid;
            const QPointF left = quad[0] * (1 - v) + quad[3] * v;
            const QPointF right = quad[1] * (1 - v) + quad[2] * v;
            const QPointF point =
                clipped ? interiorBounds.topLeft() +
                              QPointF(u * interiorBounds.width(), v * interiorBounds.height())
                        : left + (right - left) * u;
            if (!clipped || quad.containsPoint(point, Qt::OddEvenFill)) {
                sample(point, nullptr);
            }
        }
    }
    // Exterior points are at least 1.5 pixels outside the convex quad, more than
    // a pixel diagonal. Visiting the interior first cannot change deduplication.
    const auto sampleExterior = [&]() -> std::span<const BackgroundSample> {
        const int start = count;

        const QPointF center = (quad[0] + quad[1] + quad[2] + quad[3]) / 4.0;
        qreal shortEdge = std::numeric_limits<qreal>::max();
        for (int side = 0; side < 4; ++side) {
            shortEdge = std::min(shortEdge, std::hypot((quad[(side + 1) % 4] - quad[side]).x(),
                                                       (quad[(side + 1) % 4] - quad[side]).y()));
        }
        const qreal bandWidth = std::clamp(shortEdge * 0.12, 2.0, 6.0);
        const auto neighbors = getRegions().nearby(quad, 1.5 + bandWidth);
        for (int side = 0; side < 4; ++side) {
            const QPointF edge = quad[(side + 1) % 4] - quad[side];
            const qreal length = std::hypot(edge.x(), edge.y());
            QPointF normal(-edge.y() / length, edge.x() / length);
            if (QPointF::dotProduct(normal, center - quad[side]) > 0) {
                normal = -normal;
            }
            const int positions =
                static_cast<int>(std::clamp(length / 2.0, 4.0, double(kSamplesPerSide)));
            for (int band = 0; band < 3; ++band) {
                const qreal distance = 1.5 + band * bandWidth / 2.0;
                for (int i = 0; i < positions; ++i) {
                    sample(quad[side] + edge * ((i + 0.5) / positions) + normal * distance,
                           &neighbors);
                }
            }
        }
        return {samples.data() + start, static_cast<std::size_t>(count - start)};
    };
    if (count > 0) {
        auto* interior = samples.data();
        int interiorCount = count;
        if (sourceInk.isValid()) {
            // Thick caption strokes can be the largest flat cluster, especially on photos.
            // The text detector can distinguish faint ink from a background within the
            // compression radius. Preserve that separation in RGB when excluding ink.
            constexpr float inkRadius = 2 * kColorRadius;
            const QRgb inkRgb = sourceInk.rgb();
            const auto ink = labFor(inkRgb);
            const auto end = std::partition(
                interior, interior + interiorCount, [&](const BackgroundSample& sample) {
                    return colorDistanceSquared(sample.lab, ink) > inkRadius * inkRadius ||
                           rgbDistance(sample.rgb, inkRgb) > kTextBackgroundTolerance;
                });
            // Keep the whole sample set if only isolated outliers remain.
            const int remaining = static_cast<int>(end - interior);
            if (remaining * 8 >= interiorCount)
                interiorCount = remaining;
        }
        return QColor::fromRgb(dominantColor(interior, interiorCount, sampleExterior));
    }
    const auto exterior = sampleExterior();
    if (!exterior.empty()) {
        return QColor::fromRgb(dominantColor(exterior.data(), count,
                                             [] { return std::span<const BackgroundSample>{}; }));
    }
    // No usable color (for example fully transparent input) must still produce a solid fill.
    return QColor(Qt::white);
}

constexpr int kTextColorSamples = 2048;
constexpr int kTextColorBins = 4096;

int rgbBin(QRgb rgb) {
    return ((qRed(rgb) >> 4) << 8) | ((qGreen(rgb) >> 4) << 4) | (qBlue(rgb) >> 4);
}

struct TextColorSample {
    QRgb rgb;
    std::array<int, 3> direction;
    quint8 weight;
    quint8 band;
    quint8 edgeBand;
    int contrast;
};

// One allocation per batch, reused for every row. No crops, masks, color-space
// conversions, random initialization, or work proportional to screenshot area.
struct TextColorScratch {
    struct Candidate {
        int x;
        int y;
        QRgb rgb;
        quint8 band;
    };
    std::array<Candidate, kTextColorSamples> candidates;
    std::array<TextColorSample, kTextColorSamples> samples;
    std::array<int, kTextColorSamples> occupiedBins;
    std::array<int, kTextColorBins> counts{};
    std::array<int, kTextColorBins> representatives{};
};

bool sameTextDirection(const std::array<int, 3>& a, const std::array<int, 3>& b) {
    return std::max({std::abs(a[0] - b[0]), std::abs(a[1] - b[1]), std::abs(a[2] - b[2])}) <= 56;
}

int histogramQuantile(const std::array<int, 256>& histogram, int rank) {
    for (int i = 0; i < 256; ++i) {
        rank -= histogram[static_cast<std::size_t>(i)];
        if (rank <= 0)
            return i;
    }
    return 255;
}

// A caption panel can end exactly at the detector box. In that case the exterior
// describes the scene behind it. Check just inside both long edges for a common panel.
QRgb captionPanel(const SampledImage& pixels, const QPolygonF& quad, QRgb knownBackground) {
    const QPointF across = quad[1] - quad[0];
    const QPointF down = quad[3] - quad[0];
    const bool vertical = QPointF::dotProduct(across, across) < QPointF::dotProduct(down, down);
    const auto& shortEdge = vertical ? across : down;
    const qreal shortLength = std::hypot(shortEdge.x(), shortEdge.y());
    const qreal inset = 0.75 / shortLength;
    if (inset >= 0.25)
        return 0;
    constexpr int samplesPerEdge = 16;
    constexpr int allowedOutliers = 4;
    std::array<QRgb, samplesPerEdge * 2> edges{};
    std::size_t count = 0;
    int matches = 0;
    for (int i = 0; i < samplesPerEdge; ++i) {
        const qreal t = (i + 0.5) / samplesPerEdge;
        const QPointF a = quad[0] * (1 - t) + quad[vertical ? 3 : 1] * t;
        const QPointF b = quad[vertical ? 1 : 3] * (1 - t) + quad[2] * t;
        const QPointF delta = (b - a) * inset;
        for (const auto& p : {a + delta, b - delta}) {
            if (p.x() < 0 || p.x() >= pixels.width || p.y() < 0 || p.y() >= pixels.height)
                return 0;
            const auto rgb = pixels.pixel(static_cast<int>(p.x()), static_cast<int>(p.y()));
            if (qAlpha(rgb) != 255)
                return 0;
            // On a flat page a few matching samples rule out a different backing panel.
            if (knownBackground && rgbDistance(rgb, knownBackground) <= kTextBackgroundTolerance &&
                ++matches > allowedOutliers)
                return 0;
            edges[count++] = rgb;
        }
    }
    const auto middle = edges.begin() + samplesPerEdge;
    std::nth_element(edges.begin(), middle, edges.end());
    const QRgb panel = *middle;
    const auto support = std::ranges::count_if(
        edges, [panel](QRgb rgb) { return rgbDistance(rgb, panel) <= kTextBackgroundTolerance; });
    if (support < samplesPerEdge * 2 - allowedOutliers)
        return 0;

    // Table rules can cover both long edges. Confirm the panel away from the border.
    // Stagger the positions to avoid sampling the same part of every repeated stroke.
    const auto insidePanel = [&](qreal u, qreal v) {
        const auto a = quad[0] * (1 - u) + quad[vertical ? 3 : 1] * u;
        const auto b = quad[vertical ? 1 : 3] * (1 - u) + quad[2] * u;
        const auto point = a * (1 - v) + b * v;
        if (point.x() < 0 || point.x() >= pixels.width || point.y() < 0 ||
            point.y() >= pixels.height)
            return false;
        const auto rgb = pixels.pixel(static_cast<int>(point.x()), static_cast<int>(point.y()));
        return qAlpha(rgb) == 255 && rgbDistance(rgb, panel) <= kTextBackgroundTolerance;
    };
    const auto panelSupport = [&](qreal depth) {
        int hits = 0;
        for (int i = 0; i < samplesPerEdge; ++i) {
            const qreal phase = (i % 4 + 0.5) / 4;
            hits += insidePanel((i + phase) / samplesPerEdge, depth);
            hits += insidePanel((i + 1 - phase) / samplesPerEdge, 1 - depth);
        }
        return hits;
    };
    if (panelSupport(1.0 / 3) > samplesPerEdge)
        return panel;

    // Dense strokes can dominate the center. Trust the ends only where probes at
    // the same pixel depth along the long edges have passed a continuous outline.
    const auto& longEdge = vertical ? down : across;
    const qreal aspect = shortLength / std::hypot(longEdge.x(), longEdge.y());
    for (const qreal depth : {0.15, 0.20, 0.25}) {
        const qreal margin = depth * aspect;
        for (const qreal u : {margin, 1 - margin})
            for (const qreal v : {0.25, 0.5, 0.75})
                if (!insidePanel(u, v))
                    return 0;
        if (panelSupport(depth) < samplesPerEdge * 2 - allowedOutliers)
            return panel;
    }
    return 0;
}

struct TextBackground {
    QRgb rgb;
    int threshold;
    bool varied = false;
    int minGray = 0;
    int maxGray = 255;
};

std::optional<TextBackground> classifyTextBackground(const SampledImage& pixels,
                                                     const QPolygonF& quad,
                                                     const TextRegionIndex& textRegions,
                                                     TextColorScratch& scratch) {
    constexpr int maxNoise = 24;
    const QPointF center = (quad[0] + quad[1] + quad[2] + quad[3]) / 4;
    std::array<QRgb, 64> exterior{};
    scratch.counts.fill(0);
    int backgroundBin = 0;
    int exteriorCount = 0;
    const auto nearby = textRegions.nearby(quad, 2);
    for (int side = 0; side < 4; ++side) {
        const QPointF edge = quad[(side + 1) % 4] - quad[side];
        const qreal length = std::hypot(edge.x(), edge.y());
        QPointF normal(-edge.y() / length, edge.x() / length);
        if (QPointF::dotProduct(normal, center - quad[side]) > 0)
            normal = -normal;
        for (int i = 0; i < 16; ++i) {
            const QPointF p = quad[side] + edge * ((i + 0.5) / 16) + normal * 2;
            if (p.x() < 0 || p.y() < 0 || p.x() >= pixels.width || p.y() >= pixels.height)
                continue;
            const QPoint pixel(static_cast<int>(p.x()), static_cast<int>(p.y()));
            if (nearby.contains(pixel))
                continue;
            const QRgb rgb = pixels.pixel(pixel.x(), pixel.y());
            if (qAlpha(rgb) == 255) {
                exterior[static_cast<std::size_t>(exteriorCount++)] = rgb;
                const int bin = rgbBin(rgb);
                ++scratch.counts[static_cast<std::size_t>(bin)];
                scratch.representatives[static_cast<std::size_t>(bin)] = exteriorCount - 1;
                if (scratch.counts[static_cast<std::size_t>(bin)] >
                    scratch.counts[static_cast<std::size_t>(backgroundBin)])
                    backgroundBin = bin;
            }
        }
    }
    // Flat screenshot backgrounds need only a small exterior histogram. The existing interior
    // estimator handles edge-clipped regions with too little exterior evidence.
    const QRgb bg =
        exteriorCount >= 8
            ? exterior[static_cast<std::size_t>(
                  scratch.representatives[static_cast<std::size_t>(backgroundBin)])]
            : estimateBackground(pixels, quad, [&]() -> const auto& { return textRegions; }).rgb();
    std::array<int, 256> noiseHistogram{};
    for (int i = 0; i < exteriorCount; ++i)
        ++noiseHistogram[static_cast<std::size_t>(
            rgbDistance(exterior[static_cast<std::size_t>(i)], bg))];
    const int noise =
        exteriorCount >= 8 ? histogramQuantile(noiseHistogram, (exteriorCount * 3 + 3) / 4) : 0;
    if (const QRgb panel = captionPanel(pixels, quad, noise > maxNoise ? 0 : bg))
        return TextBackground{panel, kTextBackgroundTolerance};
    if (noise <= maxNoise)
        return TextBackground{bg, std::max(kTextBackgroundTolerance, noise * 2 + 4)};
    // On a photo or split panel, a second background shade can look like ink relative to
    // the dominant shade. Only consider strokes beyond the entire exterior brightness range.
    int darkest = 255, lightest = 0;
    for (int i = 0; i < exteriorCount; ++i) {
        const int gray = qGray(exterior[static_cast<std::size_t>(i)]);
        darkest = std::min(darkest, gray);
        lightest = std::max(lightest, gray);
    }
    if (darkest <= maxNoise && lightest >= 255 - maxNoise)
        return std::nullopt;
    return TextBackground{bg, maxNoise, true, darkest - maxNoise, lightest + maxNoise};
}

struct TextSampleGrid {
    QRectF bounds;
    bool clipped;
    qreal width;
    qreal height;

    static const auto& samplePhases() {
        // The phases depend only on the grid index. Preserve the original sample
        // positions across rows without computing hundreds of remainders per quad.
        static const auto phases = [] {
            std::array<QPointF, kTextColorSamples> table;
            for (std::size_t i = 0; i < table.size(); ++i) {
                const qreal index = static_cast<qreal>(i + 1);
                table[i] = {0.15 + 0.7 * std::fmod(index * 0.61803398875, 1.0),
                            0.15 + 0.7 * std::fmod(index * 0.75487766625, 1.0)};
            }
            return table;
        }();
        return phases;
    }

    void scan(const SampledImage& pixels, const QPolygonF& quad, const auto& visit) const {
        const int columns =
            std::clamp(static_cast<int>(std::min<qreal>(
                           std::ceil(width), std::sqrt(kTextColorSamples * width / height))),
                       1, kTextColorSamples);
        const int rows = std::clamp(
            static_cast<int>(std::min<qreal>(std::ceil(height), kTextColorSamples / columns)), 1,
            kTextColorSamples / columns);
        const bool dense = columns >= std::ceil(width) && rows >= std::ceil(height);
        const auto& phases = samplePhases();
        for (int y = 0; y < rows; ++y) {
            const qreal xPhase = dense ? 0.5 : phases[static_cast<std::size_t>(y)].x();
            for (int x = 0; x < columns; ++x) {
                const qreal yPhase = dense ? 0.5 : phases[static_cast<std::size_t>(x)].y();
                // Fixed, non-periodic phases avoid aligning a sparse grid with repeated glyph gaps.
                const qreal u = (x + xPhase) / columns;
                const qreal v = (y + yPhase) / rows;
                const QPointF left = quad[0] * (1 - v) + quad[3] * v;
                const QPointF right = quad[1] * (1 - v) + quad[2] * v;
                const QPointF p = clipped ? bounds.topLeft() + QPointF(u * width, v * height)
                                          : left + (right - left) * u;
                if (p.x() < 0 || p.y() < 0 || p.x() >= pixels.width || p.y() >= pixels.height ||
                    (clipped && !quad.containsPoint(p, Qt::OddEvenFill)))
                    continue;
                const QPoint pixel(static_cast<int>(p.x()), static_cast<int>(p.y()));
                const QRgb rgb = pixels.pixel(pixel.x(), pixel.y());
                // Unknown compositing backgrounds make partially transparent colors ambiguous.
                if (qAlpha(rgb) != 255)
                    continue;
                const auto band = static_cast<quint8>(
                    1U << std::min(7, static_cast<int>((width >= height ? u : v) * 8)));
                visit(pixel.x(), pixel.y(), rgb, band);
            }
        }
    }
};

struct InkFamily {
    std::array<int, 3> direction{};
    int support = 0;
    int samples = 0;
    unsigned bands = 0;
    unsigned edges = 0;
    QRgb uniformInk = 0;
};

// Evidence is local to one row. Only the fixed-size storage is reused across rows.
struct TextInkEvidence {
    TextColorScratch& scratch;
    const TextBackground& background;
    bool longLine;
    int opaqueCount = 0;
    int count = 0;
    int totalWeight = 0;
    int occupied = 0;
    static constexpr int minCoreBands = 6;
    static constexpr int minSamples = 8;
    static constexpr int coreFractionDenominator = 16;

    // Only the winning ink core can supply stroke transitions. A different color's
    // edges must never turn an otherwise continuous stripe into credible text.
    bool enoughCoverage(int coreCount, unsigned coreBands, unsigned edges) const {
        return !background.varied ||
               (coreCount * coreFractionDenominator >= opaqueCount &&
                std::popcount(coreBands) >= minCoreBands && std::popcount(edges) >= 3);
    }
    bool distributed(unsigned bands) const {
        return !longLine || std::popcount(bands) >= 2;
    }

    void add(const SampledImage& pixels, bool horizontal, int x, int y, QRgb rgb, quint8 band) {
        const QRgb bg = background.rgb;
        const int distance = rgbDistance(rgb, bg);
        if (distance <= background.threshold)
            return;
        // Read each neighbor at most once. The LCD filter always uses horizontal
        // pixels, but only transitions along the text axis count as stroke edges.
        int neighbors = 0;
        quint8 edgeBand = 0;
        const auto neighbor = [&](int nx, int ny, bool alongText) {
            if (!pixels.contains(nx, ny))
                return rgb;
            const auto other = pixels.pixel(nx, ny);
            if (qAlpha(other) != 255)
                return rgb;
            if (rgbDistance(rgb, other) <= 24)
                ++neighbors;
            else if (alongText && background.varied)
                edgeBand = band;
            return other;
        };
        const QRgb leftRgb = neighbor(x - 1, y, horizontal);
        const QRgb rightRgb = neighbor(x + 1, y, horizontal);
        const bool needVerticalEdges = background.varied && !horizontal;
        if (neighbors < 2 || needVerticalEdges)
            neighbor(x, y - 1, !horizontal);
        if (neighbors < 2 || needVerticalEdges)
            neighbor(x, y + 1, !horizontal);
        // One-pixel-wide strokes survive; isolated noise and subpixel fringes get less weight.
        // Cap contrast weighting: weak LCD edge fringes get less influence, while ordinary
        // gray ink and saturated emphasis both receive the same maximum contrast weight.
        const auto weight =
            static_cast<quint8>((neighbors >= 2 ? 2 : 1) * (distance >= 64 ? 2 : 1));
        // A three-pixel horizontal filter suppresses LCD color fringes only for family
        // classification. The output and core statistics still use untouched source pixels.
        const QRgb directionRgb =
            qRgb((qRed(leftRgb) + 2 * qRed(rgb) + qRed(rightRgb) + 2) / 4,
                 (qGreen(leftRgb) + 2 * qGreen(rgb) + qGreen(rightRgb) + 2) / 4,
                 (qBlue(leftRgb) + 2 * qBlue(rgb) + qBlue(rightRgb) + 2) / 4);
        const int directionDistance = rgbDistance(directionRgb, bg);
        if (directionDistance <= background.threshold / 2)
            return;
        const std::array<int, 3> direction{
            (qRed(directionRgb) - qRed(bg)) * 255 / directionDistance,
            (qGreen(directionRgb) - qGreen(bg)) * 255 / directionDistance,
            (qBlue(directionRgb) - qBlue(bg)) * 255 / directionDistance};
        const int bin = (((direction[0] + 255) >> 5) << 8) | (((direction[1] + 255) >> 5) << 4) |
                        ((direction[2] + 255) >> 5);
        auto& binWeight = scratch.counts[static_cast<std::size_t>(bin)];
        if (binWeight == 0)
            scratch.occupiedBins[static_cast<std::size_t>(occupied++)] = bin;
        binWeight += weight;
        scratch.representatives[static_cast<std::size_t>(bin)] = count;
        scratch.samples[static_cast<std::size_t>(count++)] = {rgb,  direction, weight,
                                                              band, edgeBand,  0};
        totalWeight += weight;
    }

    bool collect(const SampledImage& pixels, const QPolygonF& quad, const TextSampleGrid& grid) {
        scratch.counts.fill(0);
        const auto axis = quad[grid.width >= grid.height ? 1 : 3] - quad[0];
        const bool horizontal = std::abs(axis.x()) >= std::abs(axis.y());
        if (background.varied) {
            int possible = 0;
            unsigned bands = 0;
            grid.scan(pixels, quad, [&](int x, int y, QRgb rgb, quint8 band) {
                ++opaqueCount;
                const int gray = qGray(rgb);
                if (gray >= background.minGray && gray <= background.maxGray)
                    return;
                scratch.candidates[static_cast<std::size_t>(possible++)] = {x, y, rgb, band};
                bands |= band;
            });
            // Refinement can only remove candidates. Reject impossible cores before
            // reading neighbors, preserving scan order for all histogram tie breaks.
            if (possible < minSamples || possible * coreFractionDenominator < opaqueCount ||
                std::popcount(bands) < minCoreBands)
                return false;
            for (int i = 0; i < possible; ++i) {
                const auto& candidate = scratch.candidates[static_cast<std::size_t>(i)];
                add(pixels, horizontal, candidate.x, candidate.y, candidate.rgb, candidate.band);
            }
        } else {
            grid.scan(pixels, quad, [&](int x, int y, QRgb rgb, quint8 band) {
                ++opaqueCount;
                add(pixels, horizontal, x, y, rgb, band);
            });
        }
        return count >= minSamples && count * 5 <= opaqueCount * 4;
    }

    InkFamily dominantFamily() const {
        // Only occupied bins can seed a direction. Rank equal weights by ascending
        // bin number, preserving the tie order of a full histogram scan.
        auto seeds = std::span(scratch.occupiedBins).first(static_cast<std::size_t>(occupied));
        const auto top = seeds.first(std::min<std::size_t>(8, seeds.size()));
        std::partial_sort(seeds.begin(), seeds.begin() + static_cast<std::ptrdiff_t>(top.size()),
                          seeds.end(), [&](int a, int b) {
                              const int left = scratch.counts[static_cast<std::size_t>(a)];
                              const int right = scratch.counts[static_cast<std::size_t>(b)];
                              return left != right ? left > right : a < b;
                          });
        std::array<std::array<int, 3>, 4> directions{};
        int directionCount = 0;
        InkFamily best;
        for (int seed : top) {
            if (directionCount == 4)
                break;
            const auto sampleIndex = scratch.representatives[static_cast<std::size_t>(seed)];
            const auto& representative = scratch.samples[static_cast<std::size_t>(sampleIndex)];
            const auto& direction = representative.direction;
            if (std::any_of(
                    directions.begin(), directions.begin() + directionCount,
                    [&](const auto& previous) { return sameTextDirection(previous, direction); }))
                continue;
            directions[static_cast<std::size_t>(directionCount++)] = direction;
            InkFamily family{direction};
            family.uniformInk = representative.rgb;
            // A single bin spans 32 values per channel, inside the tolerance of 56.
            for (int i = 0; i < count; ++i) {
                const auto& sample = scratch.samples[static_cast<std::size_t>(i)];
                if (occupied != 1 && !sameTextDirection(sample.direction, direction))
                    continue;
                ++family.samples;
                family.support += sample.weight;
                family.bands |= sample.band;
                family.edges |= sample.edgeBand;
                if (sample.rgb != family.uniformInk)
                    family.uniformInk = 0;
            }
            if (family.support == totalWeight)
                return family;
            if (family.support > best.support)
                best = family;
        }
        return best;
    }

    int projectContrast(const InkFamily& family) {
        const auto& bestDirection = family.direction;
        const QRgb bg = background.rgb;
        // Select the color family BEFORE contrast refinement, so a red minority cannot displace
        // gray body text just because its contrast is stronger. Grouping by background-relative
        // direction keeps antialiased shades of the same ink together without iterative k-means.
        std::array<int, 256> contrastHistogram{};
        const int projectionScale =
            std::abs(bestDirection[0]) + std::abs(bestDirection[1]) + std::abs(bestDirection[2]);
        for (int i = 0; i < count; ++i) {
            auto& sample = scratch.samples[static_cast<std::size_t>(i)];
            if (sameTextDirection(sample.direction, bestDirection)) {
                // Use all channels along the selected color direction, rather than favoring an
                // extreme single channel from a ClearType fringe when choosing stroke interiors.
                sample.contrast = std::clamp(((qRed(sample.rgb) - qRed(bg)) * bestDirection[0] +
                                              (qGreen(sample.rgb) - qGreen(bg)) * bestDirection[1] +
                                              (qBlue(sample.rgb) - qBlue(bg)) * bestDirection[2]) /
                                                 projectionScale,
                                             0, 255);
                contrastHistogram[static_cast<std::size_t>(sample.contrast)] += sample.weight;
            } else {
                // Core thresholds are nonnegative. Exclude nonmembers from all remaining passes.
                sample.contrast = -1;
            }
        }
        return histogramQuantile(contrastHistogram, (family.support * 3 + 3) / 4);
    }

    QColor strokeColor(int coreThreshold) const {
        scratch.counts.fill(0);
        int bestBin = 0;
        for (int i = 0; i < count; ++i) {
            const auto& sample = scratch.samples[static_cast<std::size_t>(i)];
            if (sample.contrast < coreThreshold)
                continue;
            const int bin = rgbBin(sample.rgb);
            scratch.counts[static_cast<std::size_t>(bin)] += sample.weight;
            scratch.representatives[static_cast<std::size_t>(bin)] = i;
            if (scratch.counts[static_cast<std::size_t>(bin)] >
                scratch.counts[static_cast<std::size_t>(bestBin)])
                bestBin = bin;
        }
        const QRgb seed = scratch
                              .samples[static_cast<std::size_t>(
                                  scratch.representatives[static_cast<std::size_t>(bestBin)])]
                              .rgb;
        int support = 0, red = 0, green = 0, blue = 0;
        int coreCount = 0;
        unsigned coreBands = 0, coreEdges = 0;
        for (int i = 0; i < count; ++i) {
            const auto& sample = scratch.samples[static_cast<std::size_t>(i)];
            if (sample.contrast >= coreThreshold && rgbDistance(sample.rgb, seed) <= 24) {
                ++coreCount;
                coreBands |= sample.band;
                coreEdges |= sample.edgeBand;
                support += sample.weight;
                red += qRed(sample.rgb) * sample.weight;
                green += qGreen(sample.rgb) * sample.weight;
                blue += qBlue(sample.rgb) * sample.weight;
            }
        }
        // Require a strong, widely distributed core before trusting ink on a varied background.
        if (support < 6 || !enoughCoverage(coreCount, coreBands, coreEdges))
            return {};
        const QRgb mean = qRgb((red + support / 2) / support, (green + support / 2) / support,
                               (blue + support / 2) / support);
        if (mean == seed)
            return QColor::fromRgb(seed);
        QRgb representative = seed;
        int nearest = 256;
        for (int i = 0; i < count; ++i) {
            const auto& sample = scratch.samples[static_cast<std::size_t>(i)];
            if (sample.contrast < coreThreshold)
                continue;
            const int distance = rgbDistance(sample.rgb, mean);
            if (distance < nearest || (distance == nearest && sample.rgb < representative)) {
                nearest = distance;
                representative = sample.rgb;
            }
        }
        return QColor::fromRgb(representative);
    }

    QColor selectColor() {
        const auto family = dominantFamily();
        // Small LCD glyphs can split into many directions. Accept a distributed fifth
        // of the weight only if the stroke interiors also support the winning color.
        if (family.support < 12 || family.support * 5 < totalWeight || !distributed(family.bands))
            return {};
        // Identical source colors have identical projections. Every member of a
        // uniform family belongs to the core, even across multiple direction bins.
        if (family.uniformInk)
            return enoughCoverage(family.samples, family.bands, family.edges)
                       ? QColor::fromRgb(family.uniformInk)
                       : QColor();
        return strokeColor(projectContrast(family));
    }
};

QColor estimateTextColor(const SampledImage& pixels, const QPolygonF& quad,
                         const TextRegionIndex& textRegions, TextColorScratch& scratch) {
    if (!quadIntersectsImage(quad, pixels.image.size()))
        return {};
    const auto background = classifyTextBackground(pixels, quad, textRegions, scratch);
    if (!background)
        return {};
    const QRectF imageBounds(pixels.image.rect());
    const QRectF quadBounds = quad.boundingRect();
    const bool clipped = !imageBounds.contains(quadBounds);
    const QRectF bounds = quadBounds.intersected(imageBounds);
    const qreal width =
        clipped ? bounds.width() : std::hypot((quad[1] - quad[0]).x(), (quad[1] - quad[0]).y());
    const qreal height =
        clipped ? bounds.height() : std::hypot((quad[3] - quad[0]).x(), (quad[3] - quad[0]).y());
    if (width < 1 || height < 1)
        return {};
    const TextSampleGrid grid{bounds, clipped, width, height};
    TextInkEvidence evidence{scratch, *background, std::max(width, height) >= 48};
    if (!evidence.collect(pixels, quad, grid))
        return {};
    return evidence.selectColor();
}

qreal edgeLength(const QPointF& first, const QPointF& second) {
    return std::hypot(second.x() - first.x(), second.y() - first.y());
}

// Erasure is derived in source pixels, independently of recognition/selection and text fitting.
// Offset the edges, not the corners radially: a long line needs the same vertical coverage as a
// short one. The extra pixel protects the outer antialiasing fringe and QRegion's rounding.
QPolygonF eraseQuad(const QPolygonF& quad) {
    if (!convexQuad(quad)) {
        return quad;
    }
    const qreal width = std::max(edgeLength(quad[0], quad[1]), edgeLength(quad[3], quad[2]));
    const qreal height = std::max(edgeLength(quad[0], quad[3]), edgeLength(quad[1], quad[2]));
    const qreal margin = std::clamp(std::min(width, height) * kOcrRegionExpansionFraction,
                                    kOcrRegionExpansionMinimum, kOcrRegionExpansionMaximum) +
                         1;
    const QPointF center = (quad[0] + quad[1] + quad[2] + quad[3]) / 4;
    std::array<QPointF, 4> normals;
    for (int side = 0; side < 4; ++side) {
        const QPointF edge = quad[(side + 1) % 4] - quad[side];
        QPointF normal(-edge.y(), edge.x());
        normal /= std::hypot(normal.x(), normal.y());
        if (QPointF::dotProduct(normal, center - quad[side]) > 0)
            normal = -normal;
        normals[static_cast<std::size_t>(side)] = normal;
    }
    QPolygonF expanded;
    expanded.reserve(4);
    for (int corner = 0; corner < 4; ++corner) {
        const QPointF a = normals[static_cast<std::size_t>((corner + 3) % 4)];
        const QPointF b = normals[static_cast<std::size_t>(corner)];
        // Bound the miter for malformed, extremely acute detector quads.
        const qreal denominator = std::max<qreal>(0.25, 1 + QPointF::dotProduct(a, b));
        expanded.push_back(quad[corner] + (a + b) * (margin / denominator));
    }
    return expanded;
}

QPointF imagePointForCanvasPoint(const QPointF& point, const QRectF& canvasRect,
                                 const QSize& pixelSize) {
    return QPointF((point.x() - canvasRect.left()) * pixelSize.width() / canvasRect.width(),
                   (point.y() - canvasRect.top()) * pixelSize.height() / canvasRect.height());
}

QPolygonF colorSampleQuad(const QPolygonF& input, const QRectF& canvas, const QSize& size) {
    if (input.size() != 4)
        return {};
    QPolygonF quad;
    quad.reserve(4);
    for (const auto& point : input)
        quad.push_back(imagePointForCanvasPoint(point, canvas, size));
    return convexQuad(quad) ? quad : QPolygonF{};
}

// The caller may already occupy a single-thread pool. Never queue work there
// and wait for it. Both phases and concurrent exports share this helper budget.
constexpr int kMaxColorHelpers = 3;
QSemaphore& colorHelperBudget() {
    static QSemaphore available(std::clamp(QThread::idealThreadCount() - 1, 0, kMaxColorHelpers));
    return available;
}

template <typename Process>
void processColorBatches(qsizetype count, qsizetype threshold, const Process& process) {
    if (count < threshold) {
        process(0, count);
        return;
    }
    auto& budget = colorHelperBudget();
    const int helpers = budget.available();
    if (helpers == 0 || !budget.tryAcquire(helpers)) {
        process(0, count);
        return;
    }
    QSemaphoreReleaser release(budget, helpers);
    std::array<std::jthread, kMaxColorHelpers> threads;
    const qsizetype batch = count / (helpers + 1);
    qsizetype begin = 0;
    for (int i = 0; i < helpers; ++i) {
        try {
            threads[static_cast<std::size_t>(i)] = std::jthread([&process, begin, batch] {
                snow_shot::platform::applyApplicationQoSToCurrentThread();
                process(begin, begin + batch);
            });
        } catch (const std::system_error&) {
            // A failed thread launch leaves its batch for the caller.
            break;
        }
        begin += batch;
    }
    process(begin, count);
    // jthread joins before the budget is returned and results are published.
}

QPolygon imagePolygonForQuad(const QPolygonF& quad, const QRectF& canvasRect,
                             const QSize& pixelSize, bool expand,
                             bool requireIntersection = false) {
    if (!finitePolygon(quad)) {
        return {};
    }
    QPolygonF pixels;
    pixels.reserve(quad.size());
    for (const QPointF& point : quad) {
        const QPointF pixel = imagePointForCanvasPoint(point, canvasRect, pixelSize);
        if (!finitePoint(pixel)) {
            return {};
        }
        pixels.push_back(pixel);
    }
    if (requireIntersection && !quadIntersectsImage(pixels, pixelSize)) {
        return {};
    }
    const QPolygonF polygon = expand ? eraseQuad(pixels) : pixels;
    return clippedPolygon(polygon, pixelSize);
}

QRegion imageEraseRegion(const ScreenshotOcrLine& line, const QRectF& canvasRect,
                         const QSize& pixelSize, bool solidFill) {
    const bool hasSourceRows = line.smartMergeTranslation && !line.sourceLineQuads.isEmpty();
    const QPolygon block =
        imagePolygonForQuad(line.quad, canvasRect, pixelSize, !hasSourceRows, solidFill);
    QRegion region(block);
    // Fill the paragraph interior, including gaps. Only the original OCR rows need the
    // extra source-pixel margin for glyphs protruding beyond their detection boxes.
    if (hasSourceRows && !block.isEmpty()) {
        for (const auto& row : line.sourceLineQuads)
            region += QRegion(imagePolygonForQuad(row, canvasRect, pixelSize, true, solidFill));
    }
    return region;
}

} // namespace

bool ScreenshotOcrColorCache::matchesSourceRows(const QVector<ScreenshotOcrLine>& lines) const {
    qsizetype index = 0;
    const auto matches = [&](const QPolygonF& quad) {
        return index < m_sourceRows.size() && m_sourceRows.at(index++).quad == quad;
    };
    for (const auto& line : lines) {
        if (line.sourceLineQuads.isEmpty()) {
            if (!matches(line.quad))
                return false;
        } else {
            for (const auto& quad : line.sourceLineQuads)
                if (!matches(quad))
                    return false;
        }
    }
    return index == m_sourceRows.size();
}

void ScreenshotOcrColorCache::applyTextColors(QVector<ScreenshotOcrLine>& lines,
                                              RowOrder order) const {
    qsizetype next = 0;
    for (qsizetype i = 0; i < lines.size(); ++i) {
        const auto& line = lines.at(i);
        QColor ink;
        const qsizetype count = line.sourceLineQuads.size();
        bool rowsChanged = line.sourceLineTextColors.size() != count;
        const auto rowAt = [&](qsizetype j) -> const SourceRow& {
            const auto index =
                order == RowOrder::Reordered ? lines.at(i).sourceLineIndices.at(j) : next + j;
            return m_sourceRows.at(index);
        };
        if (count == 0) {
            ink = m_sourceRows.at(next).ink;
        } else {
            // Preserve the first largest valid row even when the translation reorders rows.
            qreal largest = -1;
            for (qsizetype j = 0; j < count; ++j) {
                const auto& row = rowAt(j);
                rowsChanged = rowsChanged || line.sourceLineTextColors.at(j) != row.ink;
                if (row.ink.isValid() && row.area > largest) {
                    largest = row.area;
                    ink = row.ink;
                }
            }
        }
        if (rowsChanged || line.sourceTextColor != ink ||
            (order == RowOrder::Fresh && line.blurredBackground != ScreenshotOcrLuminanceRange{})) {
            auto& output = lines[i];
            output.sourceTextColor = ink;
            output.blurredBackground = {};
            if (rowsChanged) {
                output.sourceLineTextColors.resize(count);
                for (qsizetype j = 0; j < count; ++j)
                    output.sourceLineTextColors[j] = rowAt(j).ink;
            }
        }
        next += std::max<qsizetype>(1, count);
    }
}

void prepareScreenshotOcrTextColors(ScreenshotOcrPresentation& presentation, const QImage& source,
                                    const QRectF& canvasRect, const std::atomic_bool* cancelled) {
    const auto isCancelled = [&] {
        return cancelled && cancelled->load(std::memory_order_relaxed);
    };
    if (isCancelled())
        return;
    auto& cache = presentation.colorCache;
    auto& lines = presentation.lines;
    const QRectF canvas = canvasRect.normalized();
    const bool valid = !source.isNull() && canvas.isValid() && !canvas.isEmpty() &&
                       finitePoint(canvas.topLeft()) && finitePoint(canvas.bottomRight());
    if (!valid || lines.isEmpty()) {
        cache.m_textColorImageKey = 0;
        cache.m_sourceRows.clear();
        for (auto& line : lines) {
            line.sourceTextColor = QColor();
            line.sourceLineTextColors.clear();
            line.blurredBackground = {};
        }
        return;
    }
    if (cache.m_textColorImageKey == source.cacheKey() && cache.m_textColorCanvasRect == canvas) {
        const bool reordered = !cache.matchesSourceRows(lines);
        if (!reordered || (!lines.constFirst().sourceLineIndices.isEmpty() &&
                           snow_shot::presentation::matchesOcrSourcePartition(
                               lines, cache.m_sourceRows.size(), [&](int index) -> const auto& {
                                   return cache.m_sourceRows.at(index).quad;
                               }))) {
            using Order = ScreenshotOcrColorCache::RowOrder;
            cache.applyTextColors(lines, reordered ? Order::Reordered : Order::Cached);
            return;
        }
    }

    QVector<ScreenshotOcrColorCache::SourceRow> rows;
    QVector<QPolygonF> quads;
    rows.reserve(lines.size());
    quads.reserve(lines.size());
    const auto append = [&](const QPolygonF& input) {
        quads.push_back(colorSampleQuad(input, canvas, source.size()));
        const auto bounds = quads.constLast().boundingRect();
        rows.push_back({input, {}, bounds.width() * bounds.height()});
    };
    for (const auto& line : std::as_const(lines)) {
        if (isCancelled())
            return;
        if (line.sourceLineQuads.isEmpty())
            append(line.quad);
        else
            for (const auto& quad : line.sourceLineQuads)
                append(quad);
    }
    const SampledImage pixels{source};
    const TextRegionIndex textRegions(quads, source.rect());
    // Detach once before handing out disjoint slots. Publish only after all batches join.
    auto* samples = rows.data();
    processColorBatches(quads.size(), 64, [&](qsizetype first, qsizetype last) {
        auto scratch = std::make_unique_for_overwrite<TextColorScratch>();
        for (qsizetype index = first; index < last; ++index) {
            if (isCancelled())
                return;
            samples[index].ink = estimateTextColor(pixels, quads.at(index), textRegions, *scratch);
        }
    });
    if (isCancelled())
        return;
    cache.m_sourceRows = std::move(rows);
    cache.m_textColorCanvasRect = canvas;
    cache.m_textColorImageKey = source.cacheKey();
    cache.applyTextColors(lines, ScreenshotOcrColorCache::RowOrder::Fresh);
}

void prepareScreenshotOcrFillColors(ScreenshotOcrPresentation& presentation, const QImage& source,
                                    const QRectF& canvasRect, bool backgroundFill,
                                    const std::atomic_bool* cancelled) {
    if (cancelled && cancelled->load(std::memory_order_relaxed))
        return;
    const QRectF normalized = canvasRect.normalized();
    const auto& lines = std::as_const(presentation.lines);
    const bool hasSolidFill =
        backgroundFill || std::ranges::any_of(lines, &ScreenshotOcrLine::smartMergeTranslation);
    const bool valid =
        hasSolidFill && !source.isNull() && normalized.isValid() && !normalized.isEmpty();
    auto& cache = presentation.colorCache;
    if (!valid) {
        presentation.solidBackgroundFill = backgroundFill;
        cache.m_fillColorImageKey = 0;
        cache.m_fillColorGeometry.clear();
        for (qsizetype index = 0; index < presentation.lines.size(); ++index) {
            if (presentation.lines.at(index).backgroundFillColor.isValid() &&
                !presentation.lines.at(index).smartMergeTranslation)
                presentation.lines[index].backgroundFillColor = QColor();
        }
        return;
    }

    // Moving even one quad can change other lines' exterior evidence. A pure
    // ink or fill-policy change affects only the corresponding solid lines.
    auto& geometry = cache.m_fillColorGeometry;
    const bool sameGeometry =
        cache.m_fillColorImageKey == source.cacheKey() &&
        cache.m_fillColorCanvasRect == normalized &&
        std::equal(lines.cbegin(), lines.cend(), geometry.cbegin(), geometry.cend(),
                   [](const auto& line, const auto& entry) { return line.quad == entry.quad; });
    const auto reusable = [backgroundFill](const auto& line, const auto& entry) {
        const bool solid = backgroundFill || line.smartMergeTranslation;
        return solid == entry.solid && (!solid || line.sourceTextColor == entry.sourceTextColor) &&
               line.backgroundFillColor == entry.fill;
    };
    struct PendingFill {
        qsizetype index;
        QColor color;
    };
    std::vector<PendingFill> pending;
    if (!sameGeometry)
        pending.reserve(static_cast<std::size_t>(lines.size()));
    for (qsizetype i = 0; i < lines.size(); ++i) {
        if (!sameGeometry || !reusable(lines.at(i), geometry.at(i)))
            pending.push_back({i, {}});
    }
    if (sameGeometry && pending.empty()) {
        presentation.solidBackgroundFill = backgroundFill;
        return;
    }

    // An interior winner only needs its own projected quad. A tie or missing
    // interior samples require the entire page, including unchanged lines.
    const SampledImage pixels{source};
    QVector<QPolygonF> quads;
    std::optional<TextRegionIndex> regions;
    std::once_flag built;
    const auto getRegions = [&]() -> const TextRegionIndex& {
        std::call_once(built, [&] {
            quads.reserve(lines.size());
            for (const auto& line : lines)
                quads.push_back(colorSampleQuad(line.quad, normalized, source.size()));
            regions.emplace(quads, source.rect());
        });
        return *regions;
    };
    processColorBatches(
        static_cast<qsizetype>(pending.size()), 128, [&](qsizetype first, qsizetype last) {
            for (qsizetype i = first; i < last; ++i) {
                if (cancelled && cancelled->load(std::memory_order_relaxed))
                    return;
                auto& fill = pending[static_cast<std::size_t>(i)];
                const auto& line = lines.at(fill.index);
                if (backgroundFill || line.smartMergeTranslation) {
                    const auto quad = colorSampleQuad(line.quad, normalized, source.size());
                    fill.color = estimateBackground(pixels, quad, getRegions, line.sourceTextColor);
                }
            }
        });
    if (cancelled && cancelled->load(std::memory_order_relaxed))
        return;

    presentation.solidBackgroundFill = backgroundFill;
    cache.m_fillColorImageKey = 0;
    if (!sameGeometry)
        geometry.resize(lines.size());
    for (const auto& fill : pending) {
        auto& line = presentation.lines[fill.index];
        line.backgroundFillColor = fill.color;
        geometry[fill.index] = {line.quad, backgroundFill || line.smartMergeTranslation,
                                line.sourceTextColor, fill.color};
    }
    cache.m_fillColorCanvasRect = normalized;
    cache.m_fillColorImageKey = source.cacheKey();
}

QImage materializeScreenshotImageSource(const ScreenshotImageSource& source,
                                        const QRectF& canvasRect, const QSize& pixelSize) {
    const QRectF normalized = canvasRect.normalized();
    if (!source.isValid() || !normalized.isValid() || normalized.isEmpty() ||
        !pixelSize.isValid() || pixelSize.isEmpty()) {
        return {};
    }
    if (source.isMaterialized() && source.materializedCanvasRect == normalized &&
        source.materializedImage.size() == pixelSize) {
        QImage image = source.materializedImage;
        if (image.format() != QImage::Format_ARGB32_Premultiplied) {
            image = snowCanvasConvertImage(image, QImage::Format_ARGB32_Premultiplied);
        }
        if (image.devicePixelRatio() != 1.0 && !snowCanvasDetachImage(image))
            return {};
        image.setDevicePixelRatio(1.0);
        return image;
    }
    QImage image = snowCanvasAllocateImage(pixelSize, QImage::Format_ARGB32_Premultiplied);
    if (image.isNull())
        return {};
    image.setDevicePixelRatio(1.0);
    image.fill(Qt::transparent);
    const qreal scaleX = pixelSize.width() / normalized.width();
    const qreal scaleY = pixelSize.height() / normalized.height();
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing, false);
    painter.setTransform(QTransform(scaleX, 0.0, 0.0, scaleY, -normalized.left() * scaleX,
                                    -normalized.top() * scaleY));
    const auto drawLayer = [&painter](const ScreenshotImageLayer& layer) {
        if (!layer.isValid()) {
            return;
        }
        const qreal sourceScaleX = layer.image.width() / layer.imageCanvasRect.width();
        const qreal sourceScaleY = layer.image.height() / layer.imageCanvasRect.height();
        const QRectF sourceRect(
            (layer.destinationCanvasRect.left() - layer.imageCanvasRect.left()) * sourceScaleX,
            (layer.destinationCanvasRect.top() - layer.imageCanvasRect.top()) * sourceScaleY,
            layer.destinationCanvasRect.width() * sourceScaleX,
            layer.destinationCanvasRect.height() * sourceScaleY);
        painter.drawImage(layer.destinationCanvasRect, layer.image, sourceRect);
    };
    if (source.isMaterialized()) {
        drawLayer(ScreenshotImageLayer{source.materializedImage, source.materializedCanvasRect,
                                       source.materializedCanvasRect.intersected(normalized)});
    } else {
        for (const ScreenshotImageLayer& layer : source.layers) {
            ScreenshotImageLayer clipped = layer;
            clipped.destinationCanvasRect = clipped.destinationCanvasRect.intersected(normalized);
            drawLayer(clipped);
        }
    }
    return image;
}

QRegion screenshotOcrFilterRegion(const ScreenshotOcrPresentation& presentation,
                                  const QRectF& canvasRect, const QSize& pixelSize) {
    const QRectF normalized = canvasRect.normalized();
    if (!normalized.isValid() || normalized.isEmpty() || !pixelSize.isValid() ||
        pixelSize.isEmpty()) {
        return {};
    }
    QRegion region;
    for (const ScreenshotOcrLine& line : presentation.lines) {
        if (line.quad.size() >= 3)
            region +=
                imageEraseRegion(line, normalized, pixelSize,
                                 presentation.solidBackgroundFill || line.smartMergeTranslation);
    }
    return region.intersected(QRect(QPoint(), pixelSize));
}

QRectF screenshotOcrFilteredImageCanvasRect(const QRectF& canvasRect, const QSize& pixelSize,
                                            const QRect& filteredPixels) {
    const QRectF normalized = canvasRect.normalized();
    if (!normalized.isValid() || normalized.isEmpty() || !pixelSize.isValid() ||
        pixelSize.width() < 1 || pixelSize.height() < 1 || filteredPixels.isEmpty()) {
        return {};
    }
    const qreal scaleX = normalized.width() / pixelSize.width();
    const qreal scaleY = normalized.height() / pixelSize.height();
    return QRectF(normalized.left() + filteredPixels.left() * scaleX,
                  normalized.top() + filteredPixels.top() * scaleY, filteredPixels.width() * scaleX,
                  filteredPixels.height() * scaleY);
}

QImage renderScreenshotOcrFilteredImage(const QImage& source, const QRectF& canvasRect,
                                        const ScreenshotOcrPresentation& presentation,
                                        const QColor& backgroundColor, qreal devicePixelRatio,
                                        QRect* filteredPixels,
                                        SnowCanvasRegionFilterScratch* scratch) {
    if (filteredPixels != nullptr) {
        *filteredPixels = {};
    }
    const QRectF normalized = canvasRect.normalized();
    if (source.isNull() || !normalized.isValid() || normalized.isEmpty()) {
        return {};
    }
    const QRect imageRect(QPoint(0, 0), source.size());

    SnowCanvasRegionFilterParameters parameters;
    parameters.type = SnowCanvasFilterType::GaussianBlur;
    parameters.strength = 1.0;
    parameters.logicalSigma = 8.0;
    parameters.devicePixelRatio = std::max<qreal>(1.0, devicePixelRatio);
    // Filtered output only depends on source pixels within this radius, so it
    // sizes both the cluster merge margin and the crop margin.
    const int support = snowCanvasRegionFilterSupportPixels(parameters);

    struct Cluster {
        QRegion region;
        QRect expandedBounds;
    };
    struct SolidRegion {
        QRegion region;
        QColor color;
    };
    std::vector<SolidRegion> solids;
    std::vector<Cluster> clusters;
    QRect crop;
    for (const ScreenshotOcrLine& line : presentation.lines) {
        if (line.quad.size() < 3) {
            continue;
        }
        const bool solidFill = presentation.solidBackgroundFill || line.smartMergeTranslation;
        if (solidFill || line.backgroundFillColor.isValid()) {
            QRegion region =
                imageEraseRegion(line, normalized, source.size(), solidFill).intersected(imageRect);
            if (!region.isEmpty()) {
                crop = crop.united(region.boundingRect());
                QColor color = line.backgroundFillColor.isValid() ? line.backgroundFillColor
                               : backgroundColor.isValid()        ? backgroundColor
                                                                  : QColor(Qt::white);
                color.setAlpha(255);
                solids.push_back({std::move(region), color});
            }
            continue;
        }
        // Quads whose support-expanded bounds never meet are filtered
        // independently; merging only spatially close quads keeps each blur
        // pass proportional to the area it actually covers.
        const QPolygon polygon = imagePolygonForQuad(line.quad, normalized, source.size(), true);
        if (polygon.isEmpty())
            continue;
        Cluster next{QRegion(polygon),
                     polygon.boundingRect().adjusted(-support, -support, support, support)};
        for (std::size_t index = 0; index < clusters.size();) {
            if (!clusters[index].expandedBounds.intersects(next.expandedBounds)) {
                ++index;
                continue;
            }
            next.region += clusters[index].region;
            next.expandedBounds = next.expandedBounds.united(clusters[index].expandedBounds);
            clusters.erase(clusters.begin() + static_cast<std::ptrdiff_t>(index));
            index = 0;
        }
        clusters.push_back(std::move(next));
    }
    for (const Cluster& cluster : clusters) {
        crop = crop.united(cluster.expandedBounds);
    }
    crop = crop.intersected(imageRect);
    if (crop.isEmpty()) {
        if (filteredPixels != nullptr) {
            *filteredPixels = imageRect;
        }
        return source.format() == QImage::Format_ARGB32_Premultiplied
                   ? source
                   : snowCanvasConvertImage(source, QImage::Format_ARGB32_Premultiplied);
    }

    QImage filtered = snowCanvasCopyImage(source, crop);
    if (filtered.format() != QImage::Format_ARGB32_Premultiplied) {
        filtered = snowCanvasConvertImage(filtered, QImage::Format_ARGB32_Premultiplied);
    }
    filtered.setDevicePixelRatio(1.0);
    // Sharing with blurInput is safe: the engine detaches destination before its
    // first write, leaving blurInput as the pristine read-side buffer.
    const QImage blurInput = clusters.empty() ? QImage() : filtered;
    // Anchoring the reduced sampling grid to the absolute image origin keeps the
    // cropped render pixel-identical to filtering the full image.
    parameters.gridOriginInImage = QPointF(-crop.left(), -crop.top());
    QRegion fillRegion;
    for (Cluster& cluster : clusters) {
        const QRegion localRegion = cluster.region.translated(-crop.topLeft());
        if (!applySnowCanvasRegionFilter(blurInput, filtered, localRegion, parameters, scratch)) {
            return {};
        }
        fillRegion += localRegion;
    }

    QPainter painter(&filtered);
    painter.setRenderHint(QPainter::Antialiasing, false);
    painter.setClipRegion(fillRegion);
    QColor blendColor = backgroundColor.isValid() ? backgroundColor : QColor(Qt::white);
    blendColor.setAlpha(qBound(0, qRound(kBackgroundBlendAmount * 255.0), 255));
    painter.fillRect(QRect(QPoint(0, 0), crop.size()), blendColor);
    // Blur always reads the immutable source. Solid regions win overlaps, and retain line order.
    for (const SolidRegion& solid : solids) {
        painter.setClipRegion(solid.region.translated(-crop.topLeft()));
        painter.fillRect(filtered.rect(), solid.color);
    }
    if (filteredPixels != nullptr) {
        *filteredPixels = crop;
    }
    return filtered;
}

ScreenshotOcrLuminanceRange ScreenshotOcrLuminanceRange::sample(const QImage& filtered,
                                                                const QRectF& rect,
                                                                const QPolygonF& quad) {
    ScreenshotOcrLuminanceRange range;
    if (quad.size() != 4 || filtered.isNull() || !rect.isValid())
        return range;
    // Sample in the quad's own axes. The filter covers a crop of the canvas.
    const SampledImage pixels{filtered};
    constexpr int grid = 4;
    for (int y = 0; y < grid; ++y) {
        const qreal v = (y + 0.5) / grid;
        const QPointF left = quad[0] * (1 - v) + quad[3] * v;
        const QPointF right = quad[1] * (1 - v) + quad[2] * v;
        for (int x = 0; x < grid; ++x) {
            const QPointF p = left + (right - left) * ((x + 0.5) / grid);
            const qreal px = (p.x() - rect.left()) / rect.width() * filtered.width();
            const qreal py = (p.y() - rect.top()) / rect.height() * filtered.height();
            if (!(px >= 0 && px < filtered.width() && py >= 0 && py < filtered.height()))
                continue;
            const int column = static_cast<int>(px);
            const int row = static_cast<int>(py);
            double luminance;
            if (pixels.native) {
                const auto rgb = pixels.pixel(column, row);
                if (qAlpha(rgb) != 255)
                    continue;
                luminance = snow_shot::presentation::opaqueLuminance(rgb);
            } else {
                // Preserve the source precision for formats wider than eight bits.
                const auto color = filtered.pixelColor(column, row);
                if (color.alpha() != 255)
                    continue;
                luminance = snow_shot::presentation::relativeLuminance(color);
            }
            range.minimum = std::min(range.minimum, luminance);
            range.maximum = std::max(range.maximum, luminance);
        }
    }
    return range;
}

bool ScreenshotOcrBackground::applyContrast(ScreenshotOcrPresentation& target) const {
    if (image.isNull() || !canvasRect.isValid() || luminance.size() != target.lines.size())
        return false;
    for (qsizetype i = 0; i < luminance.size(); ++i) {
        if (target.lines.at(i).blurredBackground != luminance.at(i))
            target.lines[i].blurredBackground = luminance.at(i);
    }
    return true;
}

ScreenshotOcrBackground renderScreenshotOcrBackground(const QImage& source,
                                                      const QRectF& canvasRect,
                                                      const ScreenshotOcrPresentation& display,
                                                      const QColor& tint,
                                                      SnowCanvasRegionFilterScratch* scratch) {
    const auto canvas = canvasRect.normalized();
    if (source.isNull() || !canvas.isValid())
        return {};
    ScreenshotOcrBackground result;
    QRect crop;
    result.image = renderScreenshotOcrFilteredImage(
        source, canvas, display, tint, std::max<qreal>(1, source.width() / canvas.width()), &crop,
        scratch);
    if (result.image.isNull())
        return {};
    result.canvasRect = screenshotOcrFilteredImageCanvasRect(canvas, source.size(), crop);
    result.luminance.resize(display.lines.size());
    if (!display.solidBackgroundFill) {
        for (qsizetype i = 0; i < display.lines.size(); ++i) {
            const auto& line = display.lines.at(i);
            if (!line.smartMergeTranslation && !line.backgroundFillColor.isValid())
                result.luminance[i] =
                    ScreenshotOcrLuminanceRange::sample(result.image, result.canvasRect, line.quad);
        }
    }
    return result;
}
