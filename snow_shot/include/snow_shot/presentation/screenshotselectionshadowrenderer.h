#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTSELECTIONSHADOWRENDERER_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTSELECTIONSHADOWRENDERER_H

#include <QColor>
#include <QImage>
#include <QList>
#include <QPainterPath>
#include <QRectF>
#include <QTransform>

#include <cstddef>
#include <memory>

class QPainter;
class QRegion;
class QWidget;
class ScreenshotRegionGeometry;

#if defined(SNOW_SHOT_TEST_HOOKS)
namespace snow_shot::image::testing {
void failNextRegionMaskAllocation();
}
#endif

struct ScreenshotSelectionShadowDiagnostics {
    std::size_t cacheHits = 0;
    std::size_t cacheBuilds = 0;
    std::size_t retainedBytes = 0;
    std::size_t retainedEntries = 0;
    std::size_t selectionSizedTransientAllocations = 0;
    std::size_t regionMaskBuilds = 0;
    std::size_t regionShadowBuilds = 0;
    std::size_t regionStripBuilds = 0;
    std::size_t regionScratchPeakBytes = 0;
    std::size_t regionCacheRetainedBytes = 0;
    std::size_t regionPathCacheElements = 0;
    std::size_t borderGeometryBuilds = 0;
    std::size_t borderRasterBuilds = 0;
    std::size_t borderRasterHits = 0;
    std::size_t regionBlurHits = 0;
};

// One live canvas owns this cache. One-shot compositors never retain a border.
class ScreenshotSelectionBorderCache final {
  public:
    void reset() {
        *this = {};
    }
    [[nodiscard]] qsizetype retainedBytes() const;

  private:
    friend class ScreenshotSelectionShadowRenderer;
    void prepare(const QPainterPath& path, qreal strokeWidth, QPointF displacement);
    bool drawRaster(QPainter& painter, const QColor& opaque);

    QPainterPath source;
    qreal width = 0;
    QPointF offset;
    QList<QPainterPath> expanded;
    QList<QPainterPath> exterior;
    QColor color;
    QTransform rasterTransform;
    QImage raster;
};

class ScreenshotSelectionShadowRenderer final {
  public:
    static void renderBorder(QPainter& painter, const QPainterPath& selectionPath, qreal width,
                             const QColor& color, QPointF offset = {},
                             ScreenshotSelectionBorderCache* cache = nullptr);
    static void renderPreview(QPainter& painter, const QRectF& selectionBounds, qreal cornerRadius,
                              qreal shadowWidth, const QColor& shadowColor, qreal devicePixelRatio,
                              const QWidget* widget = nullptr);

    static QImage composeExport(const QImage& content, int cornerRadius, int shadowWidth,
                                const QColor& shadowColor);

    static void renderResultShadow(QPainter& painter, const QRectF& contentBounds,
                                   qreal cornerRadius, qreal shadowWidth, const QColor& shadowColor,
                                   qreal devicePixelRatio, QPointF offset = {});

    static ScreenshotSelectionShadowDiagnostics diagnosticsForCurrentThread();
    static void resetDiagnosticsForCurrentThread();
    // Clears rectangle shadow assets, rounded region contours, and export masks/shadows.
    // Must run on each owning thread after its session/export work has finished.
    static void resetCacheForCurrentThread();
};

// Session-owned, canvas-resolution shadow tiles. Raster sampling matches the
// export compositor; view transforms only position/scale those source pixels.
class ScreenshotRegionShadowRenderer final {
  public:
    ScreenshotRegionShadowRenderer();
    ~ScreenshotRegionShadowRenderer();
    ScreenshotRegionShadowRenderer(const ScreenshotRegionShadowRenderer&) = delete;
    ScreenshotRegionShadowRenderer& operator=(const ScreenshotRegionShadowRenderer&) = delete;

    void render(QPainter& painter, const ScreenshotRegionGeometry& region, int cornerRadius,
                int shadowWidth, const QColor& shadowColor, const QTransform& canvasToView,
                const QRegion& exposedView, QPoint offset = {});
    void reset();
    [[nodiscard]] std::size_t retainedBytes() const;

  private:
    struct Cache;
    std::unique_ptr<Cache> m_cache;
};

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTSELECTIONSHADOWRENDERER_H
