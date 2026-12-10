#pragma once

#include "snow_draw_engine.h"

#include <QRectF>
#include <cstddef>
#include <memory>

class QFont;
class QPainter;
class SnowCanvasSceneItem;
class SnowCanvasWidget;
class SnowCanvasTextEditorSession;

namespace snow_canvas_text_render {

enum class PaintQuality { Exact, Transform, Edit };

struct PaintStatistics {
    std::size_t shapedLayouts = 0;
    std::size_t layoutHits = 0;
    std::size_t items = 0;
    std::size_t layoutBytes = 0;
    std::size_t foregroundLines = 0;
    std::size_t foregroundTiles = 0;
    std::size_t outlineBuilds = 0;
    std::size_t outlineTiles = 0;
    std::size_t distanceFields = 0;
    std::size_t previewTiles = 0;
    std::size_t retainedBytes = 0;
};

// A viewport owns these pixels. Export painters use the native document renderer.
class PaintCache final {
  public:
    static constexpr std::size_t rasterBudget = 16u * 1024u * 1024u;
    PaintCache();
    ~PaintCache();
    void beginFrame(PaintQuality quality, const SnowCanvasTextEditorSession* editor = nullptr);
    void paint(QPainter& painter, const SnowSceneDisplayItem& item, const QFont& font,
               const QRectF& localRect, double zoom);
    void prune(const SnowCanvasSceneItem* items, std::uint32_t count);
    void clear();
    bool hasPendingRefinement() const;
    QRectF takeRefinementBounds();
    PaintStatistics statistics() const;
    static PaintStatistics viewportStatistics(const SnowCanvasWidget& widget);

  private:
    struct Storage;
    std::unique_ptr<Storage> m_storage;
};

} // namespace snow_canvas_text_render
