// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace snow_shot::image_codec {
inline std::uint32_t pngCrc(std::span<const std::byte> bytes) {
    static constexpr auto table = [] {
        std::array<std::uint32_t, 256> values{};
        for (std::uint32_t index = 0; index < values.size(); ++index) {
            std::uint32_t value = index;
            for (int bit = 0; bit < 8; ++bit)
                value = (value >> 1U) ^ ((value & 1U) != 0 ? 0xedb88320U : 0U);
            values[index] = value;
        }
        return values;
    }();
    std::uint32_t value = 0xffffffffU;
    for (const std::byte byte : bytes)
        value = table[(value ^ std::to_integer<unsigned>(byte)) & 0xffU] ^ (value >> 8U);
    return value ^ 0xffffffffU;
}

} // namespace snow_shot::image_codec
