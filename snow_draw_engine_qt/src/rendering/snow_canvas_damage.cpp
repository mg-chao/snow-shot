#include "snow_canvas_damage.h"

#include "snow_canvas_display_cache.h"
#include "snow_canvas_render_geometry.h"

#include <cmath>

namespace snow_canvas_damage {
namespace {

QRegion sampledImageDamage(const snow_canvas_render_geometry::ViewProjection& projection,
                           const ImageFootprints& footprints, const QRegion& damage) {
    QRegion sampled;
    for (const auto& footprint : footprints) {
        const QRectF& source = footprint.canvasRect;
        if (!source.isValid() || !std::isfinite(source.x()) || !std::isfinite(source.y()) ||
            !std::isfinite(source.width()) || !std::isfinite(source.height()) ||
            !std::isfinite(footprint.coverage.x()) || !std::isfinite(footprint.coverage.y()) ||
            !std::isfinite(footprint.coverage.width()) ||
            !std::isfinite(footprint.coverage.height()) || footprint.pixelSize.isEmpty())
            continue;
        const QRectF coverage =
            footprint.coverage.isEmpty() ? source : source.intersected(footprint.coverage);
        const QRectF coverageBounds(
            snow_canvas_render_geometry::canvasToView(projection, coverage.left(), coverage.top()),
            snow_canvas_render_geometry::canvasToView(projection, coverage.right(),
                                                      coverage.bottom()));
        if (coverageBounds.isEmpty())
            continue;
        // Both the backdrop and lenses can sample a neighboring original pixel. Expand
        // before clipping to the layer, since a cropped layer can read across its edge.
        const double pixelWidth =
            source.width() * projection.cameraZoom / footprint.pixelSize.width();
        const double pixelHeight =
            source.height() * projection.cameraZoom / footprint.pixelSize.height();
        for (const QRect& rect : damage)
            sampled += QRectF(rect)
                           .adjusted(-pixelWidth, -pixelHeight, pixelWidth, pixelHeight)
                           .intersected(coverageBounds)
                           .toAlignedRect();
    }
    return sampled;
}

bool magnifierSamplesDamage(const SnowCanvasSceneItem& item,
                            const snow_canvas_render_geometry::ViewProjection& projection,
                            const QRegion& sampled) {
    const auto& geometry = item.magnifier;
    const QRectF sourceBounds = snow_canvas_render_geometry::rotatedRectBounds(
        snow_canvas_render_geometry::canvasToView(projection, geometry.source_center_x,
                                                  geometry.source_center_y),
        geometry.source_width * projection.cameraZoom,
        geometry.source_height * projection.cameraZoom, item.rotation, 0.0);
    return sampled.intersects(snow_canvas_render_geometry::alignedRectForBounds(sourceBounds));
}

} // namespace

ImageFootprints baseImageSamplingFootprints(const QList<SnowCanvasBaseImageSource>& sources) {
    ImageFootprints footprints;
    footprints.reserve(static_cast<std::size_t>(sources.size()));
    for (const auto& source : sources) {
        if (!source.image.isNull())
            footprints.push_back({source.canvasRect, source.coverage, source.image.size()});
    }
    return footprints;
}

QRegion backdropDamage(const SnowCanvasDisplayCache& cache, double devicePixelRatio,
                       const QRegion& damage, const ImageFootprints& originals) {
    if (damage.isEmpty() || (originals.empty() && cache.filterIndices().empty()))
        return damage;

    const auto projection = snow_canvas_render_geometry::sceneProjection(cache.sceneInfo());
    const QRegion sampled = sampledImageDamage(projection, originals, damage);
    QRegion affected = damage + sampled;
    // Lenses read pristine originals. Their output can feed only subsequent filter passes.
    const auto addMagnifiers = [&](std::uint32_t first, std::uint32_t end) {
        if (sampled.isEmpty())
            return;
        for (auto index = first; index < end; ++index) {
            const auto& item = cache.sceneItems()[index];
            if (item.kind == SNOW_SCENE_DISPLAY_ITEM_MAGNIFIER &&
                magnifierSamplesDamage(item, projection, sampled))
                affected += snow_canvas_render_geometry::alignedRectForBounds(item.viewBounds);
        }
    };

    if (cache.filterIndices().empty()) {
        addMagnifiers(0, cache.sceneItemCount());
        return affected;
    }
    std::uint32_t first = 0;
    const auto& plan = cache.executionPlan(devicePixelRatio);
    for (const auto& pass : plan.passes) {
        addMagnifiers(first, pass.start);
        first = pass.end;
        // Sibling filters read the same entering source.
        const QRegion entering = affected;
        for (auto index = pass.start; index < pass.end; ++index) {
            const auto& filter = plan.filter(index);
            if (!filter.effective || filter.logicalSamplingRadius == 0)
                continue;
            const QRect output =
                snow_canvas_render_geometry::alignedRectForBounds(filter.logicalBounds);
            const int radius = filter.logicalSamplingRadius + 1;
            for (const QRect& rect : entering)
                affected += rect.adjusted(-radius, -radius, radius, radius).intersected(output);
        }
    }
    addMagnifiers(first, cache.sceneItemCount());
    return affected;
}

} // namespace snow_canvas_damage
