// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow/image/processing.h"
#include "snow/image/service.h"
#include "../../test-support/memorysnapshot.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace snow::image;
using Clock = std::chrono::steady_clock;
std::uint64_t sink = 0;

struct Options {
    std::string scenario = "allocation";
    std::string input;
    std::uint32_t width = 3840;
    std::uint32_t height = 2160;
    int warmup = 3;
    int count = 30;
};

int number(std::string_view text, bool zeroAllowed = false) {
    int value = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() ||
        value < (zeroAllowed ? 0 : 1))
        throw std::runtime_error("invalid numeric argument");
    return value;
}

Options parseOptions(int argc, char** argv) {
    Options options;
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument(argv[index]);
        if (index + 1 == argc)
            throw std::runtime_error("missing argument value");
        const std::string_view value(argv[++index]);
        if (argument == "--scenario")
            options.scenario = value;
        else if (argument == "--input")
            options.input = value;
        else if (argument == "--width")
            options.width = static_cast<std::uint32_t>(number(value));
        else if (argument == "--height")
            options.height = static_cast<std::uint32_t>(number(value));
        else if (argument == "--warmup")
            options.warmup = number(value, true);
        else if (argument == "--count" || argument == "--repeat")
            options.count = number(value);
        else
            throw std::runtime_error("unknown argument");
    }
    return options;
}

template <typename T> T unwrap(Result<T> result) {
    if (!result)
        throw std::runtime_error(result.error().message);
    return std::move(result).value();
}

void requireResult(Result<void> result) {
    if (!result)
        throw std::runtime_error(result.error().message);
}

void fillRows(std::uint32_t width, std::uint32_t first, std::uint32_t count, std::size_t stride,
              std::span<std::byte> pixels) {
    for (std::uint32_t y = 0; y < count; ++y) {
        auto* row = pixels.data() + static_cast<std::size_t>(y) * stride;
        for (std::uint32_t x = 0; x < width; ++x) {
            const auto value = x * 1664525U + (first + y) * 1013904223U;
            const auto offset = static_cast<std::size_t>(x) * 4;
            row[offset] = static_cast<std::byte>(value >> 3);
            row[offset + 1] = static_cast<std::byte>(value >> 11);
            row[offset + 2] = static_cast<std::byte>(value >> 19);
            row[offset + 3] = static_cast<std::byte>(32 + value % 224);
        }
    }
}

// Stream extreme aspect ratios without allocating a full input raster.
class BenchmarkRows final : public RasterSource {
  public:
    BenchmarkRows(std::uint32_t width, std::uint32_t height, ImageView image)
        : descriptor_{width, height, kRgba8}, image_(image) {}

    const RasterDescriptor& descriptor() const noexcept override {
        return descriptor_;
    }
    RasterAccess access() const noexcept override {
        return RasterAccess::random_rows;
    }
    Result<void> read_rows(std::uint32_t first, std::uint32_t count, std::size_t stride,
                           std::span<std::byte> pixels, std::stop_token stop) const override {
        if (stop.stop_requested())
            return Status::error(ErrorCode::cancelled, "Raster read cancelled.");
        const auto bytes = static_cast<std::size_t>(descriptor_.width) * 4;
        if (!count || first >= descriptor_.height || count > descriptor_.height - first ||
            stride < bytes || pixels.size() < bytes ||
            count - 1U > (pixels.size() - bytes) / stride)
            return Status::error(ErrorCode::invalid_argument, "Invalid benchmark row range.");
        if (image_.pixels.empty()) {
            fillRows(descriptor_.width, first, count, stride, pixels);
        } else {
            for (std::size_t row = 0; row < count; ++row)
                std::memcpy(pixels.data() + row * stride,
                            image_.pixels.data() + (first + row) * image_.row_stride, bytes);
        }
        return {};
    }

  private:
    RasterDescriptor descriptor_;
    ImageView image_;
};

Document oneImage(Image image) {
    Document result;
    result.canvas_width = image.width();
    result.canvas_height = image.height();
    Frame frame;
    frame.image = std::move(image);
    result.frames.push_back(std::move(frame));
    return result;
}

Document apply(const Options& options, const Document& source, const BenchmarkRows& rows,
               const Input& input, const Service& service) {
    const auto& scenario = options.scenario;
    if (scenario == "allocation") {
        auto image = unwrap(MutableImage::allocate(options.width, options.height, kRgba8));
        std::memset(image.pixels().data(), 127, image.pixels().size());
        return oneImage(std::move(image).freeze());
    }
    if (scenario == "copy")
        return oneImage(
            std::move(unwrap(MutableImage::copy(source.frames.front().image.view()))).freeze());
    if (scenario == "resize" || scenario == "resize-stream" || scenario == "resize-extreme") {
        const auto divisor = scenario == "resize" ? 2U : 4U;
        ResizeOptions resize;
        resize.width = scenario == "resize-extreme" ? 1U : std::max(1U, options.width / divisor);
        resize.height = scenario == "resize-extreme" ? 1U : std::max(1U, options.height / divisor);
        resize.maximum_threads = 1;
        resize.linear_rgb = false;
        if (scenario != "resize")
            resize.maximum_worker_cache_bytes = 1;
        auto image = unwrap(MutableImage::allocate(resize.width, resize.height, kRgba8));
        requireResult(resize_raster_into(rows, resize, image.mutable_view()));
        return oneImage(std::move(image).freeze());
    }
    if (scenario == "decode")
        return unwrap(service.decode(input));
    throw std::runtime_error("unknown scenario: " + scenario);
}

std::uint64_t logicalBytes(const Document& document) {
    std::uint64_t bytes = 0;
    for (const auto& frame : document.frames)
        bytes += frame.image.pixels().size();
    return bytes;
}

std::uint64_t checksum(const Document& document) {
    std::uint64_t hash = 1469598103934665603ULL;
    for (const auto& frame : document.frames) {
        const auto view = frame.image.view();
        const auto rowBytes =
            static_cast<std::size_t>(view.width) * unwrap(view.format.bytes_per_pixel());
        for (std::uint32_t y = 0; y < view.height; ++y) {
            const auto* row = view.pixels.data() + static_cast<std::size_t>(y) * view.row_stride;
            for (std::size_t x = 0; x < rowBytes; ++x) {
                hash ^= std::to_integer<std::uint8_t>(row[x]);
                hash *= 1099511628211ULL;
            }
        }
    }
    return hash;
}

void touch(const Document& document) {
    if (document.frames.empty())
        throw std::runtime_error("operation returned no frames");
    for (const auto& frame : document.frames) {
        if (frame.image.empty())
            throw std::runtime_error("operation returned an empty frame");
        sink += frame.image.pixels().size() +
                std::to_integer<std::uint8_t>(frame.image.pixels().front());
    }
}

void report(const char* record, const Options& options, int iteration, std::int64_t elapsed = 0,
            std::uint64_t hash = 0, std::uint64_t bytes = 0) {
    const auto memory = snow::test_support::memorySnapshot();
    std::cout << record << ',' << options.scenario << ',' << options.width << ',' << options.height
              << ',' << iteration << ',' << elapsed << ',' << hash << ',' << bytes << ','
              << memory.residentBytes << ',' << memory.footprintBytes << ','
              << memory.peakResidentBytes << '\n';
}
} // namespace

// Each invocation measures exactly one scenario and size. Run baseline/head in
// alternating fresh processes; allocator caches from another scenario are noise.
int main(int argc, char** argv) {
    try {
        auto options = parseOptions(argc, argv);
        std::cout << "record,scenario,width,height,iteration,elapsed_ns,checksum,logical_bytes,"
                     "rss_bytes,footprint_bytes,peak_rss_bytes\n";
        report("process_baseline", options, -1);
        Service service;
        Input input;
        if (options.scenario == "decode") {
            if (options.input.empty())
                throw std::runtime_error("decode requires --input <file>");
            input = unwrap(file_input(options.input));
            const auto info = unwrap(service.inspect(input));
            options.width = info.canvas_width;
            options.height = info.canvas_height;
        }
        Document source;
        if (options.scenario == "copy" || options.scenario == "resize") {
            auto image = unwrap(MutableImage::allocate(options.width, options.height, kRgba8));
            fillRows(options.width, 0, options.height, image.row_stride(), image.pixels());
            source = oneImage(std::move(image).freeze());
        }
        const BenchmarkRows rows(options.width, options.height,
                                 options.scenario == "resize" ? source.frames.front().image.view()
                                                              : ImageView{});
        report("fixture_baseline", options, -1, 0, 0, logicalBytes(source));
        std::vector<std::int64_t> samples;
        samples.reserve(static_cast<std::size_t>(options.count));
        for (int iteration = -options.warmup; iteration < options.count; ++iteration) {
            const auto started = Clock::now();
            {
                const auto output = apply(options, source, rows, input, service);
                touch(output);
            }
            const auto elapsed =
                std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - started)
                    .count();
            if (iteration >= 0) {
                samples.push_back(elapsed);
                report("sample", options, iteration, elapsed);
            }
        }
        report("after_cycles_released", options, -1);
        {
            const auto output = apply(options, source, rows, input, service);
            report("output_live", options, -1, 0, checksum(output), logicalBytes(output));
        }
        report("output_released", options, -1);
        source = {};
        report("all_released", options, -1);
        std::sort(samples.begin(), samples.end());
        const auto percentile = [&samples](std::size_t percent) {
            return samples[(samples.size() * percent + 99) / 100 - 1];
        };
        std::cerr << options.scenario << ",p50_ns=" << percentile(50)
                  << ",p95_ns=" << percentile(95) << ",sink=" << sink << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
