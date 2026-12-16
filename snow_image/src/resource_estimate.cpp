#include "snow/image/resource_estimate.h"
#include "resize_resource_bounds.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <thread>

namespace snow::image {
namespace {

Result<std::uint64_t> checked_add(std::uint64_t left, std::uint64_t right) {
    if (right > std::numeric_limits<std::uint64_t>::max() - left) {
        return Status::error(ErrorCode::limit_exceeded,
                             "The resource estimate exceeds addressable limits.");
    }
    return left + right;
}

Result<std::uint64_t> checked_multiply(std::uint64_t left, std::uint64_t right) {
    if (left != 0 && right > std::numeric_limits<std::uint64_t>::max() / left) {
        return Status::error(ErrorCode::limit_exceeded,
                             "The resource estimate exceeds addressable limits.");
    }
    return left * right;
}

Result<std::uint64_t> scaled(std::uint64_t bytes, std::uint64_t factor, std::uint64_t headroom) {
    auto product = checked_multiply(bytes, factor);
    if (!product)
        return product.error();
    return checked_add(product.value(), headroom);
}

} // namespace

Result<ResizeResourceEstimate> estimate_resize_resources(std::uint32_t source_width,
                                                         std::uint32_t source_height,
                                                         PixelFormat source_format,
                                                         const ResizeOptions& options) {
    if (source_width == 0 || source_height == 0 || options.width == 0 || options.height == 0 ||
        source_width > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
        source_height > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
        options.width > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
        options.height > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
        std::uint64_t{options.width} * options.height > (std::uint64_t{1} << 32U))
        return Status::error(ErrorCode::invalid_argument, "Resize dimensions are invalid.");
    auto pixel_bytes = source_format.bytes_per_pixel();
    if (!pixel_bytes)
        return pixel_bytes.error();
    constexpr std::uint64_t headroom = std::uint64_t{8} << 20U;
    if (source_width == options.width && source_height == options.height)
        return ResizeResourceEstimate{0, headroom};
    const bool nearest = options.method == ResamplingMethod::nearest;
    const double support = nearest ? .5 : options.method == ResamplingMethod::linear ? 1.0 : 3.0;
    auto horizontal = detail::resize_axis_resources(source_width, options.width, support, nearest);
    auto vertical = detail::resize_axis_resources(source_height, options.height, support, nearest);
    if (!horizontal || !vertical)
        return !horizontal ? horizontal.error() : vertical.error();
    auto retained = checked_add(horizontal.value().retained_bytes, vertical.value().retained_bytes);
    if (!retained)
        return retained.error();
    std::uint64_t working =
        std::max(horizontal.value().construction_bytes, vertical.value().construction_bytes);
    auto source_row = checked_multiply(source_width, pixel_bytes.value());
    auto pixel_row = checked_multiply(options.width, sizeof(float) * 4U);
    auto ring = checked_multiply(pixel_row ? pixel_row.value() : 0, vertical.value().maximum_count);
    auto index = checked_multiply(vertical.value().maximum_count, 64U);
    if (!source_row || !pixel_row || !ring || !index)
        return !source_row  ? source_row.error()
               : !pixel_row ? pixel_row.error()
               : !ring      ? ring.error()
                            : index.error();
    auto cached = checked_add(ring.value(), index.value());
    if (!cached)
        return cached.error();
    const bool bounded =
        options.maximum_worker_cache_bytes != std::numeric_limits<std::uint64_t>::max();
    const bool possible_streaming =
        bounded && source_height > options.height &&
        (vertical.value().maximum_count > kDefaultResizeMaximumCachedRows ||
         cached.value() > options.maximum_worker_cache_bytes);
    if (possible_streaming) {
        // The implementation can choose either path near a filter-support boundary. Budget the
        // larger retained representation and both possible read peaks, rather than guessing which
        // coefficients vanish at that boundary.
        auto inverted_entries = checked_multiply(vertical.value().coefficient_count, 8U);
        auto source_offsets =
            checked_multiply(static_cast<std::uint64_t>(source_height) + 1U, sizeof(std::size_t));
        auto target_ranges = checked_multiply(options.height, sizeof(int) * 2U);
        if (!inverted_entries || !source_offsets || !target_ranges)
            return !inverted_entries ? inverted_entries.error()
                   : !source_offsets ? source_offsets.error()
                                     : target_ranges.error();
        auto inverted = checked_add(inverted_entries.value(), source_offsets.value());
        if (!inverted)
            return inverted.error();
        inverted = checked_add(inverted.value(), target_ranges.value());
        if (!inverted)
            return inverted.error();
        retained = checked_add(horizontal.value().retained_bytes,
                               std::max(vertical.value().retained_bytes, inverted.value()));
        if (!retained)
            return retained.error();
        auto inversion_scratch = checked_multiply(source_offsets.value(), 2U);
        if (!inversion_scratch)
            return inversion_scratch.error();
        inversion_scratch = checked_add(
            inversion_scratch.value(), std::min(vertical.value().retained_bytes, inverted.value()));
        if (!inversion_scratch)
            return inversion_scratch.error();
        working = std::max(working, inversion_scratch.value());

        const auto active_rows = static_cast<std::uint64_t>(std::ceil(support * 2.0 + 2.0));
        auto accumulators = checked_multiply(pixel_row.value(), active_rows + 1U);
        auto target_slots = checked_multiply(options.height, sizeof(std::size_t));
        auto free_slots = checked_multiply(active_rows, sizeof(std::size_t));
        if (!accumulators || !target_slots || !free_slots)
            return !accumulators   ? accumulators.error()
                   : !target_slots ? target_slots.error()
                                   : free_slots.error();
        auto streaming = checked_add(accumulators.value(), source_row.value());
        if (!streaming)
            return streaming.error();
        streaming = checked_add(streaming.value(), target_slots.value());
        if (!streaming)
            return streaming.error();
        streaming = checked_add(streaming.value(), free_slots.value());
        if (!streaming)
            return streaming.error();
        working = std::max(working, streaming.value());

        // A cached path admits only its ring plus the implementation's 32-byte index allowance.
        // Our 64-byte index bound additionally covers nodes, buckets, row tags and row pointers.
        auto maximum_index = checked_multiply(
            std::min(vertical.value().maximum_count, kDefaultResizeMaximumCachedRows), 64U);
        auto budgeted_cache = checked_add(options.maximum_worker_cache_bytes,
                                          maximum_index ? maximum_index.value() : 0);
        auto maximum_ring =
            checked_multiply(pixel_row.value(), std::min(vertical.value().maximum_count,
                                                         kDefaultResizeMaximumCachedRows));
        if (!maximum_index || !budgeted_cache || !maximum_ring)
            return !maximum_index    ? maximum_index.error()
                   : !budgeted_cache ? budgeted_cache.error()
                                     : maximum_ring.error();
        auto row_limited = checked_add(maximum_ring.value(), maximum_index.value());
        if (!row_limited)
            return row_limited.error();
        cached = std::min({cached.value(), budgeted_cache.value(), row_limited.value()});
    }
    auto per_worker = checked_add(cached.value(), source_row.value());
    if (!per_worker)
        return per_worker.error();
    per_worker = checked_add(per_worker.value(), pixel_row.value());
    if (!per_worker)
        return per_worker.error();
    const auto hardware = std::max(1U, std::thread::hardware_concurrency());
    const auto threads = std::clamp(
        options.maximum_threads == 0 ? hardware : std::min(hardware, options.maximum_threads), 1U,
        options.height);
    auto read_working = checked_multiply(per_worker.value(), threads);
    if (!read_working)
        return read_working.error();
    working = std::max(working, read_working.value());
    auto total_working = checked_add(working, headroom);
    if (!total_working)
        return total_working.error();
    return ResizeResourceEstimate{retained.value(), total_working.value()};
}

Result<std::uint64_t> estimate_rgba8_encode_resources(std::uint32_t width, std::uint32_t height,
                                                      const EncodeOptions& options) {
    if (width == 0 || height == 0 || options.format == Format::unknown)
        return Status::error(ErrorCode::invalid_argument, "Invalid image dimensions or format.");

    constexpr std::uint64_t mib = 1U << 20U;
    const auto pixels = std::uint64_t{width} * height;
    const auto rgba = checked_multiply(pixels, 4U);
    if (!rgba)
        return rgba.error();

    const bool jpeg = options.format == Format::jpeg;
    const std::uint64_t row_bytes = std::uint64_t{width} * 4U;
    std::uint64_t working =
        std::max(row_bytes * (jpeg ? 16U : 256U), jpeg ? 2U * mib + (256U << 10U) : 32U * mib);
    if (options.format == Format::png)
        return working;

    if (options.format == Format::webp) {
        // Lossy libwebp retains ARGB while building luma, rounded-up chroma
        // planes and, unless verified opaque, a separate alpha plane.
        auto picture = checked_multiply(pixels, 6U);
        if (!picture)
            return picture.error();
        if (!options.lossless) {
            const auto chroma =
                ((std::uint64_t{width} + 1U) / 2U) * ((std::uint64_t{height} + 1U) / 2U) * 2U;
            const auto bytes = scaled(
                pixels, options.verified_alpha_content == AlphaContent::opaque ? 5U : 6U, chroma);
            if (!bytes)
                return bytes.error();
            picture = std::max(picture.value(), bytes.value());
        }
        auto total = checked_add(picture.value(), 8U * mib);
        if (!total)
            return total.error();
        working = total.value();
    } else if (options.format == Format::avif || options.format == Format::heif ||
               options.format == Format::jxl) {
        // These encoders build full codec images even with row input.
        const bool jxl = options.format == Format::jxl;
        auto codec = scaled(rgba.value(), jxl ? 16U : 10U, 64U * mib);
        if (!codec)
            return codec.error();
        working = std::max(working, codec.value());
        if (jxl)
            working = std::max(working, 640U * mib);
    }
    return checked_add(working, rgba.value());
}

} // namespace snow::image
