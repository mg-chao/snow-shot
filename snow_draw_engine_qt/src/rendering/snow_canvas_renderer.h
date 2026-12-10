#pragma once

#include "snow_canvas_display_cache.h"
#include "snow_draw_engine_qt/snow_canvas_smart_erase.h"
#include "snow_canvas_filter_render.h"
#include "snow_canvas_watermark_renderer.h"
#include "snow_draw_engine.h"

#include <QColor>
#include <QImage>
#include <QPoint>
#include <QRegion>

#include <cstdint>
#include <cstddef>

class QPainter;
namespace snow_canvas_text_render {
class PaintCache;
}
class SnowCanvasCustomRenderer;
struct SnowCanvasRenderContext;
namespace snow_canvas_pen_mask {
class PenMaskAtlas;
}

namespace snow_canvas_renderer {

struct FilterRenderDiagnostics {
    bool usedFilterPath = false;
    std::size_t referenceSceneBuildCount = 0;
    std::size_t referenceSceneHits = 0;
    std::size_t referenceSceneUpdatedPixels = 0;
    std::size_t retainedReferenceSceneBytes = 0;
    std::size_t executionPlanBuildCount = 0;
    std::size_t dependencyItemVisits = 0;
    std::uint64_t planningNanoseconds = 0;
    std::size_t exposedPixelCount = 0;
    std::size_t totalWorkingPixelCount = 0;
    std::size_t peakWorkingPixelCount = 0;
    std::size_t surfaceComponentCount = 0;
    std::size_t spatialCandidateCount = 0;
    std::size_t replayedItemCount = 0;
    std::size_t filterLayerCount = 0;
    std::size_t originalFilterCount = 0;
    std::size_t effectDispatchCount = 0;
    std::size_t batchedFilterCount = 0;
    std::size_t maskPixelCount = 0;
    std::size_t maskBoundingPixelCount = 0;
    std::size_t maskCoveredPixelCount = 0;
    std::size_t sparseDispatchCount = 0;
    std::size_t denseDispatchCount = 0;
    std::size_t spatialEffectGroupCount = 0;
    std::size_t penGeometryChunkBuildCount = 0;
    std::size_t penGeometryChunkReuseCount = 0;
    std::size_t penQueriedChunkCount = 0;
    std::size_t penCulledChunkCount = 0;
    std::size_t penRasterizedTileCount = 0;
    std::size_t penRasterizedPixelCount = 0;
    std::size_t penAtlasHits = 0;
    std::size_t penAtlasMisses = 0;
    std::size_t penAtlasEvictions = 0;
    std::size_t penAtlasReusedAfterPatch = 0;
    std::size_t penSimdRasterExecutions = 0;
    std::size_t retainedPenAtlasBytes = 0;
    std::size_t allocatedBytes = 0;
    std::size_t copiedBytes = 0;
    std::size_t scratchReuseCount = 0;
    std::size_t sourceTileHits = 0;
    std::size_t sourceTileMisses = 0;
    std::size_t sourceTileEvictions = 0;
    std::size_t sourceTileCandidates = 0;
    std::size_t sourceTileVisits = 0;
    std::size_t sourceDependencyInvalidations = 0;
    std::size_t sourceMergedNodes = 0;
    std::size_t sourceOverlappingNodes = 0;
    std::size_t retainedSourceBytes = 0;
    std::size_t parallelJobs = 0;
    std::size_t retainedWorkspaceBytes = 0;
    std::size_t gaussianPasses = 0;
    std::size_t gaussianDownsampleNeonExecutions = 0;
    std::size_t gaussianReconstructionNeonExecutions = 0;
    std::size_t gaussianDownsampleAvx2Executions = 0;
    std::size_t gaussianReconstructionAvx2Executions = 0;
    std::size_t opaqueRectDispatchCount = 0;
    std::size_t restorationDispatchCount = 0;
    std::size_t restoredPixelCount = 0;
    std::size_t restorationBlendPixelCount = 0;
    std::size_t pristineTileHits = 0;
    std::size_t pristineTileMisses = 0;
    std::size_t constantOpacityRectDispatchCount = 0;
    std::uint64_t sceneReplayNanoseconds = 0;
    std::uint64_t maskConstructionNanoseconds = 0;
    std::uint64_t pathConstructionNanoseconds = 0;
    std::uint64_t maskScanNanoseconds = 0;
    std::uint64_t downsampleNanoseconds = 0;
    std::uint64_t reducedBlurNanoseconds = 0;
    std::uint64_t reconstructionNanoseconds = 0;
    std::uint64_t presentationNanoseconds = 0;
    const char* simdBackend = "scalar";
    // Aggregated counters surfaced to test/benchmark consumers.
    std::size_t workingSurfacePixelCount = 0;
    std::size_t peakEffectPixelCount = 0;
    std::size_t recorderCount = 0;
    std::size_t layerCount = 0;
    std::size_t filterPassCount = 0;
};

struct SceneRenderRequest {
    QPainter* painter = nullptr;
    const SceneDisplayInfo* displayInfo = nullptr;
    const SnowCanvasSceneItem* sceneItems = nullptr;
    std::uint32_t sceneItemCount = 0;
    QRegion exposedRegion;
    const std::uint32_t* candidateIndices = nullptr;
    std::uint32_t candidateCount = 0;
    const QImage* backgroundImage = nullptr;
    SnowCanvasCustomRenderer* backgroundRenderer = nullptr;
    const SnowCanvasRenderContext* backgroundContext = nullptr;
    const SnowCanvasDisplayCache* displayCache = nullptr;
    snow_canvas_filter_render::RenderWorkspace* workspace = nullptr;
    snow_canvas_filter_render::ExecutionOptions execution{};
    FilterRenderDiagnostics* diagnostics = nullptr;
    const void* cacheNamespace = nullptr;
    snow_canvas_pen_mask::PenMaskAtlas* penMaskAtlas = nullptr;
    // The widget uses the tiled entry point to enable filter-source snapshots.
    // Direct renderer callers keep the uncached path by leaving this disabled.
    bool enableFilterTileCache = false;
    std::uint64_t filterTileContentKey = 0;
    QPoint filterTileCoordinate{};
    bool clearBackgroundEnabled = true;
    SnowCanvasSmartEraseSnapshot smartErase{};
    const SceneExecutionPlan* executionPlan = nullptr;
    const std::vector<SnowSceneRenderRun>* renderPlan = nullptr;
    bool enableOriginalBackgroundCache = false;
    // Canvas-space originals remain independent of viewport/filter scratch rasters.
    const QList<SnowCanvasBaseImageSource>* baseImageSources = nullptr;
    // Tiled exports must retain the full export's background resampling pass,
    // including tiles outside filters. Interactive paints leave this disabled.
    bool forceBackgroundRaster = false;
    // Backdrop decoration, painted before all scene items and sampled by filters.
    const SpotlightDisplayInfo* spotlightInfo = nullptr;
    const SnowSpotlightCutout* spotlightCutouts = nullptr;
    std::uint32_t spotlightCutoutCount = 0;
    // Canvas coordinates keep this independent of the live or reference viewport.
    QRectF spotlightRenderArea{};
    bool hasSpotlightRenderArea = false;
    // The composed scratch includes the backdrop and replaces a transparent destination.
    bool replaceTargetPixels = false;
    // Full-size exports can reduce peak RSS by clearing their scratch before replay.
    bool eagerlyClearTransparentScratch = false;
    snow_canvas_text_render::PaintCache* textPaintCache = nullptr;
};

std::uint64_t spotlightFingerprint(const SceneRenderRequest& request);
void renderSpotlightBackdrop(QPainter& painter, const SceneRenderRequest& request,
                             const QRegion& exposedRegion);

QColor toQColor(const SnowColorRgba8& color);
void copyPainterFontAndHints(QPainter& destination, const QPainter& source);
std::size_t hatchTextureCacheEntryCountForCurrentThread();
FilterRenderDiagnostics filterRenderDiagnosticsForCurrentThread();
void resetFilterRenderDiagnosticsForCurrentThread();
void recordReferenceScenePresentation(bool rebuilt, std::size_t retainedBytes,
                                      std::size_t updatedPixels);
void accumulateFilterRenderDiagnostics(FilterRenderDiagnostics& target,
                                       const FilterRenderDiagnostics& source);
std::size_t watermarkLayoutCacheBuildCountForCurrentThread();
std::size_t watermarkDirectFallbackCountForCurrentThread();
WatermarkRenderDiagnostics watermarkRenderDiagnosticsForCurrentThread();
void resetWatermarkRenderDiagnosticsForCurrentThread();
void resetWatermarkRenderCacheForCurrentThread();
void renderSceneItems(const SceneRenderRequest& request);
void renderSceneItemsTiled(const SceneRenderRequest& request);

void renderOverlayItems(QPainter& painter, const OverlayDisplayInfo& displayInfo,
                        const SnowCanvasOverlayItem* overlayItems, std::uint32_t overlayItemCount,
                        const QRegion& exposedRegion,
                        const SceneDisplayInfo* sceneDisplayInfo = nullptr,
                        const SnowCanvasSceneItem* sceneItems = nullptr,
                        std::uint32_t sceneItemCount = 0);

void renderOverlayItems(QPainter& painter, const OverlayDisplayInfo& displayInfo,
                        const SnowOverlayDisplayItem* overlayItems, std::uint32_t overlayItemCount,
                        const QRegion& exposedRegion);

void drawDirtyRectOverlay(QPainter& painter, const SnowDirtyRect* dirtyRects,
                          std::uint32_t dirtyRectCount, const QColor& stroke, const QColor& fill,
                          int paddingPx = 1);

} // namespace snow_canvas_renderer
