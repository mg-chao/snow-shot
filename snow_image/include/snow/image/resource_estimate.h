#pragma once

#include "snow/image/codec.h"
#include "snow/image/processing.h"

#include <cstdint>

namespace snow::image {

struct ResizeResourceEstimate final {
    // Immutable filter tables retained by prepare_resized_raster().
    std::uint64_t retained_bytes = 0;
    // Peak construction/read scratch, including codec headroom; excludes source/output pixels.
    std::uint64_t working_bytes = 0;
};

[[nodiscard]] Result<ResizeResourceEstimate>
estimate_resize_resources(std::uint32_t source_width, std::uint32_t source_height,
                          PixelFormat source_format, const ResizeOptions& options);

// Working memory for a single RGBA8 row source. Includes staging for codecs
// other than PNG. No pixel reads or temporary images are needed to estimate it.
[[nodiscard]] Result<std::uint64_t> estimate_rgba8_encode_resources(std::uint32_t width,
                                                                    std::uint32_t height,
                                                                    const EncodeOptions& options);

} // namespace snow::image
