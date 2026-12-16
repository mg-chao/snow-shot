#pragma once

#include "snow/image/document.h"
#include "snow/image/result.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <stop_token>

namespace snow::image {

enum class ChromaSubsampling : std::uint8_t {
    none,
    yuv444,
    yuv422,
    yuv420,
    yuv440,
    yuv411,
    yuv441,
};

enum class DocumentKind : std::uint8_t { raster, vector, multipart, deep };

// Snow Shot exports and resizes one packed image at a time. Animation decoding
// and multi-frame containers use Document and AnimationDecodeSession.
struct RasterDescriptor final {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    PixelFormat format = kRgba8;
    ColorEncoding color{};
    Metadata metadata{};

    [[nodiscard]] Result<std::size_t> row_bytes() const;
    [[nodiscard]] Result<void> validate() const;
};

enum class RasterAccess : std::uint32_t {
    none = 0,
    sequential_rows = 1U << 0U,
    random_rows = 1U << 1U,
    concurrent_reads = 1U << 2U,
};

constexpr RasterAccess operator|(RasterAccess left, RasterAccess right) noexcept {
    // Bitmask combinations do not require a matching named enumerator.
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    return static_cast<RasterAccess>(static_cast<std::uint32_t>(left) |
                                     static_cast<std::uint32_t>(right));
}

constexpr RasterAccess operator&(RasterAccess left, RasterAccess right) noexcept {
    return static_cast<RasterAccess>(static_cast<std::uint32_t>(left) &
                                     static_cast<std::uint32_t>(right));
}

constexpr bool has_access(RasterAccess set, RasterAccess value) noexcept {
    return (set & value) == value;
}

class RasterSource {
  public:
    virtual ~RasterSource() = default;
    [[nodiscard]] virtual const RasterDescriptor& descriptor() const noexcept = 0;
    [[nodiscard]] virtual RasterAccess access() const noexcept = 0;
    [[nodiscard]] virtual Result<void> read_rows(std::uint32_t first_row, std::uint32_t row_count,
                                                 std::size_t destination_stride,
                                                 std::span<std::byte> destination,
                                                 std::stop_token stop = {}) const = 0;
};

} // namespace snow::image
