#pragma once

#include "snow_stitch_images.h"

#include <cstdint>
#include <utility>
#include <vector>

namespace snow_shot::test {

inline bool pushStitchFrame(SnowStitchSession* session, std::uint32_t width, std::uint32_t height,
                            std::vector<std::uint8_t> pixels, SnowStitchFrameOutcome& outcome) {
    using Pixels = std::vector<std::uint8_t>;
    // The stitcher retains the reference frame and releases even a rejected input.
    auto* owner = new Pixels(std::move(pixels));
    return snow_stitch_session_push_external_rgba_with_viewport(
               session, width, height, owner->data(), owner->size(),
               [](void* context) { delete static_cast<Pixels*>(context); }, owner, &outcome,
               nullptr) != 0;
}

} // namespace snow_shot::test
