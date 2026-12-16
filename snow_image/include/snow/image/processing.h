#pragma once

#include "snow/image/raster.h"

#include <cstdint>
#include <memory>
#include <stop_token>

namespace snow::image {

enum class ResamplingMethod : std::uint8_t {
    nearest,
    linear,
    lanczos3,
};

inline constexpr std::uint64_t kDefaultResizeWorkerCacheBytes = std::uint64_t{16} << 20U;
inline constexpr std::uint64_t kDefaultResizeMaximumCachedRows = 2'048;

struct ResizeOptions final {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    ResamplingMethod method = ResamplingMethod::lanczos3;
    bool premultiply_alpha = true;
    bool linear_rgb = true;
    // Zero selects a hardware- and working-memory-aware thread count.
    std::uint32_t maximum_threads = 0;
    // A larger target-major row cache is replaced by an exact source-major
    // accumulator. UINT64_MAX permits an unbounded cache for controlled uses.
    std::uint64_t maximum_worker_cache_bytes = kDefaultResizeWorkerCacheBytes;
};

// Resize into caller-owned storage with the source pixel format. Row padding
// after the last row is optional.
Result<void> resize_raster_into(const RasterSource& source, const ResizeOptions& options,
                                MutableImageView destination, std::stop_token stop = {});

// Prepares immutable full-image filter tables once. Reads produce only the requested output rows
// with bounded scratch; coefficients and alpha/color math match resize_raster_into(). The source
// must support random row reads.
[[nodiscard]] Result<std::shared_ptr<const RasterSource>>
prepare_resized_raster(std::shared_ptr<const RasterSource> source, const ResizeOptions& options,
                       std::stop_token stop = {});

[[nodiscard]] Result<AlphaContent> classify_alpha(ImageView image, std::stop_token stop = {});

[[nodiscard]] Result<AlphaContent> classify_alpha(const Image& image, std::stop_token stop = {});

} // namespace snow::image
