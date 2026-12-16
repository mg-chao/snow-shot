#include "snow/image/processing.h"

#include <snow/memory/pixel_array.h>

#include "alpha_analysis.h"
#include "srgb_quantization.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <new>
#include <optional>
#include <mutex>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <vector>

#if defined(_M_X64) || defined(__x86_64__)
#include <emmintrin.h>
#define SNOW_IMAGE_HAS_SSE2 1
#endif

#if defined(__aarch64__) || defined(_M_ARM64)
#if defined(_MSC_VER) && !defined(__clang__)
#include <arm64_neon.h>
#else
#include <arm_neon.h>
#endif
#define SNOW_IMAGE_HAS_NEON 1
#endif

namespace snow::image {
namespace {

struct Pixel final {
    float red = 0.0F;
    float green = 0.0F;
    float blue = 0.0F;
    float alpha = 0.0F;
};

float srgb_to_linear(float value) {
    return value <= 0.04045F ? value / 12.92F : std::pow((value + 0.055F) / 1.055F, 2.4F);
}

float linear_to_srgb(float value) {
    value = std::max(value, 0.0F);
    return value <= 0.0031308F ? value * 12.92F : 1.055F * std::pow(value, 1.0F / 2.4F) - 0.055F;
}

float clamp_unit(float value) {
    return std::clamp(value, 0.0F, 1.0F);
}

constexpr float normalized_byte(std::uint8_t value) noexcept {
    return static_cast<float>(value) / 255.0F;
}

float linear_byte(std::byte value) {
    // Packed 8-bit samples have only 256 possible transfer-function inputs.
    // Use the same float operations as the scalar path, once per input value.
    static const auto values = [] {
        std::array<float, 256> result{};
        for (std::size_t index = 0; index < result.size(); ++index)
            result[index] = srgb_to_linear(normalized_byte(static_cast<std::uint8_t>(index)));
        return result;
    }();
    return values[std::to_integer<std::uint8_t>(value)];
}

Result<void> validate_processable_format(const PixelFormat& format) {
    if ((format.sample_type != SampleType::unsigned_integer ||
         (format.bits_per_channel != 8 && format.bits_per_channel != 16)) &&
        format.sample_type != SampleType::floating_point) {
        return Status::error(ErrorCode::unsupported_feature,
                             "Image processing does not support this sample type.");
    }
    if (format.channels == ChannelLayout::cmyk || format.channels == ChannelLayout::indexed) {
        return Status::error(ErrorCode::unsupported_feature,
                             "Image processing does not support this channel layout.");
    }
    return {};
}

Pixel read_pixel(const ImageView& view, std::uint32_t x, std::uint32_t y, bool linear_rgb) {
    const PixelFormat& format = view.format;
    const std::uint32_t channels = format.channel_count();
    const bool bgr =
        format.channels == ChannelLayout::bgr || format.channels == ChannelLayout::bgra;
    const bool gray =
        format.channels == ChannelLayout::gray || format.channels == ChannelLayout::gray_alpha;
    const bool has_alpha = format.alpha != AlphaMode::none &&
                           (format.channels == ChannelLayout::gray_alpha || channels == 4U);
    const std::size_t sample_bytes = format.bits_per_channel / 8U;
    const std::byte* source = view.pixels.data() + static_cast<std::size_t>(y) * view.row_stride +
                              static_cast<std::size_t>(x) * channels * sample_bytes;
    const auto sample = [&](std::uint32_t channel) {
        if (format.sample_type == SampleType::floating_point && format.bits_per_channel == 32) {
            float result = 0.0F;
            std::memcpy(&result, source + static_cast<std::size_t>(channel) * 4U, sizeof(result));
            return result;
        }
        if (format.sample_type == SampleType::floating_point && format.bits_per_channel == 16) {
            std::uint16_t half = 0;
            std::memcpy(&half, source + static_cast<std::size_t>(channel) * 2U, sizeof(half));
            const std::uint32_t sign = static_cast<std::uint32_t>(half & 0x8000U) << 16U;
            std::uint32_t exponent = (half >> 10U) & 0x1FU;
            std::uint32_t mantissa = half & 0x3FFU;
            std::uint32_t bits = 0;
            if (exponent == 0U) {
                if (mantissa != 0U) {
                    exponent = 1U;
                    while ((mantissa & 0x400U) == 0U) {
                        mantissa <<= 1U;
                        --exponent;
                    }
                    mantissa &= 0x3FFU;
                    bits = sign | ((exponent + 112U) << 23U) | (mantissa << 13U);
                } else {
                    bits = sign;
                }
            } else if (exponent == 31U) {
                bits = sign | 0x7F800000U | (mantissa << 13U);
            } else {
                bits = sign | ((exponent + 112U) << 23U) | (mantissa << 13U);
            }
            float result = 0.0F;
            std::memcpy(&result, &bits, sizeof(result));
            return result;
        }
        if (format.bits_per_channel == 16) {
            std::uint16_t value = 0;
            std::memcpy(&value, source + static_cast<std::size_t>(channel) * 2U, sizeof(value));
            return static_cast<float>(value) / 65535.0F;
        }
        return static_cast<float>(std::to_integer<std::uint8_t>(source[channel])) / 255.0F;
    };
    Pixel pixel;
    if (gray) {
        pixel.red = pixel.green = pixel.blue = sample(0);
    } else {
        pixel.red = sample(bgr ? 2U : 0U);
        pixel.green = sample(1U);
        pixel.blue = sample(bgr ? 0U : 2U);
    }
    pixel.alpha = has_alpha ? sample(channels - 1U) : 1.0F;
    if (format.alpha == AlphaMode::premultiplied && pixel.alpha > 0.000001F) {
        pixel.red /= pixel.alpha;
        pixel.green /= pixel.alpha;
        pixel.blue /= pixel.alpha;
    }
    if (linear_rgb && format.sample_type != SampleType::floating_point) {
        pixel.red = srgb_to_linear(clamp_unit(pixel.red));
        pixel.green = srgb_to_linear(clamp_unit(pixel.green));
        pixel.blue = srgb_to_linear(clamp_unit(pixel.blue));
    }
    return pixel;
}

Pixel read_rgba8_pixel(const ImageView& view, std::uint32_t x, std::uint32_t y, bool bgra,
                       bool linear_rgb) {
    const std::byte* source = view.pixels.data() + static_cast<std::size_t>(y) * view.row_stride +
                              static_cast<std::size_t>(x) * 4U;
    const auto sample = [source](std::size_t channel) {
        return static_cast<float>(std::to_integer<std::uint8_t>(source[channel])) / 255.0F;
    };
    Pixel pixel;
    pixel.red = linear_rgb ? linear_byte(source[bgra ? 2U : 0U]) : sample(bgra ? 2U : 0U);
    pixel.green = linear_rgb ? linear_byte(source[1U]) : sample(1U);
    pixel.blue = linear_rgb ? linear_byte(source[bgra ? 0U : 2U]) : sample(bgra ? 0U : 2U);
    pixel.alpha = sample(3U);
    return pixel;
}

std::uint16_t float_to_half(float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    const std::uint32_t sign = (bits >> 16U) & 0x8000U;
    const std::uint32_t mantissa = bits & 0x7FFFFFU;
    const int exponent = static_cast<int>((bits >> 23U) & 0xFFU) - 127 + 15;
    if (exponent <= 0) {
        if (exponent < -10)
            return static_cast<std::uint16_t>(sign);
        const std::uint32_t rounded = (mantissa | 0x800000U) >> static_cast<unsigned>(1 - exponent);
        return static_cast<std::uint16_t>(sign | ((rounded + 0x1000U) >> 13U));
    }
    if (exponent >= 31) {
        return static_cast<std::uint16_t>(sign | 0x7C00U | (mantissa == 0 ? 0U : 0x0200U));
    }
    return static_cast<std::uint16_t>(sign | (static_cast<std::uint32_t>(exponent) << 10U) |
                                      ((mantissa + 0x1000U) >> 13U));
}

void write_pixel(std::byte* destination, Pixel pixel, const PixelFormat& format, bool linear_rgb) {
    if (linear_rgb && format.sample_type != SampleType::floating_point) {
        pixel.red = linear_to_srgb(pixel.red);
        pixel.green = linear_to_srgb(pixel.green);
        pixel.blue = linear_to_srgb(pixel.blue);
    }
    if (format.alpha == AlphaMode::premultiplied) {
        pixel.red *= pixel.alpha;
        pixel.green *= pixel.alpha;
        pixel.blue *= pixel.alpha;
    }
    const bool gray =
        format.channels == ChannelLayout::gray || format.channels == ChannelLayout::gray_alpha;
    const bool bgr =
        format.channels == ChannelLayout::bgr || format.channels == ChannelLayout::bgra;
    const std::uint32_t channels = format.channel_count();
    const float luminance = 0.2126F * pixel.red + 0.7152F * pixel.green + 0.0722F * pixel.blue;
    auto component = [&](std::uint32_t channel) {
        if (gray)
            return channel == 0 ? luminance : pixel.alpha;
        if (channel == 0)
            return bgr ? pixel.blue : pixel.red;
        if (channel == 1)
            return pixel.green;
        if (channel == 2)
            return bgr ? pixel.red : pixel.blue;
        return pixel.alpha;
    };
    const std::size_t sample_bytes = format.bits_per_channel / 8U;
    for (std::uint32_t channel = 0; channel < channels; ++channel) {
        std::byte* target = destination + static_cast<std::size_t>(channel) * sample_bytes;
        const float value = component(channel);
        if (format.sample_type == SampleType::floating_point && format.bits_per_channel == 32) {
            std::memcpy(target, &value, sizeof(value));
        } else if (format.sample_type == SampleType::floating_point &&
                   format.bits_per_channel == 16) {
            const std::uint16_t half = float_to_half(value);
            std::memcpy(target, &half, sizeof(half));
        } else if (format.bits_per_channel == 16) {
            const std::uint16_t encoded =
                static_cast<std::uint16_t>(std::lround(clamp_unit(value) * 65535.0F));
            std::memcpy(target, &encoded, sizeof(encoded));
        } else {
            *target = static_cast<std::byte>(std::lround(clamp_unit(value) * 255.0F));
        }
    }
}

void write_rgba8_pixel(std::byte* destination, Pixel pixel, bool bgra, bool linear_rgb) {
    const auto encode = [linear_rgb](float value) {
        return linear_rgb ? static_cast<std::byte>(detail::linear_to_srgb8(value))
                          : static_cast<std::byte>(std::lround(clamp_unit(value) * 255.0F));
    };
    destination[bgra ? 2U : 0U] = encode(pixel.red);
    destination[1] = encode(pixel.green);
    destination[bgra ? 0U : 2U] = encode(pixel.blue);
    destination[3] = static_cast<std::byte>(std::lround(clamp_unit(pixel.alpha) * 255.0F));
}

float kernel(ResamplingMethod method, float value) {
    value = std::abs(value);
    if (method == ResamplingMethod::linear)
        return value < 1.0F ? 1.0F - value : 0.0F;
    if (method == ResamplingMethod::nearest)
        return value < 0.5F ? 1.0F : 0.0F;
    if (value >= 3.0F)
        return 0.0F;
    if (value < 0.000001F)
        return 1.0F;
    constexpr float kPi = 3.14159265358979323846F;
    const float scaled = kPi * value;
    return (std::sin(scaled) / scaled) * (std::sin(scaled / 3.0F) / (scaled / 3.0F));
}

Result<std::vector<std::pair<int, float>>> weights(int source_extent, int target_extent, int target,
                                                   ResamplingMethod method, std::stop_token stop) {
    if (stop.stop_requested()) {
        return Status::error(ErrorCode::cancelled, "Image operation was cancelled.");
    }
    if (method == ResamplingMethod::nearest) {
        const int source =
            std::clamp(static_cast<int>(std::floor((static_cast<double>(target) + 0.5) *
                                                   source_extent / target_extent)),
                       0, source_extent - 1);
        return std::vector<std::pair<int, float>>{{source, 1.0F}};
    }
    const float scale = static_cast<float>(target_extent) / static_cast<float>(source_extent);
    const float filter_scale = std::min(1.0F, scale);
    const float radius = (method == ResamplingMethod::linear ? 1.0F : 3.0F) / filter_scale;
    const float center = (static_cast<float>(target) + 0.5F) / scale - 0.5F;
    const int first = static_cast<int>(std::ceil(center - radius));
    const int last = static_cast<int>(std::floor(center + radius));
    std::vector<std::pair<int, float>> result;
    float total = 0.0F;
    for (int source = first; source <= last; ++source) {
        if (((source - first) & 1023) == 0 && stop.stop_requested()) {
            return Status::error(ErrorCode::cancelled, "Image operation was cancelled.");
        }
        const float weight = kernel(method, (center - static_cast<float>(source)) * filter_scale);
        if (weight == 0.0F)
            continue;
        const int clamped = std::clamp(source, 0, source_extent - 1);
        // Source indices, including the repeated clamped edge samples, are monotonic.
        if (result.empty() || result.back().first != clamped)
            result.emplace_back(clamped, weight);
        else
            result.back().second += weight;
        total += weight;
    }
    if (std::abs(total) > 0.000001F) {
        for (auto& item : result)
            item.second /= total;
    }
    return result;
}

struct PackedWeights final {
    std::vector<std::size_t> offsets;
    std::vector<int> indices;
    std::vector<float> values;
    std::size_t maximum_count = 0;
};

Result<PackedWeights> pack_weights(int source_extent, int target_extent, ResamplingMethod method,
                                   std::stop_token stop) {
    PackedWeights packed;
    try {
        packed.offsets.reserve(static_cast<std::size_t>(target_extent) + 1U);
        packed.offsets.push_back(0);
        for (int target = 0; target < target_extent; ++target) {
            Result<std::vector<std::pair<int, float>>> coefficients =
                weights(source_extent, target_extent, target, method, stop);
            if (!coefficients)
                return coefficients.error();
            packed.maximum_count = std::max(packed.maximum_count, coefficients.value().size());
            for (const auto& [index, value] : coefficients.value()) {
                packed.indices.push_back(index);
                packed.values.push_back(value);
            }
            packed.offsets.push_back(packed.indices.size());
        }
    } catch (const std::bad_alloc&) {
        return Status::error(ErrorCode::out_of_memory,
                             "Could not allocate resize coefficient tables.");
    }
    return packed;
}

struct SourceMajorWeights final {
    std::vector<std::size_t> offsets;
    std::vector<std::uint32_t> targets;
    std::vector<float> values;
    std::vector<int> first_sources;
    std::vector<int> last_sources;
    std::size_t maximum_active_targets = 0;
};

Result<SourceMajorWeights> invert_weights(const PackedWeights& target_major,
                                          std::uint32_t source_extent, std::uint32_t target_extent,
                                          std::stop_token stop) {
    SourceMajorWeights result;
    try {
        result.offsets.assign(static_cast<std::size_t>(source_extent) + 1U, 0);
        result.first_sources.assign(target_extent, -1);
        result.last_sources.assign(target_extent, -1);
        std::vector<std::int64_t> active_delta(static_cast<std::size_t>(source_extent) + 1U, 0);

        for (std::uint32_t target = 0; target < target_extent; ++target) {
            if ((target & 255U) == 0U && stop.stop_requested()) {
                return Status::error(ErrorCode::cancelled, "Image operation was cancelled.");
            }
            const std::size_t first = target_major.offsets[target];
            const std::size_t last = target_major.offsets[target + 1U];
            if (first == last) {
                return Status::error(ErrorCode::internal_error,
                                     "Resize filter produced an empty target row.");
            }
            result.first_sources[target] = target_major.indices[first];
            result.last_sources[target] = target_major.indices[last - 1U];
            ++active_delta[static_cast<std::size_t>(result.first_sources[target])];
            if (static_cast<std::uint32_t>(result.last_sources[target]) + 1U < source_extent) {
                --active_delta[static_cast<std::size_t>(result.last_sources[target]) + 1U];
            }
            for (std::size_t coefficient = first; coefficient < last; ++coefficient) {
                ++result.offsets[static_cast<std::size_t>(target_major.indices[coefficient]) + 1U];
            }
        }

        std::size_t active = 0;
        for (std::uint32_t source = 0; source < source_extent; ++source) {
            result.offsets[source + 1U] += result.offsets[source];
            const std::int64_t next = static_cast<std::int64_t>(active) + active_delta[source];
            if (next < 0) {
                return Status::error(ErrorCode::internal_error,
                                     "Resize activity table is inconsistent.");
            }
            active = static_cast<std::size_t>(next);
            result.maximum_active_targets = std::max(result.maximum_active_targets, active);
        }

        result.targets.resize(target_major.indices.size());
        result.values.resize(target_major.values.size());
        std::vector<std::size_t> cursors = result.offsets;
        for (std::uint32_t target = 0; target < target_extent; ++target) {
            for (std::size_t coefficient = target_major.offsets[target];
                 coefficient < target_major.offsets[target + 1U]; ++coefficient) {
                const std::size_t source =
                    static_cast<std::size_t>(target_major.indices[coefficient]);
                const std::size_t destination = cursors[source]++;
                result.targets[destination] = target;
                result.values[destination] = target_major.values[coefficient];
            }
        }
    } catch (const std::bad_alloc&) {
        return Status::error(ErrorCode::out_of_memory,
                             "Could not allocate source-major resize tables.");
    }
    return result;
}

std::uint32_t resize_thread_count(const ResizeOptions& options, std::size_t row_ring_bytes) {
    std::uint32_t available = std::thread::hardware_concurrency();
    if (available == 0)
        available = 1;
    std::uint32_t limit =
        options.maximum_threads == 0 ? available : std::min(available, options.maximum_threads);
    limit = std::clamp<std::uint32_t>(limit, 1, options.height);
    if (options.maximum_threads == 0 && row_ring_bytes != 0) {
        constexpr std::size_t kAutomaticWorkingSet = std::size_t{256} << 20U;
        limit = std::min<std::uint32_t>(limit, static_cast<std::uint32_t>(std::max<std::size_t>(
                                                   1, kAutomaticWorkingSet / row_ring_bytes)));
    }
    return limit;
}

Pixel add_weighted(Pixel total, Pixel value, float weight, bool premultiply) {
    if (premultiply) {
        total.red += value.red * value.alpha * weight;
        total.green += value.green * value.alpha * weight;
        total.blue += value.blue * value.alpha * weight;
    } else {
        total.red += value.red * weight;
        total.green += value.green * weight;
        total.blue += value.blue * weight;
    }
    total.alpha += value.alpha * weight;
    return total;
}

void finish_pixel(Pixel* pixel, bool premultiply) {
    if (premultiply && pixel->alpha > 0.000001F) {
        pixel->red /= pixel->alpha;
        pixel->green /= pixel->alpha;
        pixel->blue /= pixel->alpha;
    }
    if (pixel->alpha <= 0.000001F)
        pixel->red = pixel->green = pixel->blue = 0.0F;
}

bool filter_horizontal_row(const ImageView& source, std::uint32_t source_y,
                           const PackedWeights& horizontal, const ResizeOptions& options,
                           bool specialized_rgba8, bool bgra8, std::span<Pixel> output,
                           std::stop_token stop) {
    for (std::uint32_t x = 0; x < options.width; ++x) {
        if ((x & 255U) == 0U && stop.stop_requested())
            return false;
        Pixel value{};
        for (std::size_t index = horizontal.offsets[x]; index < horizontal.offsets[x + 1U];
             ++index) {
            const std::uint32_t source_x = static_cast<std::uint32_t>(horizontal.indices[index]);
            const Pixel sample =
                specialized_rgba8
                    ? read_rgba8_pixel(source, source_x, source_y, bgra8, options.linear_rgb)
                    : read_pixel(source, source_x, source_y, options.linear_rgb);
            value =
                add_weighted(value, sample, horizontal.values[index], options.premultiply_alpha);
        }
        finish_pixel(&value, options.premultiply_alpha);
        output[x] = value;
    }
    return true;
}

Result<void> filter_horizontal_input_row(
    const RasterSource& source, std::uint32_t source_width, const PixelFormat& source_format,
    std::size_t source_row_bytes, std::uint32_t source_y, const PackedWeights& horizontal,
    const ResizeOptions& options, bool specialized_rgba8, bool bgra8, std::span<Pixel> output,
    snow::memory::PixelArray<std::byte>& scratch, std::stop_token stop) {
    if (scratch.size() != source_row_bytes)
        scratch.resize(source_row_bytes);
    Result<void> read = source.read_rows(source_y, 1, source_row_bytes, scratch, stop);
    if (!read)
        return read;
    const ImageView row_view{source_width, 1, source_format, source_row_bytes, scratch};
    if (!filter_horizontal_row(row_view, 0, horizontal, options, specialized_rgba8, bgra8, output,
                               stop)) {
        return Status::error(ErrorCode::cancelled, "Image operation was cancelled.");
    }
    return {};
}

bool write_resize_row(std::span<std::byte> output_pixels, std::size_t output_stride,
                      std::uint32_t output_y, std::size_t bytes_per_pixel,
                      const PixelFormat& format, const ResizeOptions& options,
                      bool specialized_rgba8, bool bgra8, std::span<Pixel> row,
                      std::stop_token stop) {
    std::byte* output = output_pixels.data() + static_cast<std::size_t>(output_y) * output_stride;
    for (std::uint32_t x = 0; x < options.width; ++x) {
        if ((x & 255U) == 0U && stop.stop_requested())
            return false;
        finish_pixel(&row[x], options.premultiply_alpha);
        std::byte* destination = output + static_cast<std::size_t>(x) * bytes_per_pixel;
        if (specialized_rgba8) {
            write_rgba8_pixel(destination, row[x], bgra8, options.linear_rgb);
        } else {
            write_pixel(destination, row[x], format, options.linear_rgb);
        }
    }
    return true;
}

bool exceeds_worker_cache(std::size_t ring_bytes, std::size_t ring_rows, std::uint64_t budget) {
    if (static_cast<std::uint64_t>(ring_bytes) > budget)
        return true;
    // Account conservatively for the source-to-slot index used by the cached path.
    constexpr std::uint64_t kIndexBytesPerRow = 32U;
    const std::uint64_t remaining = budget - static_cast<std::uint64_t>(ring_bytes);
    return ring_rows > remaining / kIndexBytesPerRow;
}

struct ResizeTables final {
    PackedWeights horizontal;
    PackedWeights vertical;
    std::optional<SourceMajorWeights> source_major;
    std::size_t ring_rows = 0;
    std::size_t ring_bytes = 0;
};

Result<ResizeTables> prepare_resize_tables(std::uint32_t source_width, std::uint32_t source_height,
                                           const ResizeOptions& options, std::stop_token stop) {
    ResizeTables tables;
    if (source_width == options.width && source_height == options.height)
        return tables;
    auto horizontal = pack_weights(static_cast<int>(source_width), static_cast<int>(options.width),
                                   options.method, stop);
    if (!horizontal)
        return horizontal.error();
    tables.horizontal = std::move(horizontal).value();
    auto vertical = pack_weights(static_cast<int>(source_height), static_cast<int>(options.height),
                                 options.method, stop);
    if (!vertical)
        return vertical.error();
    tables.vertical = std::move(vertical).value();
    tables.ring_rows = std::max<std::size_t>(1, tables.vertical.maximum_count);
    if (options.width > std::numeric_limits<std::size_t>::max() / sizeof(Pixel) / tables.ring_rows)
        return Status::error(ErrorCode::limit_exceeded, "Resize row-ring size overflows.");
    tables.ring_bytes = static_cast<std::size_t>(options.width) * sizeof(Pixel) * tables.ring_rows;
    const bool unbounded =
        options.maximum_worker_cache_bytes == std::numeric_limits<std::uint64_t>::max();
    if (!unbounded && source_height > options.height &&
        (tables.ring_rows > kDefaultResizeMaximumCachedRows ||
         exceeds_worker_cache(tables.ring_bytes, tables.ring_rows,
                              options.maximum_worker_cache_bytes))) {
        auto inverted = invert_weights(tables.vertical, source_height, options.height, stop);
        if (!inverted)
            return inverted.error();
        tables.source_major = std::move(inverted).value();
        tables.vertical = {};
    }
    return tables;
}

Result<void> resize_packed_into(const RasterSource& source, std::uint32_t source_width,
                                std::uint32_t source_height, const PixelFormat& source_format,
                                const ResizeOptions& options, std::span<std::byte> output_pixels,
                                std::size_t output_stride, std::stop_token stop,
                                const ResizeTables* prepared = nullptr,
                                std::uint32_t output_first = 0, std::uint32_t output_count = 0) {
    if (options.width == 0 || options.height == 0) {
        return Status::error(ErrorCode::invalid_argument, "Resize dimensions must be non-zero.");
    }
    if (output_count == 0)
        output_count = options.height;
    if (output_first >= options.height || output_count > options.height - output_first)
        return Status::error(ErrorCode::invalid_argument, "Resize output row range is invalid.");
    const std::uint32_t output_last = output_first + output_count;
    const std::uint64_t count = static_cast<std::uint64_t>(options.width) * options.height;
    if (count > (std::uint64_t{1} << 32U)) {
        return Status::error(ErrorCode::limit_exceeded, "Resized image exceeds the pixel limit.");
    }
    Result<void> processable = validate_processable_format(source_format);
    if (!processable)
        return processable.error();
    if (source_width > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
        source_height > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
        options.width > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
        options.height > static_cast<std::uint32_t>(std::numeric_limits<int>::max())) {
        return Status::error(ErrorCode::limit_exceeded,
                             "Resize dimensions exceed the filter index range.");
    }
    Result<std::size_t> bytes_per_pixel = source_format.bytes_per_pixel();
    if (!bytes_per_pixel)
        return bytes_per_pixel.error();
    if (options.width > std::numeric_limits<std::size_t>::max() / bytes_per_pixel.value()) {
        return Status::error(ErrorCode::limit_exceeded, "Resized image row size overflows.");
    }
    const std::size_t row_bytes = static_cast<std::size_t>(options.width) * bytes_per_pixel.value();
    if (output_stride < row_bytes || output_pixels.size() < row_bytes ||
        output_count - 1U > (output_pixels.size() - row_bytes) / output_stride) {
        return Status::error(ErrorCode::invalid_argument, "Resize output storage is too small.");
    }
    if (source_width == options.width && source_height == options.height) {
        constexpr std::uint32_t kRowsPerRead = 64;
        for (std::uint32_t first = 0; first < output_count; first += kRowsPerRead) {
            const std::uint32_t row_count = std::min(kRowsPerRead, output_count - first);
            const std::size_t offset = static_cast<std::size_t>(first) * output_stride;
            const std::size_t capacity =
                static_cast<std::size_t>(row_count - 1U) * output_stride + row_bytes;
            Result<void> read = source.read_rows(output_first + first, row_count, output_stride,
                                                 output_pixels.subspan(offset, capacity), stop);
            if (!read)
                return read;
        }
        return {};
    }
    std::optional<ResizeTables> owned_tables;
    if (prepared == nullptr) {
        auto tables = prepare_resize_tables(source_width, source_height, options, stop);
        if (!tables)
            return tables.error();
        owned_tables = std::move(tables).value();
        prepared = &*owned_tables;
    }
    const auto& horizontal = prepared->horizontal;
    const auto& vertical = prepared->vertical;
    const std::size_t ring_rows = prepared->ring_rows;
    const std::size_t ring_bytes = prepared->ring_bytes;
    const bool rgba8 = source_format == kRgba8;
    const bool bgra8 = source_format == kBgra8;
    const bool specialized_rgba8 = rgba8 || bgra8;

    if (prepared->source_major) {
        const auto& inverted = *prepared->source_major;
        const std::size_t active_rows =
            std::min<std::size_t>(inverted.maximum_active_targets, output_count);
        if (active_rows == 0 ||
            options.width > std::numeric_limits<std::size_t>::max() / sizeof(Pixel) / active_rows) {
            return Status::error(ErrorCode::limit_exceeded,
                                 "Streaming resize accumulator size overflows.");
        }
        try {
            snow::memory::PixelArray<Pixel> horizontal_row(options.width);
            snow::memory::PixelArray<std::byte> source_row;
            snow::memory::PixelArray<Pixel> accumulators(active_rows * options.width);
            constexpr std::size_t kNoSlot = std::numeric_limits<std::size_t>::max();
            std::vector<std::size_t> target_slots(output_count, kNoSlot);
            std::vector<std::size_t> free_slots;
            free_slots.reserve(active_rows);
            for (std::size_t slot = active_rows; slot > 0; --slot)
                free_slots.push_back(slot - 1U);

            int first_source = static_cast<int>(source_height);
            int last_source = -1;
            for (std::uint32_t target = output_first; target < output_last; ++target) {
                first_source = std::min(first_source, inverted.first_sources[target]);
                last_source = std::max(last_source, inverted.last_sources[target]);
            }
            for (std::uint32_t source_y = static_cast<std::uint32_t>(first_source);
                 source_y <= static_cast<std::uint32_t>(last_source); ++source_y) {
                if (stop.stop_requested()) {
                    return Status::error(ErrorCode::cancelled, "Image operation was cancelled.");
                }
                const auto begin = inverted.targets.begin() +
                                   static_cast<std::ptrdiff_t>(inverted.offsets[source_y]);
                const auto end = inverted.targets.begin() +
                                 static_cast<std::ptrdiff_t>(inverted.offsets[source_y + 1U]);
                const std::size_t first = static_cast<std::size_t>(
                    std::lower_bound(begin, end, output_first) - inverted.targets.begin());
                const std::size_t last = static_cast<std::size_t>(
                    std::lower_bound(begin, end, output_last) - inverted.targets.begin());
                if (first == last)
                    continue;
                Result<void> filtered = filter_horizontal_input_row(
                    source, source_width, source_format,
                    static_cast<std::size_t>(source_width) * bytes_per_pixel.value(), source_y,
                    horizontal, options, specialized_rgba8, bgra8, horizontal_row, source_row,
                    stop);
                if (!filtered)
                    return filtered;
                for (std::size_t coefficient = first; coefficient < last; ++coefficient) {
                    const std::uint32_t target = inverted.targets[coefficient];
                    const auto local_target = target - output_first;
                    if (inverted.first_sources[target] == static_cast<int>(source_y)) {
                        if (free_slots.empty()) {
                            return Status::error(
                                ErrorCode::internal_error,
                                "Streaming resize exhausted its active-row table.");
                        }
                        const std::size_t slot = free_slots.back();
                        free_slots.pop_back();
                        target_slots[local_target] = slot;
                        std::fill_n(accumulators.data() + slot * options.width, options.width,
                                    Pixel{});
                    }
                    const std::size_t slot = target_slots[local_target];
                    if (slot == kNoSlot) {
                        return Status::error(ErrorCode::internal_error,
                                             "Streaming resize target has no accumulator.");
                    }
                    Pixel* accumulator = accumulators.data() + slot * options.width;
                    const float weight = inverted.values[coefficient];
                    for (std::uint32_t x = 0; x < options.width; ++x) {
                        if ((x & 1023U) == 0U && stop.stop_requested()) {
                            return Status::error(ErrorCode::cancelled,
                                                 "Image operation was cancelled.");
                        }
                        accumulator[x] = add_weighted(accumulator[x], horizontal_row[x], weight,
                                                      options.premultiply_alpha);
                    }
                    if (inverted.last_sources[target] == static_cast<int>(source_y)) {
                        if (!write_resize_row(output_pixels, output_stride, local_target,
                                              bytes_per_pixel.value(), source_format, options,
                                              specialized_rgba8, bgra8,
                                              std::span<Pixel>(accumulator, options.width), stop)) {
                            return Status::error(ErrorCode::cancelled,
                                                 "Image operation was cancelled.");
                        }
                        target_slots[local_target] = kNoSlot;
                        free_slots.push_back(slot);
                    }
                }
            }
            if (free_slots.size() != active_rows) {
                return Status::error(ErrorCode::internal_error,
                                     "Streaming resize did not finalize every target row.");
            }
        } catch (const std::bad_alloc&) {
            return Status::error(ErrorCode::out_of_memory,
                                 "Could not allocate streaming resize accumulators.");
        }
        return {};
    }

    const std::uint32_t thread_count =
        !has_access(source.access(), RasterAccess::concurrent_reads)
            ? 1U
            : std::min(resize_thread_count(options, ring_bytes), output_count);
    std::stop_source failure_stop;
    std::stop_callback external_stop(stop, [&failure_stop] { failure_stop.request_stop(); });
    std::atomic<bool> failed = false;
    Status failure;
    std::mutex failure_mutex;

    const auto run_band = [&](std::uint32_t first_y, std::uint32_t last_y) {
        try {
            snow::memory::PixelArray<Pixel> ring(ring_rows * options.width);
            std::vector<int> ring_sources(ring_rows, -1);
            std::vector<const Pixel*> vertical_rows(ring_rows);
            snow::memory::PixelArray<std::byte> source_row;
            std::unordered_map<int, std::size_t> source_slots;
            const bool indexed_slots = ring_rows > 32U;
            if (indexed_slots)
                source_slots.reserve(ring_rows);
            std::size_t next_slot = 0;
            const auto cancelled = [&] {
                return stop.stop_requested() || failure_stop.stop_requested();
            };
            for (std::uint32_t y = first_y; y < last_y && !cancelled(); ++y) {
                const std::size_t vertical_first = vertical.offsets[y];
                const std::size_t vertical_last = vertical.offsets[y + 1U];
                for (std::size_t coefficient = vertical_first; coefficient < vertical_last;
                     ++coefficient) {
                    const int source_y = vertical.indices[coefficient];
                    const bool already_cached =
                        indexed_slots ? source_slots.contains(source_y)
                                      : std::find(ring_sources.begin(), ring_sources.end(),
                                                  source_y) != ring_sources.end();
                    if (already_cached) {
                        continue;
                    }
                    std::size_t slot = next_slot++ % ring_rows;
                    for (std::size_t attempt = 0; attempt < ring_rows; ++attempt) {
                        const int candidate = ring_sources[slot];
                        const auto required = std::lower_bound(
                            vertical.indices.begin() + static_cast<std::ptrdiff_t>(vertical_first),
                            vertical.indices.begin() + static_cast<std::ptrdiff_t>(vertical_last),
                            candidate);
                        if (candidate < 0 ||
                            required == vertical.indices.begin() +
                                            static_cast<std::ptrdiff_t>(vertical_last) ||
                            *required != candidate) {
                            break;
                        }
                        slot = (slot + 1U) % ring_rows;
                    }
                    next_slot = slot + 1U;
                    if (indexed_slots && ring_sources[slot] >= 0)
                        source_slots.erase(ring_sources[slot]);
                    ring_sources[slot] = source_y;
                    if (indexed_slots)
                        source_slots.emplace(source_y, slot);
                    Pixel* horizontal_row = ring.data() + slot * options.width;
                    Result<void> filtered = filter_horizontal_input_row(
                        source, source_width, source_format,
                        static_cast<std::size_t>(source_width) * bytes_per_pixel.value(),
                        static_cast<std::uint32_t>(source_y), horizontal, options,
                        specialized_rgba8, bgra8, std::span<Pixel>(horizontal_row, options.width),
                        source_row, failure_stop.get_token());
                    if (!filtered) {
                        std::lock_guard lock(failure_mutex);
                        if (!failed.exchange(true))
                            failure = filtered.error();
                        failure_stop.request_stop();
                        return;
                    }
                }
                // Row slots are invariant across every column of this output row.
                // Resolve them once, keeping the coefficient accumulation order.
                for (std::size_t coefficient = vertical_first; coefficient < vertical_last;
                     ++coefficient) {
                    const int source_y = vertical.indices[coefficient];
                    const std::size_t slot =
                        indexed_slots
                            ? source_slots.at(source_y)
                            : static_cast<std::size_t>(
                                  std::find(ring_sources.begin(), ring_sources.end(), source_y) -
                                  ring_sources.begin());
                    vertical_rows[coefficient - vertical_first] =
                        ring.data() + slot * options.width;
                }
                std::byte* output_row = output_pixels.data() +
                                        static_cast<std::size_t>(y - output_first) * output_stride;
                for (std::uint32_t x = 0; x < options.width; ++x) {
                    if ((x & 255U) == 0U && cancelled())
                        return;
                    Pixel value{};
                    for (std::size_t coefficient = vertical_first; coefficient < vertical_last;
                         ++coefficient) {
                        value =
                            add_weighted(value, vertical_rows[coefficient - vertical_first][x],
                                         vertical.values[coefficient], options.premultiply_alpha);
                    }
                    finish_pixel(&value, options.premultiply_alpha);
                    std::byte* destination =
                        output_row + static_cast<std::size_t>(x) * bytes_per_pixel.value();
                    if (specialized_rgba8) {
                        write_rgba8_pixel(destination, value, bgra8, options.linear_rgb);
                    } else {
                        write_pixel(destination, value, source_format, options.linear_rgb);
                    }
                }
            }
        } catch (const std::bad_alloc&) {
            std::lock_guard lock(failure_mutex);
            if (!failed.exchange(true)) {
                failure =
                    Status::error(ErrorCode::out_of_memory, "Could not allocate resize row rings.");
            }
            failure_stop.request_stop();
        } catch (...) {
            std::lock_guard lock(failure_mutex);
            if (!failed.exchange(true)) {
                failure = Status::error(ErrorCode::internal_error,
                                        "Parallel image resize failed unexpectedly.");
            }
            failure_stop.request_stop();
        }
    };

    std::vector<std::jthread> workers;
    try {
        if (thread_count == 1) {
            run_band(output_first, output_last);
        } else {
            workers.reserve(thread_count);
            for (std::uint32_t index = 0; index < thread_count; ++index) {
                const std::uint32_t first =
                    output_first +
                    static_cast<std::uint32_t>(static_cast<std::uint64_t>(output_count) * index /
                                               thread_count);
                const std::uint32_t last =
                    output_first +
                    static_cast<std::uint32_t>(static_cast<std::uint64_t>(output_count) *
                                               (index + 1U) / thread_count);
                workers.emplace_back(run_band, first, last);
            }
        }
    } catch (const std::system_error&) {
        failure_stop.request_stop();
        workers.clear();
        return Status::error(ErrorCode::internal_error, "Could not start resize worker threads.");
    }
    workers.clear();
    if (failed.load())
        return failure;
    if (stop.stop_requested()) {
        return Status::error(ErrorCode::cancelled, "Image operation was cancelled.");
    }
    return {};
}

} // namespace

Result<void> resize_raster_into(const RasterSource& source, const ResizeOptions& options,
                                MutableImageView destination, std::stop_token stop) {
    try {
        Result<void> descriptor_status = source.descriptor().validate();
        if (!descriptor_status)
            return descriptor_status;
        const auto& frame = source.descriptor();
        if (destination.width != options.width || destination.height != options.height ||
            destination.format != frame.format) {
            return Status::error(
                ErrorCode::invalid_argument,
                "Resize destination dimensions and format must match the requested output.");
        }
        return resize_packed_into(source, frame.width, frame.height, frame.format, options,
                                  destination.pixels, destination.row_stride, stop);
    } catch (const std::bad_alloc&) {
        return Status::error(ErrorCode::out_of_memory, "Raster resize ran out of memory.");
    } catch (...) {
        return Status::error(ErrorCode::internal_error, "Raster resize failed unexpectedly.");
    }
}

namespace {
class PreparedResizeRaster final : public RasterSource {
  public:
    PreparedResizeRaster(std::shared_ptr<const RasterSource> source, ResizeOptions options,
                         ResizeTables tables)
        : source_(std::move(source)), options_(options), tables_(std::move(tables)),
          descriptor_(source_->descriptor()) {
        descriptor_.width = options_.width;
        descriptor_.height = options_.height;
    }

    const RasterDescriptor& descriptor() const noexcept override {
        return descriptor_;
    }
    RasterAccess access() const noexcept override {
        const auto reads = RasterAccess::random_rows;
        return has_access(source_->access(), RasterAccess::concurrent_reads)
                   ? reads | RasterAccess::concurrent_reads
                   : reads;
    }
    Result<void> read_rows(std::uint32_t first, std::uint32_t count, std::size_t stride,
                           std::span<std::byte> destination, std::stop_token stop) const override {
        if (count == 0 || first >= options_.height || count > options_.height - first)
            return Status::error(ErrorCode::invalid_argument,
                                 "Resize output row range is invalid.");
        if (stop.stop_requested())
            return Status::error(ErrorCode::cancelled, "Image operation was cancelled.");
        const auto& input = source_->descriptor();
        return resize_packed_into(*source_, input.width, input.height, input.format, options_,
                                  destination, stride, stop, &tables_, first, count);
    }

  private:
    std::shared_ptr<const RasterSource> source_;
    ResizeOptions options_;
    ResizeTables tables_;
    RasterDescriptor descriptor_;
};
} // namespace

Result<std::shared_ptr<const RasterSource>>
prepare_resized_raster(std::shared_ptr<const RasterSource> source, const ResizeOptions& options,
                       std::stop_token stop) {
    try {
        if (!source)
            return Status::error(ErrorCode::invalid_argument, "Resize source is unavailable.");
        auto valid = source->descriptor().validate();
        if (!valid)
            return valid.error();
        const auto& frame = source->descriptor();
        if (!has_access(source->access(), RasterAccess::random_rows))
            return Status::error(ErrorCode::unsupported_feature,
                                 "Prepared resize requires random row access.");
        valid = validate_processable_format(frame.format);
        if (!valid)
            return valid.error();
        if (options.width == 0 || options.height == 0 ||
            frame.width > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
            frame.height > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
            options.width > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
            options.height > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
            std::uint64_t{options.width} * options.height > (std::uint64_t{1} << 32U))
            return Status::error(ErrorCode::limit_exceeded,
                                 "Resize dimensions exceed the filter limits.");
        if (stop.stop_requested())
            return Status::error(ErrorCode::cancelled, "Image operation was cancelled.");
        auto tables = prepare_resize_tables(frame.width, frame.height, options, stop);
        if (!tables)
            return tables.error();
        return std::shared_ptr<const RasterSource>(std::make_shared<PreparedResizeRaster>(
            std::move(source), options, std::move(tables).value()));
    } catch (const std::bad_alloc&) {
        return Status::error(ErrorCode::out_of_memory, "Resize preparation ran out of memory.");
    } catch (...) {
        return Status::error(ErrorCode::internal_error, "Resize preparation failed unexpectedly.");
    }
}

Result<AlphaContent> classify_alpha(ImageView image, std::stop_token stop) {
    Result<void> valid = image.validate();
    if (!valid)
        return valid.error();
    const PixelFormat& format = image.format;
    const bool alpha_layout = format.channels == ChannelLayout::gray_alpha ||
                              format.channels == ChannelLayout::rgba ||
                              format.channels == ChannelLayout::bgra;
    if (format.alpha == AlphaMode::none || !alpha_layout) {
        return AlphaContent::opaque;
    }
    if ((format.sample_type == SampleType::unsigned_integer && format.bits_per_channel != 8 &&
         format.bits_per_channel != 16) ||
        (format.sample_type == SampleType::floating_point && format.bits_per_channel != 16 &&
         format.bits_per_channel != 32) ||
        format.sample_type == SampleType::signed_integer) {
        return Status::error(ErrorCode::unsupported_feature,
                             "Alpha classification does not support this sample type.");
    }
    const std::size_t sample_bytes = format.bits_per_channel / 8U;
    const std::size_t pixel_bytes = static_cast<std::size_t>(format.channel_count()) * sample_bytes;
    const std::size_t alpha_offset = pixel_bytes - sample_bytes;
    const auto read_u16 = [&](const std::byte* sample) {
        const auto first = std::to_integer<std::uint16_t>(sample[0]);
        const auto second = std::to_integer<std::uint16_t>(sample[1]);
        return static_cast<std::uint16_t>(format.little_endian ? first | (second << 8U)
                                                               : (first << 8U) | second);
    };
    const auto half_to_float = [](std::uint16_t half) {
        const std::uint32_t sign = static_cast<std::uint32_t>(half & 0x8000U) << 16U;
        std::uint32_t exponent = (half >> 10U) & 0x1FU;
        std::uint32_t mantissa = half & 0x3FFU;
        std::uint32_t bits = 0;
        if (exponent == 0U) {
            if (mantissa == 0U) {
                bits = sign;
            } else {
                exponent = 1U;
                while ((mantissa & 0x400U) == 0U) {
                    mantissa <<= 1U;
                    --exponent;
                }
                bits = sign | ((exponent + 112U) << 23U) | ((mantissa & 0x3FFU) << 13U);
            }
        } else if (exponent == 31U) {
            bits = sign | 0x7F800000U | (mantissa << 13U);
        } else {
            bits = sign | ((exponent + 112U) << 23U) | (mantissa << 13U);
        }
        float value = 0.0F;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    };

    for (std::uint32_t y = 0; y < image.height; ++y) {
        if (stop.stop_requested()) {
            return Status::error(ErrorCode::cancelled, "Alpha classification was cancelled.");
        }
        const std::byte* row = image.pixels.data() + static_cast<std::size_t>(y) * image.row_stride;
        std::uint32_t scalar_start = 0;
#if defined(SNOW_IMAGE_HAS_SSE2) || defined(SNOW_IMAGE_HAS_NEON)
        if (format.sample_type == SampleType::unsigned_integer &&
            (sample_bytes == 1 || sample_bytes == 2) && pixel_bytes <= 16 &&
            16 % pixel_bytes == 0) {
            const std::uint32_t pixels_per_vector = static_cast<std::uint32_t>(16 / pixel_bytes);
#if defined(SNOW_IMAGE_HAS_SSE2)
            unsigned expected_mask = 0;
            for (std::size_t pixel = 0; pixel < 16; pixel += pixel_bytes) {
                for (std::size_t byte = 0; byte < sample_bytes; ++byte)
                    expected_mask |= 1U << (pixel + alpha_offset + byte);
            }
            const __m128i opaque_bytes = _mm_set1_epi8(static_cast<char>(0xFF));
            while (image.width - scalar_start >= pixels_per_vector) {
                const auto* packed = reinterpret_cast<const __m128i*>(
                    row + static_cast<std::size_t>(scalar_start) * pixel_bytes);
                const __m128i samples = _mm_loadu_si128(packed);
                const unsigned equal_mask =
                    static_cast<unsigned>(_mm_movemask_epi8(_mm_cmpeq_epi8(samples, opaque_bytes)));
                if ((equal_mask & expected_mask) != expected_mask)
                    return AlphaContent::non_opaque;
                scalar_start += pixels_per_vector;
            }
#else
            std::array<std::uint8_t, 16> ignored_bytes;
            ignored_bytes.fill(0xFF);
            for (std::size_t pixel = 0; pixel < 16; pixel += pixel_bytes) {
                for (std::size_t byte = 0; byte < sample_bytes; ++byte) {
                    ignored_bytes[pixel + alpha_offset + byte] = 0;
                }
            }
            const uint8x16_t ignored = vld1q_u8(ignored_bytes.data());
            while (image.width - scalar_start >= pixels_per_vector) {
                const uint8x16_t samples = vld1q_u8(reinterpret_cast<const std::uint8_t*>(
                    row + static_cast<std::size_t>(scalar_start) * pixel_bytes));
                if (vminvq_u8(vorrq_u8(samples, ignored)) != 0xFF) {
                    return AlphaContent::non_opaque;
                }
                scalar_start += pixels_per_vector;
            }
#endif
        }
#endif
        for (std::uint32_t x = scalar_start; x < image.width; ++x) {
            const std::byte* alpha = row + static_cast<std::size_t>(x) * pixel_bytes + alpha_offset;
            bool opaque = false;
            if (format.sample_type == SampleType::unsigned_integer) {
                opaque = format.bits_per_channel == 8
                             ? alpha[0] == std::byte{0xFF}
                             : read_u16(alpha) == std::numeric_limits<std::uint16_t>::max();
            } else if (format.bits_per_channel == 16) {
                opaque = half_to_float(read_u16(alpha)) >= 1.0F;
            } else {
                std::array<std::byte, 4> native{};
                if (format.little_endian) {
                    std::copy_n(alpha, 4, native.begin());
                } else {
                    std::reverse_copy(alpha, alpha + 4, native.begin());
                }
                float value = 0.0F;
                std::memcpy(&value, native.data(), sizeof(value));
                opaque = value >= 1.0F;
            }
            if (!opaque)
                return AlphaContent::non_opaque;
        }
    }
    return AlphaContent::opaque;
}

Result<AlphaContent> classify_alpha(const Image& image, std::stop_token stop) {
    if (!image.alpha_analysis_)
        return classify_alpha(image.view(), stop);
    detail::AlphaAnalysisState& analysis = *image.alpha_analysis_;
    for (;;) {
        const detail::AlphaAnalysisValue value = analysis.value.load(std::memory_order_acquire);
        if (value == detail::AlphaAnalysisValue::opaque)
            return AlphaContent::opaque;
        if (value == detail::AlphaAnalysisValue::non_opaque) {
            return AlphaContent::non_opaque;
        }
        if (value == detail::AlphaAnalysisValue::unknown) {
            detail::AlphaAnalysisValue expected = detail::AlphaAnalysisValue::unknown;
            if (analysis.value.compare_exchange_strong(
                    expected, detail::AlphaAnalysisValue::analyzing, std::memory_order_acq_rel,
                    std::memory_order_acquire)) {
                Result<AlphaContent> result = classify_alpha(image.view(), stop);
                analysis.value.store(result ? result.value() == AlphaContent::opaque
                                                  ? detail::AlphaAnalysisValue::opaque
                                                  : detail::AlphaAnalysisValue::non_opaque
                                            : detail::AlphaAnalysisValue::unknown,
                                     std::memory_order_release);
                analysis.changed.notify_all();
                return result;
            }
            continue;
        }

        std::unique_lock lock(analysis.mutex);
        const bool changed = analysis.changed.wait(lock, stop, [&analysis] {
            return analysis.value.load(std::memory_order_acquire) !=
                   detail::AlphaAnalysisValue::analyzing;
        });
        if (!changed) {
            return Status::error(ErrorCode::cancelled, "Alpha classification was cancelled.");
        }
    }
}

} // namespace snow::image
