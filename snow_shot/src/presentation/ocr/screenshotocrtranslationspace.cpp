// SPDX-License-Identifier: GPL-3.0-or-later
#include "screenshotocrtranslationspace_p.h"
#include "screenshotocrluminance.h"
#include "screenshotocrquadgeometry_p.h"

#include <QImage>
#include <algorithm>
#include <cmath>
#include <utility>

namespace snow_shot::presentation {
namespace {
using Area = TranslationSpace::Area;
using Block = TranslationSpace::Block;
constexpr auto unit = TranslationSpace::unit;
constexpr auto clearance = TranslationSpace::clearance;
// All distances and noise thresholds refer to the original 8-bit screenshot.
constexpr int tileSize = 8;
constexpr int noiseFloor = 5;     // Smaller channel steps are typical of smooth gradients.
constexpr int faintRuleLimit = 7; // Above this, even an isolated pixel is significant.
using Range = ScreenshotOcrLuminanceRange;

int difference(QRgb a, QRgb b) {
    return std::max({std::abs(qRed(a) - qRed(b)), std::abs(qGreen(a) - qGreen(b)),
                     std::abs(qBlue(a) - qBlue(b))});
}

// Cache only tiles visited by a growing block. Never downsample an edge: a single pixel
// can be a table rule. Tiles containing detail are checked exactly at the strip boundary.
class Background {
    struct Tile {
        Range light;
        bool ready = false;
        bool detail = false;
    };
    QImage image;
    const QRgb* data;
    qsizetype stride;
    int width;
    int height;
    int columns;
    QVector<Tile> tiles;
    const std::function<bool()>& cancelled;
    static constexpr int cellSize = 64;
    QVector<QRectF> reserved;
    QHash<QPoint, QVector<int>> cells;

    template <typename Visit> bool visitCells(const QRect& bounds, Visit visit) const {
        for (int y = bounds.top() / cellSize; y <= bounds.bottom() / cellSize; ++y)
            for (int x = bounds.left() / cellSize; x <= bounds.right() / cellSize; ++x)
                if (!visit(QPoint(x, y)))
                    return false;
        return true;
    }

    QRgb pixel(int x, int y) const {
        return data[y * stride + x];
    }

    // Low-amplitude noise can have the same contrast as a faint border. A repeated
    // step along the edge, with a flat run or a reversal across it, indicates a rule.
    bool faintRule(int x, int y, int dx, int dy, QRgb a, QRgb b) const {
        const auto inside = [&](int i, int j) {
            return i >= 0 && i < width && j >= 0 && j < height;
        };
        if (inside(x - dx, y - dy) && inside(x + 2 * dx, y + 2 * dy) &&
            difference(pixel(x - dx, y - dy), pixel(x + 2 * dx, y + 2 * dy)) > 2 * difference(a, b))
            return false; // A consistent slope across several pixels.
        for (int k : {-1, 1}) {
            const int i = x + k * dy;
            const int j = y + k * dx;
            if (!inside(i, j) || pixel(i, j) != a || pixel(i + dx, j + dy) != b)
                return false;
        }
        return true;
    }

    bool inspect(const QRect& bounds, Range& light, const QTransform* toUnit = nullptr,
                 const QRectF& strip = {}) const {
        for (int y = bounds.top(); y <= bounds.bottom(); ++y) {
            for (int x = bounds.left(); x <= bounds.right(); ++x) {
                const QPointF center(x + 0.5, y + 0.5);
                if (toUnit && !strip.contains(toUnit->map(center)))
                    continue;
                const QRgb rgb = pixel(x, y);
                if (qAlpha(rgb) != 255)
                    return false;
                light.include(opaqueLuminance(rgb));
                // Allow gentle gradients and small capture noise. Compare channels separately
                // so that a rule with the background's luminance is still protected.
                const auto edge = [&](int dx, int dy) {
                    const int nx = x + dx;
                    const int ny = y + dy;
                    if (nx < 0 || ny < 0 || nx >= width || ny >= height)
                        return false;
                    const QRgb other = pixel(nx, ny);
                    if (rgb == other)
                        return false;
                    const int delta = difference(rgb, other);
                    if (qAlpha(other) == 255 &&
                        (delta < noiseFloor ||
                         (delta <= faintRuleLimit && !faintRule(x, y, dx, dy, rgb, other))))
                        return false;
                    // Ink on the inside of the original box is already erased.
                    return !toUnit || !unit.contains(toUnit->map(center + QPointF(dx, dy)));
                };
                if (((toUnit || y == bounds.top()) && edge(0, -1)) ||
                    ((toUnit || x == bounds.left()) && edge(-1, 0)) || edge(1, 0) || edge(0, 1))
                    return false;
            }
        }
        return true;
    }

  public:
    Background(const QImage& source, const std::function<bool()>& stop)
        : image(source.format() == QImage::Format_RGB32 ||
                        source.format() == QImage::Format_ARGB32_Premultiplied
                    ? source
                    : source.convertToFormat(QImage::Format_ARGB32)),
          data(reinterpret_cast<const QRgb*>(image.constBits())),
          stride(image.bytesPerLine() / qsizetype(sizeof(QRgb))), width(image.width()),
          height(image.height()), columns((width + tileSize - 1) / tileSize),
          tiles(qsizetype(columns) * ((image.height() + tileSize - 1) / tileSize)),
          cancelled(stop) {}

    bool valid() const {
        return data != nullptr;
    }

    void reserve(const ScreenshotOcrLine& line, const QTransform& pixels) {
        const int index = static_cast<int>(reserved.size());
        const auto quad = pixels.map(line.quad);
        QRectF bounds;
        if (line.smartMergeTranslation && !line.sourceLineQuads.isEmpty()) {
            bounds = quad.boundingRect();
            for (const auto& row : line.sourceLineQuads)
                bounds |= ocr::eraseQuad(pixels.map(row)).boundingRect();
        } else {
            bounds = ocr::eraseQuad(quad).boundingRect();
        }
        bounds &= QRectF(image.rect());
        reserved.append(bounds);
        if (!bounds.isEmpty())
            visitCells(bounds.toAlignedRect(), [&](QPoint cell) {
                cells[cell].append(index);
                return true;
            });
    }

    bool clear(const QRectF& strip, const Block& block, const QTransform& toUnit, Range& light) {
        if (cancelled && cancelled())
            return false;
        const QRectF bounds = block.toPixels.mapRect(strip);
        if (!bounds.isValid() || !QRectF(image.rect()).contains(bounds))
            return false;
        const QRect pixels = bounds.toAlignedRect().intersected(image.rect());
        // Include blank OCR boxes too. A neighboring row can have no detectable ink,
        // but its original erase margin is still occupied.
        if (!visitCells(pixels, [&](QPoint cell) {
                const auto owners = cells.constFind(cell);
                if (owners != cells.cend()) {
                    for (int owner : *owners)
                        if (owner != block.index && reserved.at(owner).intersects(bounds))
                            return false;
                }
                return true;
            }))
            return false;
        for (int y = pixels.top() / tileSize; y <= pixels.bottom() / tileSize; ++y) {
            for (int x = pixels.left() / tileSize; x <= pixels.right() / tileSize; ++x) {
                auto& tile = tiles[y * columns + x];
                const auto box =
                    QRect(x * tileSize, y * tileSize, tileSize, tileSize).intersected(image.rect());
                if (!tile.ready) {
                    tile.detail = !inspect(box, tile.light);
                    tile.ready = true;
                }
                if (tile.detail) {
                    if (!inspect(box.intersected(pixels), light, &toUnit, strip))
                        return false;
                } else {
                    light.include(tile.light.minimum);
                    light.include(tile.light.maximum);
                }
            }
        }
        return light.readable(0) || light.readable(1);
    }
};

// Grow one edge at a time. The second axis scans the full new span, including both corners.
void grow(Background& background, const Block& block, const QTransform& toUnit, Area& area,
          bool horizontal, bool before, qreal length, qreal limit) {
    const QRectF start = area.rect;
    const auto edge = horizontal ? (before ? Qt::LeftEdge : Qt::RightEdge)
                                 : (before ? Qt::TopEdge : Qt::BottomEdge);
    Range cumulative;
    qreal distance = 0;
    int step = tileSize;
    while (distance < limit) {
        const qreal next = std::min(limit, distance + step);
        const qreal offset = before ? -next / length : 1 + distance / length;
        const qreal width = (next - distance) / length;
        const QRectF strip = horizontal ? QRectF(offset, start.top(), width, start.height())
                                        : QRectF(start.left(), offset, start.width(), width);
        auto light = cumulative;
        if (!background.clear(strip, block, toUnit, light)) {
            if (step == 1)
                break;
            step = 1;
            continue;
        }
        if (light != cumulative) {
            const qreal safe = std::max<qreal>(0, distance - clearance) / length;
            area.limits.append({edge, safe, light});
            cumulative = light;
        }
        distance = next;
    }
    const qreal amount = std::max<qreal>(0, distance - clearance) / length;
    if (horizontal) {
        if (before)
            area.rect.setLeft(-amount);
        else
            area.rect.setRight(1 + amount);
    } else if (before) {
        area.rect.setTop(-amount);
    } else {
        area.rect.setBottom(1 + amount);
    }
}

void findAreas(Background& background, Block& block, const QPolygonF& quad, const QSize& size) {
    if (!ocr::convexQuad(quad))
        return;
    block.source = quad.boundingRect();
    block.reach = block.source;
    if (!QRectF(QPointF(), size).contains(block.source) ||
        !QTransform::squareToQuad(quad, block.toPixels))
        return;
    bool valid = false;
    const auto inverse = block.toPixels.inverted(&valid);
    const qreal w = QLineF(quad[0], quad[1]).length();
    const qreal h = QLineF(quad[0], quad[3]).length();
    if (!valid || w < 1 || h < 1)
        return;
    // Limit the neighborhood on very sparse pages. Reject projections near a horizon.
    const qreal limit = std::min<qreal>(std::max(size.width(), size.height()),
                                        std::max(2 * std::max(w, h), 24 * std::min(w, h)));
    if (std::abs(block.toPixels.m13()) * (1 + limit / w) +
            std::abs(block.toPixels.m23()) * (1 + limit / h) >
        0.5)
        return;
    const auto extend = [&](Area& area, bool horizontal) {
        for (bool before : {false, true})
            grow(background, block, inverse, area, horizontal, before, horizontal ? w : h, limit);
    };
    const auto keep = [&](const Area& area) {
        if (area.rect == unit || std::ranges::any_of(block.areas, [&](const Area& old) {
                return old.rect == area.rect;
            }))
            return;
        block.areas.append(area);
        block.reach |= block.toPixels.mapRect(area.rect);
    };
    for (bool horizontal : {true, false}) {
        Area area;
        extend(area, horizontal);
        keep(area);
        extend(area, !horizontal);
        keep(area);
    }
}

} // namespace

bool TranslationSpace::matches(const QVector<ScreenshotOcrLine>& lines) const {
    return std::equal(blocks.cbegin(), blocks.cend(), lines.cbegin(), lines.cend(),
                      [](const auto& block, const auto& line) {
                          return block.quad == line.quad &&
                                 block.sourceRows == line.sourceLineQuads &&
                                 block.smartMerge == line.smartMergeTranslation;
                      });
}

bool matchesTranslationSpace(const TranslationSpace& space, const QImage& image,
                             const QRectF& canvas, const QVector<ScreenshotOcrLine>& lines) {
    return space.imageKey == image.cacheKey() && space.canvas == canvas && space.matches(lines);
}

std::shared_ptr<const TranslationSpace>
TranslationLayoutInput::resolveSpace(const std::shared_ptr<const TranslationSpace>& cached,
                                     const std::function<bool()>& cancelled) const {
    if (cached && matchesTranslationSpace(*cached, image, canvas, lines))
        return cached;
    return analyzeTranslationSpace(image, canvas, lines, cancelled);
}

std::shared_ptr<const TranslationSpace>
analyzeTranslationSpace(const QImage& image, const QRectF& canvas,
                        const QVector<ScreenshotOcrLine>& lines,
                        const std::function<bool()>& cancelled) {
    if (image.isNull() || !canvas.isValid() || lines.isEmpty() || (cancelled && cancelled()))
        return {};
    auto space = std::make_shared<TranslationSpace>();
    space->imageKey = image.cacheKey();
    space->canvas = canvas;
    auto& blocks = space->blocks;
    blocks.resize(lines.size());
    QTransform pixels;
    pixels.scale(image.width() / canvas.width(), image.height() / canvas.height());
    pixels.translate(-canvas.x(), -canvas.y());
    Background background(image, cancelled);
    if (!background.valid())
        return {};
    for (const auto& line : lines) {
        if ((cancelled && cancelled()) || !ocr::finitePolygon(line.quad) ||
            !std::ranges::all_of(line.sourceLineQuads, ocr::finitePolygon))
            return {};
        background.reserve(line, pixels);
    }
    // Index possible extensions, not just the source boxes. Non-neighboring translations
    // can then finish independently, even when their network responses are interleaved.
    QHash<QPoint, QVector<int>> cells;
    QVector<int> visited(lines.size(), -1);
    for (int i = 0; i < lines.size(); ++i) {
        if (cancelled && cancelled())
            return {};
        auto& block = blocks[i];
        block.index = i;
        block.quad = lines[i].quad;
        block.sourceRows = lines[i].sourceLineQuads;
        block.smartMerge = lines[i].smartMergeTranslation;
        findAreas(background, block, pixels.map(lines[i].quad), image.size());
        const auto bounds = block.reach.adjusted(-clearance, -clearance, clearance, clearance)
                                .intersected(QRectF(image.rect()))
                                .toAlignedRect();
        if (bounds.isEmpty())
            continue;
        constexpr int cell = 128;
        for (int y = bounds.top() / cell; y <= bounds.bottom() / cell; ++y) {
            for (int x = bounds.left() / cell; x <= bounds.right() / cell; ++x) {
                auto& indices = cells[{x, y}];
                for (int j : std::as_const(indices)) {
                    if (visited[j] == i)
                        continue;
                    visited[j] = i;
                    if (blocks[j].reach.intersects(bounds)) {
                        block.neighbors.append(j);
                        blocks[j].neighbors.append(i);
                    }
                }
                indices.append(i);
            }
        }
    }
    if (cancelled && cancelled())
        return {};
    return space;
}

} // namespace snow_shot::presentation
