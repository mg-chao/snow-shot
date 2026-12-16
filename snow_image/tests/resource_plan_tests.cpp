#include "snow/image/resource_estimate.h"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace snow::image;
constexpr std::uint64_t kMiB = std::uint64_t{1} << 20U;

void require(bool condition, std::string_view message) {
    if (!condition)
        throw std::runtime_error(std::string(message));
}

std::uint64_t estimate(std::uint32_t width, std::uint32_t height, EncodeOptions options) {
    auto result = estimate_rgba8_encode_resources(width, height, options);
    if (!result)
        throw std::runtime_error(result.error().message);
    return result.value();
}

void rowEncodingBudgets() {
    EncodeOptions options;
    options.format = Format::png;
    require(estimate(1920, 1080, options) == 32U * kMiB &&
                estimate(1920, 1000000, options) == 32U * kMiB,
            "long PNG exports use a bounded row budget without a full image");
    require(estimate(65536, 2, options) == 64U * kMiB,
            "very wide PNG rows determine the scratch budget");
    options.format = Format::jpeg;
    require(estimate(1920, 1080, options) == 1920ULL * 1080 * 4 + 2U * kMiB + (256U << 10U),
            "JPEG includes the destination manager and source staging");
    require(estimate(65500, 1, options) == 65500ULL * 4 * 17,
            "wide JPEG exports account for a full iMCU row");
    for (auto format : {Format::bmp, Format::tiff}) {
        options.format = format;
        require(estimate(4096, 2048, options) == 64U * kMiB,
                "packed encoders retain the source staging allowance");
    }
}

void webpPictureBudgets() {
    EncodeOptions options;
    options.format = Format::webp;
    for (std::uint32_t width : {8192U, 8193U}) {
        for (std::uint32_t height : {8192U, 8193U}) {
            const auto pixels = std::uint64_t{width} * height;
            const auto chroma = ((width + 1U) / 2U) * ((height + 1U) / 2U) * 2U;
            const auto base = 4U * pixels + 8U * kMiB;
            options.lossless = false;
            options.verified_alpha_content.reset();
            const auto unverified = estimate(width, height, options);
            require(unverified == base + pixels * 6U + chroma,
                    "WebP includes alpha and both rounded-up chroma planes");
            options.verified_alpha_content = AlphaContent::non_opaque;
            require(estimate(width, height, options) == unverified,
                    "unknown alpha is budgeted as non-opaque");
            options.verified_alpha_content = AlphaContent::opaque;
            require(
                estimate(width, height, options) == base + pixels * 6U,
                "opaque WebP keeps the packed picture allowance without a separate alpha plane");
            options.lossless = true;
            require(estimate(width, height, options) == base + pixels * 6U,
                    "lossless WebP does not allocate YUV planes");
        }
    }
}

void fullImageBudgets() {
    EncodeOptions options;
    constexpr std::uint64_t rgba = 4096ULL * 4096 * 4;
    for (auto format : {Format::avif, Format::heif}) {
        options.format = format;
        require(estimate(4096, 4096, options) == rgba * 11U + 64U * kMiB,
                "HEIF needs full-frame conversion storage");
    }
    options.format = Format::jxl;
    require(estimate(1, 1, options) == 640U * kMiB + 4U &&
                estimate(4096, 4096, options) == rgba * 17U + 64U * kMiB,
            "JPEG XL uses the larger of fixed and pixel-scaled headroom");
}

void rejectsInvalidAndOverflowingSizes() {
    EncodeOptions options;
    require(!estimate_rgba8_encode_resources(4, 4, options), "unknown encoder rejected");
    options.format = Format::png;
    require(!estimate_rgba8_encode_resources(0, 1, options) &&
                !estimate_rgba8_encode_resources(1, 0, options),
            "zero dimensions rejected");
    constexpr auto maximum = std::numeric_limits<std::uint32_t>::max();
    for (auto format : {Format::png, Format::webp, Format::avif, Format::jxl, Format::tiff}) {
        options.format = format;
        auto result = estimate_rgba8_encode_resources(maximum, maximum, options);
        require(!result && result.error().code == ErrorCode::limit_exceeded,
                "RGBA source byte size must never wrap");
    }
    for (auto format : {Format::webp, Format::heif, Format::jxl}) {
        options.format = format;
        auto result = estimate_rgba8_encode_resources(maximum, maximum / 5U, options);
        require(!result && result.error().code == ErrorCode::limit_exceeded,
                "codec scratch must never wrap for a representable RGBA source");
    }
}
} // namespace

int main() {
    try {
        rowEncodingBudgets();
        webpPictureBudgets();
        fullImageBudgets();
        rejectsInvalidAndOverflowingSizes();
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
