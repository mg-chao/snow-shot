#include "snow_canvas_text_paint_cache.h"

#include "snow_canvas_text_line_raster.h"
#include "snow_canvas_fill_render.h"
#include "snow_canvas_text.h"
#include "snow_canvas_text_editor_session.h"
#include "snow_canvas_text_layout.h"
#include "snow_canvas_text_render.h"

#include <QAbstractTextDocumentLayout>
#include <QCache>
#include <QElapsedTimer>
#include <QGlyphRun>
#include <QHash>
#include <QTextBlock>

#include <algorithm>
#include <limits>
#include <list>
#include <unordered_map>
#include <utility>
#include <vector>

namespace snow_canvas_text_render {
namespace {

using namespace snow_canvas_text_layout;

quint64 cacheId(SnowElementId id) {
    // The engine increments the generation of its temporary draft ID on each keystroke.
    if (id.index == std::numeric_limits<std::uint32_t>::max())
        return std::numeric_limits<quint64>::max();
    return (quint64(id.generation) << 32) | id.index;
}

struct Row {
    int block = 0;
    int index = 0;
    QString text;
    QPointF blockAnchor;
    QPointF origin;
    QRectF ink;
    double advance = 0;
    QList<QGlyphRun> runs;
    quint64 resourceId = 0;
};

struct Item {
    quint64 id = 0;
    QByteArray utf8;
    QString text;
    QFont font;
    double width = 0;
    SnowTextHorizontalAlign align{};
    RetainedDocument document;
    std::vector<Row> rows;
    std::size_t estimatedLayoutBytes = 0;
    std::uint32_t sceneIndex = std::numeric_limits<std::uint32_t>::max();
};

bool sameRuns(const QList<QGlyphRun>& a, const QList<QGlyphRun>& b, bool scaling) {
    if (a.size() != b.size())
        return false;
    for (qsizetype i = 0; i < a.size(); ++i) {
        if (a[i].flags() != b[i].flags() || a[i].glyphIndexes() != b[i].glyphIndexes())
            return false;
        if (scaling) {
            if (a[i].rawFont().familyName() != b[i].rawFont().familyName() ||
                a[i].rawFont().styleName() != b[i].rawFont().styleName())
                return false;
        } else if (a[i].rawFont() != b[i].rawFont() || a[i].positions() != b[i].positions())
            return false;
    }
    return true;
}

QRectF lineInk(const QList<QGlyphRun>& runs, QRectF bounds) {
    for (const auto& run : runs) {
        const auto font = run.rawFont();
        const auto positions = run.positions();
        const auto glyphs = run.glyphIndexes();
        for (qsizetype i = 0; i < qMin(positions.size(), glyphs.size()); ++i)
            bounds |= font.boundingRect(glyphs[i]).translated(positions[i]);
    }
    return bounds;
}

using PixelCache = QCache<quint64, LineResources>;

void updateRows(Item& item, DocumentLayout& layout, bool sameFace, bool scaling, PixelCache& pixels,
                quint64& nextResourceId) {
    auto old = std::exchange(item.rows, {});
    QMultiHash<QString, std::size_t> previous;
    if (sameFace)
        for (std::size_t i = 0; i < old.size(); ++i)
            previous.insert(old[i].text, i);
    const QTextDocument& document = layout.textDocument();
    for (QTextBlock block = document.begin(); block.isValid(); block = block.next()) {
        auto* shaped = block.layout();
        const auto blockPosition = document.documentLayout()->blockBoundingRect(block).topLeft();
        const QString paragraph = block.text();
        for (int i = 0; i < shaped->lineCount(); ++i) {
            const auto line = shaped->lineAt(i);
            if (line.textLength() == 0)
                continue;
            Row row;
            row.block = block.position();
            row.index = i;
            row.text = paragraph.mid(line.textStart(), line.textLength());
            row.blockAnchor = {line.naturalTextRect().left(), line.y() + line.ascent()};
            row.origin = blockPosition + row.blockAnchor;
            row.advance = line.naturalTextWidth();
            row.runs = line.glyphRuns();
            for (auto& run : row.runs) {
                auto positions = run.positions();
                for (auto& pos : positions)
                    pos -= row.blockAnchor;
                run.setPositions(positions);
            }
            auto it = previous.find(row.text);
            while (it != previous.end() && it.key() == row.text) {
                auto& candidate = old[it.value()];
                if (sameRuns(candidate.runs, row.runs, scaling)) {
                    row.resourceId = std::exchange(candidate.resourceId, 0);
                    if (scaling) {
                        if (auto* resource = pixels.take(row.resourceId)) {
                            resource->strokeShape = QPicture();
                            resource->recordedWidth = 0;
                            resource->distance = {};
                            pixels.insert(row.resourceId, resource,
                                          static_cast<qsizetype>(resource->bytes()));
                        }
                    } else
                        row.ink = candidate.ink;
                    previous.erase(it);
                    break;
                }
                ++it;
            }
            if (row.ink.isEmpty())
                row.ink = lineInk(row.runs, line.naturalTextRect().translated(-row.blockAnchor));
            if (!row.resourceId)
                row.resourceId = ++nextResourceId;
            item.rows.push_back(std::move(row));
        }
    }
    for (const auto& row : old)
        pixels.remove(row.resourceId);
    item.estimatedLayoutBytes = 8192u + static_cast<std::size_t>(item.text.size()) * 128u +
                                item.rows.size() * (sizeof(Row) + 512u);
}

void nativeItem(QPainter& painter, const SnowSceneDisplayItem& item, const QFont& font,
                const QRectF& localRect, double zoom) {
    drawBackground(painter, item, font, localRect, zoom);
    drawStroke(painter, item, font, localRect, zoom);
    drawContents(painter, item, font, localRect, zoom);
}

} // namespace

struct PaintCache::Storage {
    std::list<Item> items;
    std::unordered_map<quint64, std::list<Item>::iterator> byId;
    PaintQuality quality = PaintQuality::Exact;
    const SnowCanvasTextEditorSession* editor = nullptr;
    QElapsedTimer frameTime;
    bool refinedRow = false;
    QRectF refine;
    PaintStatistics stats;
    std::size_t layouts = 0;
    PixelCache pixels{PaintCache::rasterBudget};
    quint64 nextResourceId = 0;

    void erase(std::list<Item>::iterator it) {
        layouts -= it->estimatedLayoutBytes;
        for (const auto& row : it->rows)
            pixels.remove(row.resourceId);
        byId.erase(it->id);
        items.erase(it);
    }
};

PaintCache::PaintCache() : m_storage(std::make_unique<Storage>()) {}
PaintCache::~PaintCache() = default;

void PaintCache::clear() {
    m_storage = std::make_unique<Storage>();
}

void PaintCache::beginFrame(PaintQuality quality, const SnowCanvasTextEditorSession* editor) {
    m_storage->quality = quality;
    m_storage->editor = editor;
    m_storage->refinedRow = false;
    m_storage->frameTime.start();
}

PaintStatistics PaintCache::statistics() const {
    auto result = m_storage->stats;
    result.items = m_storage->items.size();
    result.layoutBytes = m_storage->layouts;
    result.retainedBytes = static_cast<std::size_t>(m_storage->pixels.totalCost());
    return result;
}

bool PaintCache::hasPendingRefinement() const {
    return !m_storage->refine.isEmpty();
}

QRectF PaintCache::takeRefinementBounds() {
    return std::exchange(m_storage->refine, {});
}

void PaintCache::prune(const SnowCanvasSceneItem* items, std::uint32_t count) {
    auto& s = *m_storage;
    if (s.items.empty())
        return;
    // Most scene revisions update a transform or an existing draft in place.
    // Build an index only when an entry was added, moved in z-order or removed.
    const auto stillPresent = [&](const Item& item) {
        return item.sceneIndex < count &&
               items[item.sceneIndex].kind == SNOW_SCENE_DISPLAY_ITEM_TEXT &&
               cacheId(items[item.sceneIndex].element_id) == item.id;
    };
    if (std::all_of(s.items.begin(), s.items.end(), stillPresent))
        return;
    QHash<quint64, std::uint32_t> index;
    for (std::uint32_t i = 0; i < count; ++i)
        if (items[i].kind == SNOW_SCENE_DISPLAY_ITEM_TEXT)
            index.insert(cacheId(items[i].element_id), i);
    for (auto it = s.items.begin(); it != s.items.end();) {
        auto current = it++;
        const auto found = index.constFind(current->id);
        if (found == index.constEnd())
            s.erase(current);
        else
            current->sceneIndex = found.value();
    }
}

void PaintCache::paint(QPainter& painter, const SnowSceneDisplayItem& item, const QFont& font,
                       const QRectF& localRect, double zoom) {
    auto& s = *m_storage;
    const auto id = cacheId(item.element_id);
    if (item.font_size <= 0 || item.text_utf8_len == 0 || !painter.device() ||
        item.text_utf8_len > kRenderCacheByteLimit / 64) {
        if (auto found = s.byId.find(id); found != s.byId.end())
            s.erase(found->second);
        nativeItem(painter, item, font, localRect, zoom);
        return;
    }
    auto [found, inserted] = s.byId.try_emplace(id);
    if (inserted) {
        s.items.emplace_front();
        found->second = s.items.begin();
        s.items.front().id = id;
    } else
        s.items.splice(s.items.begin(), s.items, found->second);
    auto& entry = s.items.front();
    s.layouts -= entry.estimatedLayoutBytes;
    auto* draft = s.editor ? s.editor->documentForSceneItem(item) : nullptr;
    const QByteArrayView bytes(item.text_utf8, item.text_utf8_len);
    const bool changedText = entry.utf8 != bytes;
    if (changedText) {
        entry.utf8 = bytes.toByteArray();
        entry.text = QString::fromUtf8(bytes);
    }
    const auto resolution = resolveFont(font, item, 1);
    const double width = qMax(1.0, item.width) / resolution.scale;
    const bool changed = changedText || entry.font != resolution.font || entry.width != width ||
                         entry.align != item.text_horizontal_align;
    auto layout =
        createDocumentLayout(item, font, zoom, entry.text, true, draft ? draft : &entry.document);
    if (changed) {
        QFont comparable = entry.font;
        comparable.setPixelSize(resolution.font.pixelSize());
        const bool scaling = entry.font.pixelSize() != resolution.font.pixelSize();
        updateRows(entry, layout,
                   comparable == resolution.font &&
                       (!scaling || s.quality == PaintQuality::Transform),
                   scaling, s.pixels, s.nextResourceId);
        entry.font = resolution.font;
        entry.width = width;
        entry.align = item.text_horizontal_align;
        ++s.stats.shapedLayouts;
    } else {
        ++s.stats.layoutHits;
    }
    if (snow_canvas_fill_render::hasVisibleFill(item.fill, item.fill_style))
        drawPreparedBackground(painter, item, localRect, layout);
    painter.save();
    painter.translate(localRect.left(), localRect.top() + layout.topOffset);
    painter.scale(layout.documentToViewScale(), layout.documentToViewScale());
    const double strokeWidth = item.stroke_width / resolution.scale;
    // A native outline recording needs Qt's formatted glyph runs for this
    // paragraph only. Never shape the entire document to refine one edited row.
    DocumentLayout outlineParagraph;
    int outlineBlock = -1;
    QColor recordedColor;
    bool soft = false;
    // All strokes precede all foregrounds, including where thick adjacent lines overlap.
    for (const bool stroke : {true, false}) {
        const auto rgba = stroke ? item.stroke : item.text_color;
        if (!rgba.a || (stroke && strokeWidth <= 0))
            continue;
        const QColor color(rgba.r, rgba.g, rgba.b, rgba.a);
        const QRectF clip = painter.hasClipping() ? painter.clipBoundingRect() : QRectF();
        for (auto& row : entry.rows) {
            const double pad = stroke ? strokeWidth / 2 + 2 : 2;
            if (!clip.isEmpty() &&
                !row.ink.translated(row.origin).adjusted(-pad, -pad, pad, pad).intersects(clip))
                continue;
            auto* resource = s.pixels.object(row.resourceId);
            std::unique_ptr<LineResources> added;
            if (!resource) {
                added = std::make_unique<LineResources>();
                resource = added.get();
            }
            const auto previousCost = resource->bytes();
            auto quality = s.quality;
            if (quality == PaintQuality::Exact && stroke && resource->outline.em > 0 &&
                resource->outline.opacity == painter.opacity() &&
                resource->outline.strokeWidth == item.stroke_width &&
                qAlpha(resource->outline.color) == color.alpha() && s.frameTime.isValid() &&
                s.frameTime.elapsed() >= 4 && s.refinedRow)
                quality = PaintQuality::Transform;
            const auto block = layout.textDocument().findBlock(row.block);
            const auto line = block.layout()->lineAt(row.index);
            const auto nativeOutline = [&](const QColor& outlineColor) {
                if (outlineBlock != row.block || recordedColor != outlineColor) {
                    outlineParagraph = createDocumentLayout(item, font, 1, block.text(), false);
                    auto& document = outlineParagraph.textDocument();
                    document.setUndoRedoEnabled(false);
                    setDocumentOutline(document, outlineColor, strokeWidth);
                    (void)document.size();
                    outlineBlock = row.block;
                    recordedColor = outlineColor;
                }
                return outlineParagraph.textDocument().begin().layout()->lineAt(row.index);
            };
            painter.save();
            painter.translate(row.origin);
            const bool hadOutline = resource->outline.em > 0;
            const auto tilesBefore = s.stats.outlineTiles;
            soft |= paintLine(painter,
                              {line, row.blockAnchor, row.ink, row.advance,
                               double(resolution.font.pixelSize()), strokeWidth, item.stroke_width,
                               color, quality, stroke},
                              *resource, nativeOutline, s.stats);
            // Always finish at least one previously displayed outline per pass.
            // Cold misses caused by eviction must not starve deferred lines.
            if (hadOutline && quality == PaintQuality::Exact && s.stats.outlineTiles > tilesBefore)
                s.refinedRow = true;
            const auto cost = resource->bytes();
            if (added || cost != previousCost) {
                if (added)
                    added.release();
                else
                    s.pixels.take(row.resourceId);
                s.pixels.insert(row.resourceId, resource, static_cast<qsizetype>(cost));
            }
            painter.restore();
        }
    }
    painter.restore();
    if (soft) {
        const auto bounds = snow_scene_text_paint_bounds(&item);
        s.refine |=
            QRectF(QPointF(bounds.min_x, bounds.min_y), QPointF(bounds.max_x, bounds.max_y));
    }
    s.layouts += entry.estimatedLayoutBytes;
    while (!s.items.empty() &&
           (s.items.size() > kRenderCacheEntryLimit || s.layouts > kRenderCacheByteLimit))
        s.erase(std::prev(s.items.end()));
}

} // namespace snow_canvas_text_render
