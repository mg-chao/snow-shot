// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>

namespace snow_shot::image_codec {

inline constexpr std::uint64_t kMaximumMaterializedExportPixels = std::uint64_t{1} << 31;
inline constexpr std::uint64_t kMaximumStreamingExportPixels = std::uint64_t{1} << 32;
inline constexpr auto kMaximumExportRowWidth =
    static_cast<std::uint32_t>(std::numeric_limits<int>::max() / 4);
inline constexpr auto kMaximumExportHeight =
    static_cast<std::uint32_t>(std::numeric_limits<int>::max());

[[nodiscard]] constexpr bool supportsExportRows(std::uint32_t width, std::uint32_t height) {
    const auto pixels = std::uint64_t{width} * height;
    return width != 0 && height != 0 && width <= kMaximumExportRowWidth &&
           height <= kMaximumExportHeight && pixels <= kMaximumStreamingExportPixels &&
           pixels <= std::numeric_limits<std::size_t>::max() / 4;
}

} // namespace snow_shot::image_codec
