#include "snow_draw_engine_qt/snow_canvas_region_filter.h"

#include "snow_canvas_filter_render.h"
#include "snow_draw_engine.h"

#include <cmath>
#include <cstdint>

namespace {
snow_canvas_filter_render::Parameters
internalParameters(const SnowCanvasRegionFilterParameters& parameters) {
    snow_canvas_filter_render::Parameters internal;
    internal.type = static_cast<std::uint32_t>(parameters.type);
    internal.strength = parameters.strength;
    internal.logicalSigma = parameters.logicalSigma;
    internal.logicalSamplingRadius = parameters.logicalSamplingRadius;
    internal.devicePixelRatio = parameters.devicePixelRatio;
    internal.gridOriginInImage = parameters.gridOriginInImage;
    return internal;
}
} // namespace

SnowCanvasRegionFilterParameters snowCanvasGaussianBlurParameters(double strength,
                                                                  qreal devicePixelRatio) {
    const auto spec = snow_filter_render_spec_resolve(
        static_cast<std::uint32_t>(SnowCanvasFilterType::GaussianBlur), strength);
    SnowCanvasRegionFilterParameters parameters;
    parameters.strength = spec.strength;
    parameters.logicalSigma = spec.blur_sigma;
    parameters.logicalSamplingRadius = spec.sampling_radius;
    parameters.devicePixelRatio = devicePixelRatio;
    return parameters;
}

bool snowCanvasGaussianBlurKernelsMatch(const SnowCanvasRegionFilterParameters& first,
                                        const SnowCanvasRegionFilterParameters& second) {
    return snow_canvas_filter_render::gaussianBlurPlan(internalParameters(first)) ==
           snow_canvas_filter_render::gaussianBlurPlan(internalParameters(second));
}

struct SnowCanvasRegionFilterScratch::Impl {
    explicit Impl(std::size_t retainedByteLimit) : workspace(retainedByteLimit) {}

    snow_canvas_filter_render::RenderWorkspace workspace;
};

struct SnowCanvasRegionFilterScratchAccess {
    static snow_canvas_filter_render::RenderWorkspace&
    workspace(SnowCanvasRegionFilterScratch& scratch) {
        return scratch.m_impl->workspace;
    }
};

SnowCanvasRegionFilterScratch::SnowCanvasRegionFilterScratch(std::size_t retainedByteLimit)
    : m_impl(std::make_unique<Impl>(retainedByteLimit)) {}

SnowCanvasRegionFilterScratch::~SnowCanvasRegionFilterScratch() = default;

void SnowCanvasRegionFilterScratch::finishFrame() {
    m_impl->workspace.finishFrame(false);
}

std::size_t SnowCanvasRegionFilterScratch::retainedBytes() const {
    return m_impl->workspace.retainedBytes();
}

int snowCanvasRegionFilterSupportPixels(const SnowCanvasRegionFilterParameters& parameters) {
    return snow_canvas_filter_render::samplingRadiusPixels(internalParameters(parameters));
}

bool applySnowCanvasRegionFilter(const QImage& source, QImage& destination,
                                 const QRegion& destinationPixels,
                                 const SnowCanvasRegionFilterParameters& parameters,
                                 SnowCanvasRegionFilterScratch* scratch, bool singleThreaded) {
    if (parameters.type == SnowCanvasFilterType::SmartErase ||
        !std::isfinite(parameters.strength) || !std::isfinite(parameters.logicalSigma) ||
        !std::isfinite(parameters.logicalSamplingRadius) ||
        !std::isfinite(parameters.devicePixelRatio) || parameters.devicePixelRatio <= 0.0) {
        return false;
    }
    snow_canvas_filter_render::RenderWorkspace* workspace =
        scratch != nullptr ? &SnowCanvasRegionFilterScratchAccess::workspace(*scratch) : nullptr;
    snow_canvas_filter_render::ExecutionOptions options;
    options.singleThreaded = singleThreaded;
    return snow_canvas_filter_render::applyRegion(
        source, destination, destinationPixels, internalParameters(parameters), workspace, options);
}

bool applySnowCanvasGaussianBlurCrop(const QImage& source, QImage& destination,
                                     const QRect& sourceRect,
                                     const SnowCanvasRegionFilterParameters& parameters,
                                     SnowCanvasRegionFilterScratch* scratch, bool singleThreaded) {
    snow_canvas_filter_render::RenderWorkspace* workspace =
        scratch != nullptr ? &SnowCanvasRegionFilterScratchAccess::workspace(*scratch) : nullptr;
    snow_canvas_filter_render::ExecutionOptions options;
    options.singleThreaded = singleThreaded;
    return snow_canvas_filter_render::applyGaussianCrop(
        source, destination, sourceRect, internalParameters(parameters), workspace, options);
}
