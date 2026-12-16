#include "../../test-support/virtualmemory.h"
#include "snow/image/service.h"
#include "snow/image/processing.h"
#include "snow/image/resource_estimate.h"
#include "snow/image/raster.h"
#include "heif_fixtures.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <limits>
#include <memory>
#include <span>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using snow::image::Document;
using snow::image::ErrorCode;
using snow::image::Format;
using snow::image::Frame;
using snow::image::Image;
using snow::image::ImageView;
using snow::image::PixelSink;
using snow::image::Result;
using snow::image::Service;
using snow::image::Status;

class FailingByteSink final : public snow::image::ByteSink {
  public:
    Result<void> write(std::span<const std::byte>) override {
        ++writes;
        return Status::error(ErrorCode::io_error, "forced sink failure");
    }
    Result<std::uint64_t> position() const override {
        return std::uint64_t{0};
    }
    Result<void> seek(std::uint64_t) override {
        return {};
    }
    Result<void> flush() override {
        return {};
    }
    bool seekable() const noexcept override {
        return false;
    }

    int writes = 0;
};

class CancellingByteSink final : public snow::image::ByteSink {
  public:
    explicit CancellingByteSink(std::stop_source* cancellation) : cancellation_(cancellation) {}
    Result<void> write(std::span<const std::byte>) override {
        ++writes;
        cancellation_->request_stop();
        return {};
    }
    Result<std::uint64_t> position() const override {
        return std::uint64_t{0};
    }
    Result<void> seek(std::uint64_t) override {
        return {};
    }
    Result<void> flush() override {
        return {};
    }
    bool seekable() const noexcept override {
        return false;
    }

    int writes = 0;

  private:
    std::stop_source* cancellation_ = nullptr;
};

class FlushFailingByteSink final : public snow::image::ByteSink {
  public:
    Result<void> write(std::span<const std::byte> source) override {
        bytes += source.size();
        return {};
    }
    Result<std::uint64_t> position() const override {
        return bytes;
    }
    Result<void> seek(std::uint64_t) override {
        return Status::error(ErrorCode::io_error, "flush sink is not seekable");
    }
    Result<void> flush() override {
        ++flushes;
        return Status::error(ErrorCode::io_error, "forced flush failure");
    }
    bool seekable() const noexcept override {
        return false;
    }

    std::uint64_t bytes = 0;
    int flushes = 0;
};

class BoundedCollectingSink final : public snow::image::ByteSink {
  public:
    Result<void> write(std::span<const std::byte> source) override {
        maximum_write = std::max(maximum_write, source.size());
        ++writes;
        bytes.insert(bytes.end(), source.begin(), source.end());
        return {};
    }
    Result<std::uint64_t> position() const override {
        return bytes.size();
    }
    Result<void> seek(std::uint64_t) override {
        return Status::error(ErrorCode::io_error, "bounded sink is not seekable");
    }
    Result<void> flush() override {
        return {};
    }
    bool seekable() const noexcept override {
        return false;
    }

    std::vector<std::byte> bytes;
    std::size_t maximum_write = 0;
    int writes = 0;
};

[[noreturn]] void fail(std::string_view message) {
    std::cerr << "FAILED: " << message << '\n';
    std::exit(1);
}

void require(bool condition, std::string_view message) {
    if (!condition)
        fail(message);
}

template <typename T> T take(Result<T> result, std::string_view context) {
    if (!result) {
        std::cerr << "FAILED: " << context << ": " << result.error().message << '\n';
        std::exit(1);
    }
    return std::move(result).value();
}

class CountingSink final : public PixelSink {
  public:
    Result<void> begin(const snow::image::DocumentInfo& document) override {
        width = document.canvas_width;
        height = document.canvas_height;
        return {};
    }
    Result<void> begin_frame(std::uint32_t, const snow::image::FrameInfo&) override {
        return {};
    }
    Result<void> write_rows(std::uint32_t, std::uint32_t row_count, std::size_t,
                            std::span<const std::byte> pixels) override {
        rows += row_count;
        bytes += pixels.size();
        return {};
    }
    Result<void> end_frame(std::uint32_t) override {
        return {};
    }
    Result<void> end() override {
        return {};
    }

    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t rows = 0;
    std::size_t bytes = 0;
};

class ScratchLifetimeSink final : public PixelSink {
  public:
    explicit ScratchLifetimeSink(std::span<const std::byte> expected, bool reject = false)
        : expected_(expected), reject_(reject) {}

    Result<void> begin(const snow::image::DocumentInfo&) override {
        return {};
    }
    Result<void> begin_frame(std::uint32_t, const snow::image::FrameInfo&) override {
        return {};
    }
    Result<void> write_rows(std::uint32_t first, std::uint32_t count, std::size_t stride,
                            std::span<const std::byte> pixels) override {
        require(first == 0 && count == 512 && stride == 4096,
                "large codec scratch preserves its full frame layout");
        require(pixels.size() == expected_.size() &&
                    std::equal(pixels.begin(), pixels.end(), expected_.begin()),
                "large codec scratch preserves every decoded sample");
        address = pixels.data() + pixels.size() / 2;
        require(snow::test_support::virtualMemoryMapped(address),
                "codec scratch remains mapped throughout the row callback");
        return reject_ ? Status::error(ErrorCode::cancelled, "reject scratch frame")
                       : Result<void>{};
    }
    Result<void> end_frame(std::uint32_t) override {
        return {};
    }
    Result<void> end() override {
        return {};
    }

    const std::byte* address = nullptr;

  private:
    std::span<const std::byte> expected_;
    bool reject_ = false;
};

class ImageRows final : public snow::image::RasterSource {
  public:
    explicit ImageRows(Image image, std::stop_source* cancel = nullptr)
        : image_(std::move(image)), descriptor_{image_.width(), image_.height(), image_.format()},
          cancel_(cancel) {}
    const snow::image::RasterDescriptor& descriptor() const noexcept override {
        return descriptor_;
    }
    snow::image::RasterAccess access() const noexcept override {
        return snow::image::RasterAccess::random_rows | snow::image::RasterAccess::concurrent_reads;
    }
    Result<void> read_rows(std::uint32_t first, std::uint32_t count, std::size_t stride,
                           std::span<std::byte> destination, std::stop_token stop) const override {
        if (stop.stop_requested())
            return Status::error(ErrorCode::cancelled, "scratch raster read cancelled");
        require(first <= image_.height() && count <= image_.height() - first &&
                    stride == image_.row_stride() &&
                    destination.size() == static_cast<std::size_t>(count) * stride,
                "read tightly packed source rows");
        if (cancel_)
            cancel_->request_stop();
        if (first == 0)
            address = destination.data() + destination.size() / 2;
        std::memcpy(destination.data(), image_.pixels().data() + first * stride,
                    destination.size());
        return {};
    }

    mutable std::atomic<const std::byte*> address{nullptr};

  private:
    Image image_;
    snow::image::RasterDescriptor descriptor_;
    std::stop_source* cancel_;
};

class StorageSink final : public PixelSink {
  public:
    Result<void> begin(const snow::image::DocumentInfo& document) override {
        info = document;
        return {};
    }
    Result<void> begin_frame(std::uint32_t, const snow::image::FrameInfo&) override {
        return {};
    }
    std::span<std::byte> frame_storage(std::uint32_t frame_index, std::size_t requested_stride,
                                       std::size_t byte_size) override {
        if (frame_index != 0)
            return {};
        ++storage_requests;
        stride = requested_stride;
        pixels.resize(byte_size);
        return pixels;
    }
    Result<void> write_rows(std::uint32_t, std::uint32_t row_count, std::size_t,
                            std::span<const std::byte>) override {
        callback_rows += row_count;
        return {};
    }
    Result<void> end_frame(std::uint32_t) override {
        return {};
    }
    Result<void> end() override {
        ended = true;
        return {};
    }

    snow::image::DocumentInfo info;
    std::vector<std::byte> pixels;
    std::size_t stride = 0;
    std::uint32_t callback_rows = 0;
    int storage_requests = 0;
    bool ended = false;
};

class AnimationStreamingSink final : public PixelSink {
  public:
    Result<void> begin(const snow::image::DocumentInfo& document) override {
        info = document;
        return {};
    }
    Result<void> begin_frame(std::uint32_t frame_index,
                             const snow::image::FrameInfo& frame) override {
        if (frame_index != frames_started)
            return Status::error(ErrorCode::invalid_argument, "animation frame order mismatch");
        next_row = 0;
        current_height = frame.height;
        ++frames_started;
        return {};
    }
    Result<void> write_rows(std::uint32_t first_row, std::uint32_t row_count, std::size_t,
                            std::span<const std::byte> pixels) override {
        if (first_row != next_row || row_count > current_height - next_row || pixels.empty())
            return Status::error(ErrorCode::invalid_argument, "animation row publication mismatch");
        next_row += row_count;
        rows += row_count;
        return {};
    }
    Result<void> end_frame(std::uint32_t frame_index) override {
        if (frame_index != frames_ended || next_row != current_height)
            return Status::error(ErrorCode::invalid_argument,
                                 "animation frame completion mismatch");
        ++frames_ended;
        return {};
    }
    Result<void> end() override {
        ended = true;
        return {};
    }

    snow::image::DocumentInfo info;
    std::uint32_t frames_started = 0;
    std::uint32_t frames_ended = 0;
    std::uint32_t rows = 0;
    std::uint32_t next_row = 0;
    std::uint32_t current_height = 0;
    bool ended = false;
};

Document sample_document() {
    snow::image::MutableImage image = take(
        snow::image::MutableImage::allocate(2, 2, snow::image::kRgba8), "allocate sample image");
    constexpr std::array<std::uint8_t, 16> values{255, 0, 0,   255, 0,   255, 0,   128,
                                                  0,   0, 255, 64,  255, 255, 255, 0};
    for (std::size_t index = 0; index < values.size(); ++index) {
        image.pixels()[index] = static_cast<std::byte>(values[index]);
    }
    Document document;
    document.format = Format::bmp;
    document.canvas_width = 2;
    document.canvas_height = 2;
    Frame frame;
    frame.image = std::move(image).freeze();
    document.frames.push_back(std::move(frame));
    return document;
}

snow::image::ExrChannel float_channel(std::string name, std::initializer_list<float> values) {
    snow::image::ExrChannel channel;
    channel.name = std::move(name);
    channel.sample_type = snow::image::SampleType::floating_point;
    channel.bits_per_sample = 32;
    channel.samples.resize(values.size() * sizeof(float));
    std::memcpy(channel.samples.data(), values.begin(), channel.samples.size());
    return channel;
}

float first_float(const snow::image::ExrChannel& channel, std::size_t index = 0) {
    float value = 0.0F;
    std::memcpy(&value, channel.samples.data() + index * sizeof(float), sizeof(value));
    return value;
}

void test_format_mapping() {
    require(snow::image::format_from_extension("photo.JPEG") == Format::jpeg,
            "JPEG extension alias");
    require(snow::image::format_from_extension("cursor.cur") == Format::cur,
            "CUR extension mapping");
    require(snow::image::format_from_extension("folder.jpg/photo.HEiC") == Format::heif &&
                snow::image::format_from_extension("folder.jpg/file") == Format::unknown &&
                snow::image::format_from_extension("folder.jpg\\file") == Format::unknown,
            "only the file extension is used as a format hint");
    require(snow::image::format_from_extension("without-extension") == Format::unknown,
            "unknown extension mapping");
}

void test_bmp_round_trip(Service& service) {
    auto encoded = std::make_shared<std::vector<std::byte>>();
    snow::image::EncodeOptions options;
    options.format = Format::bmp;
    Result<snow::image::EncodeResult> encode =
        service.encode(sample_document(), snow::image::memory_output(encoded), options);
    require(encode.has_value(), "BMP encode succeeds");
    require(encoded->size() > 138, "BMP output has header and pixels");

    const auto input = snow::image::memory_input(encoded, "misleading.png");
    require(take(service.inspect(input), "inspect BMP").format == Format::bmp,
            "content detection wins over extension");
    Document decoded = take(service.decode(input), "decode BMP");
    require(decoded.frames.size() == 1, "BMP has one frame");
    const ImageView pixels = decoded.frames.front().image.view();
    require(pixels.width == 2 && pixels.height == 2, "BMP dimensions survive round trip");
    require(pixels.pixels[0] == std::byte{0xFF} && pixels.pixels[1] == std::byte{0},
            "BMP red pixel survives round trip");
    require(pixels.pixels[7] == std::byte{0x80}, "BMP alpha survives round trip");

    CountingSink sink;
    Result<void> streamed = service.decode_to_sink(input, sink);
    require(streamed.has_value(), "streamed BMP decode succeeds");
    require(sink.width == 2 && sink.height == 2 && sink.rows == 2 && sink.bytes == 16,
            "streamed BMP decode emits complete rows");
}

void test_netpbm(Service& service) {
    constexpr char ppm[] = "P6\n# generated fixture\n2 1\n255\n\xFF\x00\x00\x00\x80\xFF";
    const auto bytes = std::as_bytes(std::span(ppm, sizeof(ppm) - 1U));
    const auto input = snow::image::memory_input(bytes, "sample.data");
    require(take(service.inspect(input), "inspect PPM").format == Format::ppm,
            "PPM detected by content");
    Document decoded = take(service.decode(input), "decode PPM");
    const ImageView pixels = decoded.frames.front().image.view();
    require(pixels.format == snow::image::kRgb8, "PPM native layout is RGB8");
    require(pixels.pixels[0] == std::byte{0xFF} && pixels.pixels[4] == std::byte{0x80} &&
                pixels.pixels[5] == std::byte{0xFF},
            "PPM pixels decoded exactly");

    auto encoded = std::make_shared<std::vector<std::byte>>();
    snow::image::EncodeOptions options;
    options.format = Format::pgm;
    Result<snow::image::EncodeResult> status =
        service.encode(decoded, snow::image::memory_output(encoded), options);
    require(status.has_value(), "PGM encode from RGB succeeds");
    require(encoded->size() > 10 && (*encoded)[0] == std::byte{'P'} &&
                (*encoded)[1] == std::byte{'5'},
            "PGM binary header emitted");
}

void test_limits(Service& service) {
    constexpr std::string_view ppm = "P6\n2 2\n255\nabcdefghijkl";
    snow::image::DecodeOptions options;
    options.limits.maximum_pixels = 3;
    Result<Document> decoded = service.decode(
        snow::image::memory_input(std::as_bytes(std::span(ppm.data(), ppm.size()))), options);
    require(!decoded && decoded.error().code == ErrorCode::limit_exceeded,
            "decode rejects configured pixel limit");
}

class PngCollectingSink final : public PixelSink {
  public:
    enum class Storage { rows, complete, incomplete };

    explicit PngCollectingSink(Storage storage) : storage_(storage) {}

    Result<void> begin(const snow::image::DocumentInfo&) override {
        return {};
    }
    Result<void> begin_frame(std::uint32_t frame_index,
                             const snow::image::FrameInfo& info) override {
        require(frame_index == 0, "PNG starts one frame");
        height_ = info.height;
        stride_ = static_cast<std::size_t>(info.width) *
                  take(info.native_format.bytes_per_pixel(), "measure PNG sink pixels");
        pixels.assign(stride_ * height_, std::byte{0xA5});
        return {};
    }
    std::span<std::byte> frame_storage(std::uint32_t frame_index, std::size_t row_stride,
                                       std::size_t byte_size) override {
        require(frame_index == 0 && row_stride == stride_ && byte_size == pixels.size(),
                "PNG requests the exact packed sink frame layout");
        ++storage_requests;
        if (decode_started)
            *decode_started = true;
        if (storage_ == Storage::rows)
            return {};
        return std::span(pixels).first(byte_size - (storage_ == Storage::incomplete ? 1U : 0U));
    }
    Result<void> write_rows(std::uint32_t first_row, std::uint32_t row_count,
                            std::size_t source_stride, std::span<const std::byte> source) override {
        require(first_row == rows_written && source_stride == stride_ &&
                    row_count <= height_ - first_row && source.size() == stride_ * row_count,
                "PNG fallback emits complete sequential rows");
        if (reject_rows)
            return Status::error(ErrorCode::io_error, "reject PNG rows");
        std::memcpy(pixels.data() + static_cast<std::size_t>(first_row) * stride_, source.data(),
                    source.size());
        rows_written += row_count;
        if (cancellation)
            cancellation->request_stop();
        return {};
    }
    Result<void> end_frame(std::uint32_t frame_index) override {
        require(frame_index == 0 &&
                    (storage_ == Storage::complete ? rows_written == 0 : rows_written == height_),
                "PNG completes storage-backed or sequentially written frames");
        ++completed_frames;
        return {};
    }
    Result<void> end() override {
        ended = true;
        return {};
    }

    std::vector<std::byte> pixels;
    std::uint32_t rows_written = 0;
    int storage_requests = 0;
    int completed_frames = 0;
    bool ended = false;
    bool reject_rows = false;
    bool* decode_started = nullptr;
    std::stop_source* cancellation = nullptr;

  private:
    Storage storage_;
    std::size_t stride_ = 0;
    std::uint32_t height_ = 0;
};

class PngCancellingSource final : public snow::image::ByteSource {
  public:
    PngCancellingSource(std::shared_ptr<const snow::image::ByteSource> source,
                        std::stop_source* cancellation, const bool* decode_started)
        : source_(std::move(source)), cancellation_(cancellation), decode_started_(decode_started) {
    }

    Result<std::uint64_t> size() const override {
        return source_->size();
    }
    Result<std::size_t> read_at(std::uint64_t offset,
                                std::span<std::byte> destination) const override {
        auto read = source_->read_at(offset, destination);
        if (read && *decode_started_) {
            ++pixel_reads;
            cancellation_->request_stop();
        }
        return read;
    }

    mutable int pixel_reads = 0;

  private:
    std::shared_ptr<const snow::image::ByteSource> source_;
    std::stop_source* cancellation_;
    const bool* decode_started_;
};

class PngFaultSource final : public snow::image::ByteSource {
  public:
    enum class Failure : std::uint8_t { empty, partial, io };
    PngFaultSource(std::shared_ptr<const snow::image::ByteSource> source, std::uint64_t offset,
                   Failure failure)
        : source_(std::move(source)), offset_(offset), failure_(failure) {}
    Result<std::uint64_t> size() const override {
        return source_->size();
    }
    Result<std::size_t> read_at(std::uint64_t offset,
                                std::span<std::byte> destination) const override {
        if (offset < offset_)
            return source_->read_at(offset, destination);
        ++failures;
        if (failure_ == Failure::io)
            return Status::error(ErrorCode::io_error,
                                 "forced PNG source failure with a heap-owned diagnostic string");
        if (failure_ == Failure::partial && failures == 1)
            return source_->read_at(offset, destination.first(1));
        return std::size_t{0};
    }
    mutable int failures = 0;

  private:
    std::shared_ptr<const snow::image::ByteSource> source_;
    std::uint64_t offset_;
    Failure failure_;
};

class PngRowsSource final : public snow::image::RasterSource {
  public:
    PngRowsSource(const Document& document, bool reject)
        : source_(document.frames.front().image), descriptor_(source_.descriptor()),
          reject_(reject) {
        descriptor_.metadata = document.metadata;
        descriptor_.color = document.color;
    }
    const snow::image::RasterDescriptor& descriptor() const noexcept override {
        return descriptor_;
    }
    snow::image::RasterAccess access() const noexcept override {
        return snow::image::RasterAccess::random_rows;
    }
    Result<void> read_rows(std::uint32_t first, std::uint32_t count, std::size_t stride,
                           std::span<std::byte> destination, std::stop_token stop) const override {
        if (reject_)
            return Status::error(ErrorCode::io_error,
                                 "forced PNG row-source failure with an owned diagnostic string");
        return source_.read_rows(first, count, stride, destination, stop);
    }

  private:
    ImageRows source_;
    snow::image::RasterDescriptor descriptor_;
    bool reject_;
};

void test_png_error_recovery(Service& service) {
    if (!service.encoder_info(Format::png))
        return;
    snow::image::EncodeOptions encode;
    encode.format = Format::png;
    auto document = sample_document();
    auto encoded = std::make_shared<std::vector<std::byte>>();
    require(service.encode(document, snow::image::memory_output(encoded), encode).has_value(),
            "encode PNG error-boundary fixture");
    const auto input = snow::image::memory_input(encoded);
    std::size_t image_data = 0;
    for (std::size_t position = 8; position + 12 <= encoded->size();) {
        std::uint32_t length = 0;
        for (std::size_t byte = 0; byte < 4; ++byte)
            length = (length << 8U) | std::to_integer<std::uint32_t>((*encoded)[position + byte]);
        if (std::memcmp(encoded->data() + position + 4, "IDAT", 4) == 0) {
            image_data = position + 8;
            break;
        }
        position += static_cast<std::size_t>(length) + 12;
    }
    require(image_data != 0, "PNG fixture has an image-data chunk");
    for (const auto mode : {PngFaultSource::Failure::empty, PngFaultSource::Failure::partial,
                            PngFaultSource::Failure::io}) {
        const auto expected =
            mode == PngFaultSource::Failure::io ? ErrorCode::io_error : ErrorCode::truncated_data;
        for (const std::size_t offset : {std::size_t{8}, image_data, encoded->size() - 12}) {
            const auto faultInput = [&] {
                return snow::image::Input{
                    std::make_shared<PngFaultSource>(input.source, offset, mode), "fault.png"};
            };
            for (int attempt = 0; attempt < 2; ++attempt) {
                if (offset == 8) {
                    const auto inspected = service.inspect(faultInput());
                    require(!inspected && inspected.error().code == expected,
                            "PNG header recovery preserves source errors and Result lifetimes");
                }
                const auto decoded = service.decode(faultInput());
                require(!decoded && decoded.error().code == expected,
                        "PNG header, pixel and final-chunk failures safely reject owned decode");
                for (const auto storage :
                     {PngCollectingSink::Storage::rows, PngCollectingSink::Storage::complete}) {
                    PngCollectingSink sink(storage);
                    const auto status = service.decode_to_sink(faultInput(), sink);
                    require(!status && status.error().code == expected && !sink.ended &&
                                sink.completed_frames == 0,
                            "PNG error recovery never completes partially decoded sink frames");
                }
            }
        }
    }
    auto bad_pixels = *encoded;
    bad_pixels[image_data] ^= std::byte{0xFF};
    require(!service.decode(snow::image::memory_input(bad_pixels)),
            "libpng internal inflate and CRC errors return safely");

    auto output_bytes = std::make_shared<std::vector<std::byte>>();
    for (const bool interlaced : {false, true}) {
        encode.interlaced = interlaced;
        PngRowsSource rejected(document, true);
        const auto source_failed =
            service.encode(rejected, snow::image::memory_output(output_bytes), encode);
        require(!source_failed && source_failed.error().code == ErrorCode::io_error,
                "PNG streamed row-source errors preserve owned diagnostics");
        PngRowsSource rows(document, false);
        auto failing = std::make_shared<FailingByteSink>();
        const auto sink_failed = service.encode(rows, failing, encode);
        require(!sink_failed && sink_failed.error().code == ErrorCode::io_error &&
                    failing->writes == 1,
                "PNG streamed write recovery destroys callback Results before jumping");
        document.color.icc_profile = {std::byte{1}, std::byte{2}, std::byte{3}};
        const auto bad_metadata =
            service.encode(document, snow::image::memory_output(output_bytes), encode);
        require(!bad_metadata && bad_metadata.error().code == ErrorCode::encode_failed,
                "PNG metadata setters recover without crossing C++ document lifetimes");
        PngRowsSource invalid_metadata(document, false);
        const auto bad_stream_metadata =
            service.encode(invalid_metadata, snow::image::memory_output(output_bytes), encode);
        require(!bad_stream_metadata &&
                    bad_stream_metadata.error().code == ErrorCode::encode_failed,
                "PNG streamed metadata setters recover without crossing C++ document lifetimes");
        document.color.icc_profile.clear();
    }
    require(service.decode(input).has_value(),
            "valid PNG decoding survives repeated failed sessions");
}

void test_png_sink_storage(Service& service) {
    if (!service.encoder_info(Format::png))
        return;
    for (const auto format : {snow::image::kRgba8, snow::image::kRgba16}) {
        auto pixels = take(snow::image::MutableImage::allocate(19, 13, format),
                           "allocate all-pass Adam7 PNG fixture");
        for (std::size_t index = 0; index < pixels.pixels().size(); ++index)
            pixels.pixels()[index] = static_cast<std::byte>((index * 73U + index / 31U) & 0xFFU);
        Document document;
        document.canvas_width = pixels.width();
        document.canvas_height = pixels.height();
        Frame frame;
        frame.image = std::move(pixels).freeze();
        document.frames.push_back(std::move(frame));
        const auto expected = document.frames.front().image.pixels();
        for (const bool interlaced : {false, true}) {
            snow::image::EncodeOptions encode;
            encode.format = Format::png;
            encode.interlaced = interlaced;
            auto encoded = std::make_shared<std::vector<std::byte>>();
            require(
                service.encode(document, snow::image::memory_output(encoded), encode).has_value(),
                "encode PNG storage fixture");
            const auto input = snow::image::memory_input(encoded);
            snow::image::DecodeOptions decode;
            decode.output_format = format;
            for (const auto mode :
                 {PngCollectingSink::Storage::complete, PngCollectingSink::Storage::rows,
                  PngCollectingSink::Storage::incomplete}) {
                PngCollectingSink sink(mode);
                const auto status = service.decode_to_sink(input, sink, decode);
                require(status.has_value() && sink.storage_requests == 1 && sink.ended &&
                            sink.completed_frames == 1 && sink.pixels.size() == expected.size() &&
                            std::equal(sink.pixels.begin(), sink.pixels.end(), expected.begin()),
                        "PNG direct storage and fallback preserve every 8-bit and 16-bit sample");
                require(mode != PngCollectingSink::Storage::complete || sink.rows_written == 0,
                        "PNG direct storage requires no raster-copy callbacks");
            }
            decode.limits.maximum_owned_output_bytes = 1;
            decode.limits.maximum_working_bytes = 1;
            PngCollectingSink bounded_direct(PngCollectingSink::Storage::complete);
            require(service.decode_to_sink(input, bounded_direct, decode).has_value() &&
                        bounded_direct.ended,
                    "PNG sink-owned storage avoids owned-output and full-raster scratch limits");
            if (interlaced) {
                PngCollectingSink bounded_rows(PngCollectingSink::Storage::rows);
                const auto status = service.decode_to_sink(input, bounded_rows, decode);
                require(!status && status.error().code == ErrorCode::limit_exceeded &&
                            !bounded_rows.ended && bounded_rows.completed_frames == 0,
                        "Adam7 row fallback retains its full-raster working-memory limit");
            }
            decode.limits.maximum_working_bytes = expected.size();
            PngCollectingSink failing_rows(PngCollectingSink::Storage::rows);
            failing_rows.reject_rows = true;
            const auto failed = service.decode_to_sink(input, failing_rows, decode);
            require(!failed && failed.error().code == ErrorCode::io_error && !failing_rows.ended,
                    "PNG fallback preserves sink errors without completing the frame");

            std::stop_source row_cancellation;
            PngCollectingSink cancelling_rows(PngCollectingSink::Storage::rows);
            cancelling_rows.cancellation = &row_cancellation;
            const auto cancelled_rows = service.decode_to_sink(input, cancelling_rows, decode,
                                                               row_cancellation.get_token());
            require(!cancelled_rows && cancelled_rows.error().code == ErrorCode::cancelled &&
                        !cancelling_rows.ended && cancelling_rows.completed_frames == 0,
                    "PNG cancellation from a row callback cannot complete the frame");

            bool decode_started = false;
            std::stop_source cancellation;
            auto source =
                std::make_shared<PngCancellingSource>(input.source, &cancellation, &decode_started);
            PngCollectingSink cancelling_direct(PngCollectingSink::Storage::complete);
            cancelling_direct.decode_started = &decode_started;
            const auto cancelled = service.decode_to_sink({source, {}}, cancelling_direct, decode,
                                                          cancellation.get_token());
            require(!cancelled && cancelled.error().code == ErrorCode::cancelled &&
                        source->pixel_reads > 0 && !cancelling_direct.ended &&
                        cancelling_direct.completed_frames == 0 &&
                        cancelling_direct.rows_written == 0,
                    "PNG direct-storage cancellation during pixel reads prevents frame completion");

            auto truncated = *encoded;
            truncated.resize(truncated.size() - 12U);
            PngCollectingSink incomplete(PngCollectingSink::Storage::complete);
            const auto missing_end =
                service.decode_to_sink(snow::image::memory_input(truncated), incomplete, decode);
            require(!missing_end && !incomplete.ended && incomplete.completed_frames == 0,
                    "PNG direct storage does not complete a stream missing its IEND chunk");
        }
    }
    auto large_pixels = take(snow::image::MutableImage::allocate(1025, 513, snow::image::kRgba8),
                             "allocate managed PNG frame fixture");
    std::fill(large_pixels.pixels().begin(), large_pixels.pixels().end(), std::byte{0x7B});
    Document large_document;
    large_document.canvas_width = large_pixels.width();
    large_document.canvas_height = large_pixels.height();
    Frame large_frame;
    large_frame.image = std::move(large_pixels).freeze();
    large_document.frames.push_back(std::move(large_frame));
    snow::image::EncodeOptions large_encode;
    large_encode.format = Format::png;
    large_encode.interlaced = true;
    auto large_encoded = std::make_shared<std::vector<std::byte>>();
    require(service.encode(large_document, snow::image::memory_output(large_encoded), large_encode)
                .has_value(),
            "encode managed Adam7 PNG frame");
    const std::byte* midpoint = nullptr;
    {
        snow::image::DecodeOptions direct_owned;
        direct_owned.limits.maximum_working_bytes = 1;
        auto decoded = take(service.decode(snow::image::memory_input(large_encoded), direct_owned),
                            "decode Adam7 PNG directly into its owned frame");
        const auto actual = decoded.frames.front().image.pixels();
        const auto expected = large_document.frames.front().image.pixels();
        require(actual.size() == expected.size() &&
                    std::equal(actual.begin(), actual.end(), expected.begin()),
                "owned Adam7 storage preserves every large-frame pixel without scratch");
        midpoint = actual.data() + actual.size() / 2;
        require(snow::test_support::virtualMemoryMapped(midpoint),
                "owned PNG pixels remain mapped while the decoded frame lives");
    }
    require(!snow::test_support::virtualMemoryMapped(midpoint),
            "releasing the last owned PNG frame unmaps its large pixels");
}

void test_png_round_trip(Service& service) {
    test_png_error_recovery(service);
    test_png_sink_storage(service);
    if (!service.encoder_info(Format::png))
        return;
    require(snow::image::compression_backend_version(Format::png).find("zlib-ng") !=
                std::string_view::npos,
            "PNG uses the zlib-ng compatibility backend");
    auto encoded = std::make_shared<std::vector<std::byte>>();
    snow::image::EncodeOptions options;
    options.format = Format::png;
    Result<snow::image::EncodeResult> status =
        service.encode(sample_document(), snow::image::memory_output(encoded), options);
    require(status.has_value(), "PNG encode succeeds");
    require(status.value().bytes_written == encoded->size() &&
                status.value().round_trip == snow::image::PixelRoundTrip::exact,
            "PNG encode reports its exact byte count and sample round trip");
    require(take(service.inspect(snow::image::memory_input(encoded)), "inspect PNG").format ==
                Format::png,
            "PNG detected by signature");
    Document decoded = take(service.decode(snow::image::memory_input(encoded)), "decode PNG");
    require(decoded.frames.front().image.pixels()[7] == std::byte{0x80},
            "PNG alpha survives lossless round trip");
    require(decoded.frames.front().image.pixels()[10] == std::byte{0xFF},
            "PNG color survives lossless round trip");
    CountingSink sink;
    snow::image::DecodeOptions streamed_options;
    streamed_options.limits.maximum_owned_output_bytes = 1;
    Result<void> streamed =
        service.decode_to_sink(snow::image::memory_input(encoded), sink, streamed_options);
    require(streamed.has_value() && sink.rows == 2 && sink.bytes == 16,
            "PNG row streaming bypasses the owning output limit");

    const snow::image::EncoderInfo* info = service.encoder_info(Format::png);
    require(info &&
                snow::image::has_feature(info->features, snow::image::EncoderFeature::pixel_exact),
            "PNG advertises exact preservation of accepted input samples");
    auto failing = std::make_shared<FailingByteSink>();
    status = service.encode(sample_document(), failing, options);
    require(!status && status.error().code == ErrorCode::io_error && failing->writes == 1,
            "libpng propagates direct ByteSink failures");
    std::stop_source cancellation;
    auto cancelling = std::make_shared<CancellingByteSink>(&cancellation);
    status = service.encode(sample_document(), cancelling, options, cancellation.get_token());
    require(!status && status.error().code == ErrorCode::cancelled && cancelling->writes == 1,
            "libpng observes cancellation during streamed row encoding");

    snow::image::MutableImage sixteen =
        take(snow::image::MutableImage::allocate(2, 1, snow::image::kRgba16),
             "allocate 16-bit PNG fixture");
    const std::array<std::uint16_t, 8> sixteen_values{0x0000U, 0x1234U, 0x8000U, 0xFFFFU,
                                                      0xFFFFU, 0xABCDU, 0x0001U, 0x4567U};
    std::memcpy(sixteen.pixels().data(), sixteen_values.data(), sizeof(sixteen_values));
    Document sixteen_document;
    sixteen_document.format = Format::png;
    sixteen_document.canvas_width = 2;
    sixteen_document.canvas_height = 1;
    sixteen_document.metadata.horizontal_dpi = 300.0;
    sixteen_document.metadata.vertical_dpi = 144.0;
    sixteen_document.metadata.comment = "snow PNG metadata";
    sixteen_document.metadata.xmp = {std::byte{'<'}, std::byte{'x'}, std::byte{'/'},
                                     std::byte{'>'}};
    sixteen_document.color.primaries = snow::image::ColorPrimaries::srgb;
    sixteen_document.color.transfer = snow::image::TransferFunction::srgb;
    Frame sixteen_frame;
    sixteen_frame.image = std::move(sixteen).freeze();
    sixteen_document.frames.push_back(std::move(sixteen_frame));
    auto sixteen_encoded = std::make_shared<std::vector<std::byte>>();
    options.interlaced = false;
    options.preserve_metadata = true;
    status = service.encode(sixteen_document, snow::image::memory_output(sixteen_encoded), options);
    require(status.has_value(), "16-bit metadata PNG encodes");
    const auto sixteen_info = take(service.inspect(snow::image::memory_input(sixteen_encoded)),
                                   "inspect 16-bit metadata PNG");
    const bool metadata_ok = sixteen_info.frames.front().native_format == snow::image::kRgba16 &&
                             sixteen_info.metadata.horizontal_dpi &&
                             std::abs(*sixteen_info.metadata.horizontal_dpi - 300.0) < 0.02 &&
                             sixteen_info.metadata.vertical_dpi &&
                             std::abs(*sixteen_info.metadata.vertical_dpi - 144.0) < 0.02 &&
                             sixteen_info.metadata.comment == "snow PNG metadata" &&
                             sixteen_info.metadata.xmp == sixteen_document.metadata.xmp &&
                             sixteen_info.color.primaries == snow::image::ColorPrimaries::srgb;
    if (!metadata_ok) {
        std::cerr << "PNG metadata mismatch: format="
                  << static_cast<int>(sixteen_info.frames.front().native_format.bits_per_channel)
                  << " dpi=" << sixteen_info.metadata.horizontal_dpi.value_or(0.0) << ','
                  << sixteen_info.metadata.vertical_dpi.value_or(0.0) << " comment='"
                  << sixteen_info.metadata.comment << "' xmp=" << sixteen_info.metadata.xmp.size()
                  << " primaries=" << static_cast<int>(sixteen_info.color.primaries) << '\n';
    }
    require(metadata_ok, "PNG inspection preserves native depth and contract metadata");
    PngCollectingSink sixteen_sink(PngCollectingSink::Storage::rows);
    require(service.decode_to_sink(snow::image::memory_input(sixteen_encoded), sixteen_sink)
                    .has_value() &&
                sixteen_sink.pixels.size() == sizeof(sixteen_values) &&
                std::memcmp(sixteen_sink.pixels.data(), sixteen_values.data(),
                            sizeof(sixteen_values)) == 0,
            "PNG row decode preserves every 16-bit sample");

    const std::array<snow::image::PixelFormat, 2> opaqueAlphaFormats{
        snow::image::PixelFormat{snow::image::SampleType::unsigned_integer,
                                 snow::image::ChannelLayout::gray_alpha,
                                 snow::image::AlphaMode::straight, 8, true},
        snow::image::kBgra8};
    for (const snow::image::PixelFormat& format : opaqueAlphaFormats) {
        const std::uint32_t fixtureWidth =
            format.channels == snow::image::ChannelLayout::bgra ? 300U : 7U;
        const std::uint32_t fixtureHeight =
            format.channels == snow::image::ChannelLayout::bgra ? 2U : 5U;
        snow::image::MutableImage pixels =
            take(snow::image::MutableImage::allocate(fixtureWidth, fixtureHeight, format),
                 "allocate opaque PNG write-transform fixture");
        for (std::uint32_t y = 0; y < pixels.height(); ++y) {
            for (std::uint32_t x = 0; x < pixels.width(); ++x) {
                std::byte* pixel = pixels.pixels().data() +
                                   static_cast<std::size_t>(y) * pixels.row_stride() +
                                   static_cast<std::size_t>(x) * format.channel_count();
                if (format.channels == snow::image::ChannelLayout::gray_alpha) {
                    pixel[0] = static_cast<std::byte>((x * 23U + y * 11U) & 0xFFU);
                    pixel[1] = std::byte{0xFF};
                } else {
                    pixel[0] = static_cast<std::byte>((x + y * 101U + 3U) & 0xFFU);
                    pixel[1] = static_cast<std::byte>(((x >> 8U) + 9U) & 0xFFU);
                    pixel[2] = static_cast<std::byte>((x + 17U) & 0xFFU);
                    pixel[3] = std::byte{0xFF};
                }
            }
        }
        Document fixture;
        fixture.canvas_width = pixels.width();
        fixture.canvas_height = pixels.height();
        Frame frame;
        frame.image = std::move(pixels).freeze();
        fixture.frames.push_back(std::move(frame));
        auto transformed = std::make_shared<std::vector<std::byte>>();
        options.interlaced = true;
        options.verified_alpha_content = snow::image::AlphaContent::opaque;
        status = service.encode(fixture, snow::image::memory_output(transformed), options);
        require(status.has_value(),
                "opaque alpha PNG encodes through libpng's write-side filler transform");
        const auto inspected = take(service.inspect(snow::image::memory_input(transformed)),
                                    "inspect opaque interlaced PNG");
        require(!inspected.frames.empty() && !inspected.frames.front().has_alpha,
                "opaque gray-alpha and BGRA PNG omit alpha without row repacking");
        Document roundTrip = take(service.decode(snow::image::memory_input(transformed)),
                                  "decode opaque interlaced PNG");
        require(roundTrip.frames.front().image.width() == fixtureWidth &&
                    roundTrip.frames.front().image.height() == fixtureHeight,
                "opaque filler-transformed Adam7 PNG round-trips its dimensions");
        const Image& decodedImage = roundTrip.frames.front().image;
        if (format.channels == snow::image::ChannelLayout::gray_alpha) {
            require(decodedImage.format() == snow::image::kRgba8 &&
                        decodedImage.pixels()[4] == std::byte{23} &&
                        decodedImage.pixels()[5] == std::byte{23} &&
                        decodedImage.pixels()[6] == std::byte{23} &&
                        decodedImage.pixels()[7] == std::byte{0xFF},
                    "gray-alpha filler removal preserves gray samples");
        } else {
            require(decodedImage.format() == snow::image::kRgba8 &&
                        decodedImage.pixels()[4] == std::byte{18} &&
                        decodedImage.pixels()[5] == std::byte{9} &&
                        decodedImage.pixels()[6] == std::byte{4} &&
                        decodedImage.pixels()[7] == std::byte{0xFF},
                    "BGRA filler removal and BGR transform preserve RGB samples");
        }
        options.verified_alpha_content.reset();
    }
}

void test_svg_vector_round_trip(Service& service) {
    if (!service.encoder_info(Format::svg))
        return;
    constexpr std::string_view svg =
        R"(<svg xmlns="http://www.w3.org/2000/svg" width="4" height="3"><rect width="4" height="3" fill="#ff0000"/></svg>)";
    const auto input =
        snow::image::memory_input(std::as_bytes(std::span(svg.data(), svg.size())), "vector.svg");
    require(take(service.inspect(input), "inspect SVG").format == Format::svg,
            "SVG detected from markup");
    Document decoded = take(service.decode(input), "decode SVG");
    require(decoded.canvas_width == 4 && decoded.canvas_height == 3,
            "SVG intrinsic dimensions are preserved");
    require(decoded.vector.has_value() && !decoded.vector->gzip_compressed &&
                decoded.vector->source.size() == svg.size(),
            "SVG source is preserved for vector encoding");
    const ImageView pixels = decoded.frames.front().image.view();
    require(pixels.pixels[0] == std::byte{0xFF} && pixels.pixels[1] == std::byte{0} &&
                pixels.pixels[2] == std::byte{0} && pixels.pixels[3] == std::byte{0xFF},
            "SVG rasterization produces the expected opaque red pixel");

    auto svgz = std::make_shared<std::vector<std::byte>>();
    snow::image::EncodeOptions options;
    options.format = Format::svgz;
    Result<snow::image::EncodeResult> status =
        service.encode(decoded, snow::image::memory_output(svgz), options);
    require(status.has_value(), "SVGZ encode from preserved vector succeeds");
    const auto svgz_input = snow::image::memory_input(svgz, "misleading.svg");
    require(take(service.inspect(svgz_input), "inspect SVGZ").format == Format::svgz,
            "SVGZ gzip signature wins over extension");
    Document decoded_svgz = take(service.decode(svgz_input), "decode SVGZ");
    require(decoded_svgz.vector.has_value() && decoded_svgz.vector->gzip_compressed,
            "SVGZ compressed source is preserved");

    auto transcoded = std::make_shared<std::vector<std::byte>>();
    options.format = Format::svg;
    status = service.encode(decoded_svgz, snow::image::memory_output(transcoded), options);
    require(status.has_value() && transcoded->size() == svg.size(),
            "SVGZ transcodes back to plain SVG");
    require(std::equal(transcoded->begin(), transcoded->end(),
                       reinterpret_cast<const std::byte*>(svg.data())),
            "SVGZ transcode preserves the original XML bytes");

    options.format = Format::svg;
    status = service.encode(sample_document(), snow::image::memory_output(transcoded), options);
    require(!status && status.error().code == ErrorCode::unsupported_feature,
            "SVG raster-to-vector encoding is rejected");
}

void test_heif_family(Service& service) {
    if (!service.encoder_info(Format::avif))
        return;
    Document still = sample_document();
    still.format = Format::avif;
    still.metadata.xmp.assign({std::byte{'<'}, std::byte{'x'}, std::byte{'/'}, std::byte{'>'}});
    still.color.primaries = snow::image::ColorPrimaries::display_p3;
    still.color.transfer = snow::image::TransferFunction::srgb;
    auto encoded = std::make_shared<std::vector<std::byte>>();
    snow::image::EncodeOptions options;
    options.format = Format::avif;
    options.lossless = true;
    options.quality = 100;
    Result<snow::image::EncodeResult> status =
        service.encode(still, snow::image::memory_output(encoded), options);
    require(status.has_value(), "AVIF lossless encode succeeds");
    const auto input = snow::image::memory_input(encoded, "misleading.heic");
    require(take(service.inspect(input), "inspect AVIF").format == Format::avif,
            "AVIF brand wins over HEIC extension");
    Document decoded = take(service.decode(input), "decode AVIF");
    require(decoded.frames.size() == 1 && decoded.canvas_width == 2 && decoded.canvas_height == 2,
            "AVIF still dimensions survive round trip");
    require(decoded.metadata.xmp == still.metadata.xmp, "AVIF XMP metadata is preserved");
    require(decoded.color.primaries == snow::image::ColorPrimaries::display_p3,
            "AVIF NCLX color primaries are preserved");
    require(decoded.frames.front().image.pixels()[7] == std::byte{0x80},
            "AVIF alpha survives lossless round trip");
    require(std::equal(decoded.frames.front().image.pixels().begin(),
                       decoded.frames.front().image.pixels().end(),
                       still.frames.front().image.pixels().begin()),
            "AVIF lossless encoding preserves RGB values without chroma or matrix rounding");
    StorageSink avif_sink;
    require(service.decode_to_sink(input, avif_sink).has_value() && avif_sink.ended &&
                avif_sink.storage_requests == 1 && avif_sink.callback_rows == 0 &&
                avif_sink.pixels.size() == 16,
            "AVIF stills copy directly from the codec plane into sink storage");

    auto native_bytes =
        std::make_shared<std::vector<std::byte>>(snow::image::test::kNativeSdrAvif.size());
    std::memcpy(native_bytes->data(), snow::image::test::kNativeSdrAvif.data(),
                native_bytes->size());
    StorageSink native_sink;
    require(
        service.decode_to_sink(snow::image::memory_input(native_bytes), native_sink).has_value() &&
            native_sink.ended && native_sink.pixels.size() == 16,
        "AVIF with native YCbCr and alpha decodes to packed RGBA8");

    Document collection = sample_document();
    collection.format = Format::avif;
    snow::image::MutableImage second =
        take(snow::image::MutableImage::allocate(1, 1, snow::image::kRgba8),
             "allocate AVIF collection image");
    second.pixels()[0] = std::byte{0};
    second.pixels()[1] = std::byte{0};
    second.pixels()[2] = std::byte{0xFF};
    second.pixels()[3] = std::byte{0xFF};
    Frame collection_frame;
    collection_frame.image = std::move(second).freeze();
    collection.frames.push_back(std::move(collection_frame));
    auto collection_bytes = std::make_shared<std::vector<std::byte>>();
    status = service.encode(collection, snow::image::memory_output(collection_bytes), options);
    require(status.has_value(), "AVIF image collection encode succeeds");
    const snow::image::DocumentInfo collection_info = take(
        service.inspect(snow::image::memory_input(collection_bytes)), "inspect AVIF collection");
    require(collection_info.frames.size() == 2,
            "AVIF collection inspection exposes every top-level image");
    Document decoded_collection =
        take(service.decode(snow::image::memory_input(collection_bytes)), "decode AVIF collection");
    require(decoded_collection.frames.size() == 2 &&
                decoded_collection.frames[1].image.width() == 1,
            "AVIF collection decode preserves distinct image sizes");
    AnimationStreamingSink collection_sink;
    require(service.decode_to_sink(snow::image::memory_input(collection_bytes), collection_sink)
                    .has_value() &&
                collection_sink.ended && collection_sink.frames_started == 2 &&
                collection_sink.frames_ended == 2 && collection_sink.rows == 3 &&
                collection_sink.info.frames.size() == 2 &&
                collection_sink.info.frames[0].width == 2 &&
                collection_sink.info.frames[1].width == 1,
            "AVIF collections publish one bounded image at a time");

    Document animation = sample_document();
    animation.format = Format::avif;
    animation.loop_count = 0;
    animation.frames[0].duration = std::chrono::milliseconds(40);
    Frame animation_frame;
    snow::image::MutableImage animation_pixels =
        take(snow::image::MutableImage::allocate(2, 2, snow::image::kRgba8),
             "allocate AVIF animation frame");
    std::fill(animation_pixels.pixels().begin(), animation_pixels.pixels().end(), std::byte{0xFF});
    animation_frame.image = std::move(animation_pixels).freeze();
    animation_frame.duration = std::chrono::milliseconds(70);
    animation.frames.push_back(std::move(animation_frame));
    auto animation_bytes = std::make_shared<std::vector<std::byte>>();
    status = service.encode(animation, snow::image::memory_output(animation_bytes), options);
    require(status.has_value(), "AVIF sequence encode succeeds");
    AnimationStreamingSink animation_sink;
    require(service.decode_to_sink(snow::image::memory_input(animation_bytes), animation_sink)
                    .has_value() &&
                animation_sink.ended && animation_sink.frames_started == 2 &&
                animation_sink.frames_ended == 2 && animation_sink.rows == 4 &&
                animation_sink.info.loop_count == 0 && animation_sink.info.frames.size() == 2 &&
                animation_sink.info.frames[0].duration == std::chrono::milliseconds(40) &&
                animation_sink.info.frames[1].duration == std::chrono::milliseconds(70),
            "AVIF sequences decode once and publish one bounded frame at a time");
    Document bounded_animation;
    bounded_animation.format = Format::avif;
    bounded_animation.canvas_width = 64;
    bounded_animation.canvas_height = 64;
    for (int index = 0; index < 2; ++index) {
        snow::image::MutableImage bounded_pixels =
            take(snow::image::MutableImage::allocate(64, 64, snow::image::kRgba8),
                 "allocate bounded AVIF sequence frame");
        std::fill(bounded_pixels.pixels().begin(), bounded_pixels.pixels().end(),
                  static_cast<std::byte>(index == 0 ? 0x44 : 0xBB));
        Frame bounded_frame;
        bounded_frame.image = std::move(bounded_pixels).freeze();
        bounded_frame.duration = std::chrono::milliseconds(50);
        bounded_animation.frames.push_back(std::move(bounded_frame));
    }
    auto bounded_animation_bytes = std::make_shared<std::vector<std::byte>>();
    require(
        service
            .encode(bounded_animation, snow::image::memory_output(bounded_animation_bytes), options)
            .has_value(),
        "bounded AVIF sequence fixture encodes");
    snow::image::DecodeOptions animation_limited;
    animation_limited.limits.maximum_working_bytes = 64U * 64U * 4U - 1U;
    AnimationStreamingSink animation_limited_sink;
    const Result<void> animation_limited_status =
        service.decode_to_sink(snow::image::memory_input(bounded_animation_bytes),
                               animation_limited_sink, animation_limited);
    require(!animation_limited_status &&
                animation_limited_status.error().code == ErrorCode::limit_exceeded &&
                !animation_limited_sink.ended,
            "AVIF sequence streaming enforces its one-frame working-memory limit");
    Document decoded_animation =
        take(service.decode(snow::image::memory_input(animation_bytes)), "decode AVIF sequence");
    require(decoded_animation.frames.size() == 2, "AVIF sequence preserves frame count");
    require(decoded_animation.frames[0].duration == std::chrono::milliseconds(40) &&
                decoded_animation.frames[1].duration == std::chrono::milliseconds(70),
            "AVIF sequence preserves frame durations");

    if (service.encoder_info(Format::heif)) {
        options.format = Format::heif;
        auto heic = std::make_shared<std::vector<std::byte>>();
        status = service.encode(sample_document(), snow::image::memory_output(heic), options);
        require(status.has_value(), "HEIC encode succeeds when the HEVC backend is available");
        require(take(service.inspect(snow::image::memory_input(heic)), "inspect HEIC").format ==
                    Format::heif,
                "HEIC is detected as the HEIF family");
        Document decoded_heic =
            take(service.decode(snow::image::memory_input(heic)), "decode HEIC");
        require(decoded_heic.canvas_width == 2 && decoded_heic.canvas_height == 2,
                "HEIC dimensions survive round trip");
        StorageSink heic_sink;
        require(service.decode_to_sink(snow::image::memory_input(heic), heic_sink).has_value() &&
                    heic_sink.ended && heic_sink.storage_requests == 1 &&
                    heic_sink.callback_rows == 0,
                "HEIC stills copy directly from the codec plane into sink storage");
    }
}

void test_jpeg_xl(Service& service) {
    if (!service.encoder_info(Format::jxl))
        return;
    Document still = sample_document();
    still.format = Format::jxl;
    still.metadata.xmp.assign({std::byte{'<'}, std::byte{'j'}, std::byte{'x'}, std::byte{'l'},
                               std::byte{'/'}, std::byte{'>'}});
    auto encoded = std::make_shared<std::vector<std::byte>>();
    snow::image::EncodeOptions options;
    options.format = Format::jxl;
    options.lossless = true;
    options.progressive = true;
    Result<snow::image::EncodeResult> status =
        service.encode(still, snow::image::memory_output(encoded), options);
    require(status.has_value(), "JPEG XL lossless encode succeeds");
    const auto input = snow::image::memory_input(encoded, "misleading.png");
    require(take(service.inspect(input), "inspect JPEG XL").format == Format::jxl,
            "JPEG XL container signature wins over extension");
    const snow::image::DocumentInfo info = take(service.inspect(input), "inspect JPEG XL");
    require(info.canvas_width == 2 && info.canvas_height == 2 && info.frames.size() == 1,
            "JPEG XL inspection reports dimensions and frame count");
    require(info.metadata.xmp == still.metadata.xmp,
            "JPEG XL inspection preserves XMP box metadata");
    Document decoded = take(service.decode(input), "decode JPEG XL");
    require(decoded.frames.front().image.pixels().size() ==
                    still.frames.front().image.pixels().size() &&
                std::equal(decoded.frames.front().image.pixels().begin(),
                           decoded.frames.front().image.pixels().end(),
                           still.frames.front().image.pixels().begin()),
            "JPEG XL preserves RGBA pixels losslessly");
    require(decoded.metadata.xmp == still.metadata.xmp,
            "JPEG XL decode preserves XMP box metadata");
    StorageSink jxl_sink;
    require(service.decode_to_sink(input, jxl_sink).has_value() && jxl_sink.ended &&
                jxl_sink.storage_requests == 1 && jxl_sink.callback_rows == 0 &&
                jxl_sink.pixels ==
                    std::vector<std::byte>(still.frames.front().image.pixels().begin(),
                                           still.frames.front().image.pixels().end()),
            "JPEG XL decodes directly into sink-owned frame storage");

    snow::image::DecodeOptions scaled_options;
    scaled_options.maximum_extent = 1;
    Document scaled = take(service.decode(input, scaled_options), "decode scaled JPEG XL");
    require(scaled.canvas_width == 1 && scaled.canvas_height == 1 &&
                scaled.frames.front().image.width() == 1,
            "JPEG XL maximum extent produces a bounded raster");

    Document animation = sample_document();
    animation.format = Format::jxl;
    animation.loop_count = 3;
    animation.frames[0].duration = std::chrono::milliseconds(25);
    snow::image::MutableImage second =
        take(snow::image::MutableImage::allocate(2, 2, snow::image::kRgba8),
             "allocate JPEG XL animation frame");
    std::fill(second.pixels().begin(), second.pixels().end(), std::byte{0xCC});
    Frame second_frame;
    second_frame.image = std::move(second).freeze();
    second_frame.duration = std::chrono::milliseconds(65);
    animation.frames.push_back(std::move(second_frame));
    auto animation_bytes = std::make_shared<std::vector<std::byte>>();
    status = service.encode(animation, snow::image::memory_output(animation_bytes), options);
    require(status.has_value(), "JPEG XL animation encode succeeds");
    AnimationStreamingSink jxl_animation_sink;
    require(service.decode_to_sink(snow::image::memory_input(animation_bytes), jxl_animation_sink)
                    .has_value() &&
                jxl_animation_sink.ended && jxl_animation_sink.frames_started == 2 &&
                jxl_animation_sink.frames_ended == 2 && jxl_animation_sink.rows == 4 &&
                jxl_animation_sink.info.frames.size() == 2 &&
                jxl_animation_sink.info.frames[0].duration == std::chrono::milliseconds(25) &&
                jxl_animation_sink.info.frames[1].duration == std::chrono::milliseconds(65),
            "JPEG XL animation publishes one bounded frame at a time");
    snow::image::DecodeOptions jxl_limited;
    jxl_limited.limits.maximum_working_bytes = 15;
    AnimationStreamingSink jxl_limited_sink;
    const Result<void> jxl_limited_status = service.decode_to_sink(
        snow::image::memory_input(animation_bytes), jxl_limited_sink, jxl_limited);
    require(!jxl_limited_status && jxl_limited_status.error().code == ErrorCode::limit_exceeded &&
                !jxl_limited_sink.ended,
            "JPEG XL animation enforces its one-frame working-memory limit");
    Document decoded_animation = take(service.decode(snow::image::memory_input(animation_bytes)),
                                      "decode JPEG XL animation");
    require(decoded_animation.frames.size() == 2 && decoded_animation.loop_count == 3,
            "JPEG XL animation preserves frame count and loop count");
    require(decoded_animation.frames[0].duration == std::chrono::milliseconds(25) &&
                decoded_animation.frames[1].duration == std::chrono::milliseconds(65),
            "JPEG XL animation preserves exact frame durations");
    require(decoded_animation.frames[1].image.pixels()[0] == std::byte{0xCC},
            "JPEG XL animation preserves the second frame pixels");
}

void test_jxl_mixed_8bit_animation(Service& service) {
    if (!service.encoder_info(Format::jxl))
        return;
    snow::image::PixelFormat bgr = snow::image::kRgb8;
    bgr.channels = snow::image::ChannelLayout::bgr;
    const std::array formats{snow::image::kRgb8, snow::image::kRgba8, bgr};
    for (const bool opaque : {true, false}) {
        for (const bool mixed_endian : {false, true}) {
            std::array<std::size_t, 3> order{0, 1, 2};
            do {
                Document document;
                document.format = Format::jxl;
                document.canvas_width = 5;
                document.canvas_height = 3;
                for (std::size_t index = 0; index < order.size(); ++index) {
                    snow::image::PixelFormat format = formats[order[index]];
                    // Byte order cannot affect 8-bit samples, including frames
                    // that take different packed-layout normalization paths.
                    format.little_endian = !mixed_endian || index % 2U == 0;
                    auto pixels = take(snow::image::MutableImage::allocate(5, 3, format),
                                       "allocate mixed-layout JPEG XL frame");
                    const bool reversed = format.channels == snow::image::ChannelLayout::bgr;
                    for (std::uint32_t y = 0; y < pixels.height(); ++y) {
                        for (std::uint32_t x = 0; x < pixels.width(); ++x) {
                            const std::array<std::byte, 3> rgb{
                                static_cast<std::byte>(x * 29U + index * 31U),
                                static_cast<std::byte>(y * 37U + index * 17U),
                                static_cast<std::byte>(x * 11U + y * 23U + index * 7U)};
                            std::byte* pixel = pixels.pixels().data() + y * pixels.row_stride() +
                                               x * format.channel_count();
                            pixel[0] = rgb[reversed ? 2U : 0U];
                            pixel[1] = rgb[1];
                            pixel[2] = rgb[reversed ? 0U : 2U];
                            if (format.channel_count() == 4U)
                                pixel[3] = opaque ? std::byte{255} : std::byte{128};
                        }
                    }
                    Frame frame;
                    frame.image = std::move(pixels).freeze();
                    frame.duration = std::chrono::milliseconds(40U * (index + 1U));
                    document.frames.push_back(std::move(frame));
                }
                snow::image::EncodeOptions options;
                options.format = Format::jxl;
                options.lossless = true;
                auto bytes = std::make_shared<std::vector<std::byte>>();
                take(service.encode(document, snow::image::memory_output(bytes), options),
                     "encode mixed-layout JPEG XL animation");
                const auto info = take(service.inspect(snow::image::memory_input(bytes)),
                                       "inspect mixed-layout JPEG XL animation");
                require(info.frames.size() == order.size() &&
                            std::all_of(
                                info.frames.begin(), info.frames.end(),
                                [opaque](const auto& frame) { return frame.has_alpha == !opaque; }),
                        "mixed-layout JPEG XL preserves frame count and alpha content");
                snow::image::DecodeOptions decode;
                decode.output_format = snow::image::kRgba8;
                const Document decoded =
                    take(service.decode(snow::image::memory_input(bytes), decode),
                         "decode mixed-layout JPEG XL animation");
                require(decoded.frames.size() == document.frames.size(),
                        "mixed-layout JPEG XL round trip preserves all frame orders");
                for (std::size_t index = 0; index < document.frames.size(); ++index) {
                    const ImageView input = document.frames[index].image.view();
                    const ImageView output = decoded.frames[index].image.view();
                    const bool reversed = input.format.channels == snow::image::ChannelLayout::bgr;
                    require(output.width == input.width && output.height == input.height &&
                                output.format == snow::image::kRgba8 &&
                                decoded.frames[index].duration == document.frames[index].duration,
                            "mixed-layout JPEG XL preserves frame dimensions and durations");
                    for (std::uint32_t y = 0; y < input.height; ++y) {
                        for (std::uint32_t x = 0; x < input.width; ++x) {
                            const std::byte* pixel = input.pixels.data() + y * input.row_stride +
                                                     x * input.format.channel_count();
                            const std::array<std::byte, 4> expected{
                                pixel[reversed ? 2U : 0U], pixel[1], pixel[reversed ? 0U : 2U],
                                input.format.channel_count() == 4U ? pixel[3] : std::byte{255}};
                            const std::byte* actual =
                                output.pixels.data() + y * output.row_stride + x * 4U;
                            require(std::equal(expected.begin(), expected.end(), actual),
                                    "mixed-layout JPEG XL preserves every frame's pixels");
                        }
                    }
                }
            } while (std::next_permutation(order.begin(), order.end()));
        }
    }
}

void test_openexr(Service& service) {
    if (!service.encoder_info(Format::exr))
        return;

    auto raster_bytes = std::make_shared<std::vector<std::byte>>();
    snow::image::EncodeOptions options;
    options.format = Format::exr;
    Result<snow::image::EncodeResult> status =
        service.encode(sample_document(), snow::image::memory_output(raster_bytes), options);
    require(status.has_value(), "OpenEXR raster fallback encode succeeds");
    require(
        take(service.inspect(snow::image::memory_input(raster_bytes)), "inspect OpenEXR").format ==
            Format::exr,
        "OpenEXR signature is detected");
    Document raster =
        take(service.decode(snow::image::memory_input(raster_bytes)), "decode raster OpenEXR");
    require(raster.frames.size() == 1 &&
                raster.frames[0].image.format() == snow::image::kRgba32Float,
            "OpenEXR raster fallback decodes to linear RGBA32F");
    float raster_red = 0.0F;
    float raster_alpha = 0.0F;
    std::memcpy(&raster_red, raster.frames[0].image.pixels().data(), sizeof(float));
    std::memcpy(&raster_alpha, raster.frames[0].image.pixels().data() + 7U * sizeof(float),
                sizeof(float));
    require(std::abs(raster_red - 1.0F) < 0.0001F &&
                std::abs(raster_alpha - 128.0F / 255.0F) < 0.0001F,
            "OpenEXR raster fallback preserves color and alpha values");

    Document source;
    source.format = Format::exr;

    snow::image::ExrPart layered;
    layered.name = "layered";
    layered.type = snow::image::ExrPartType::scanline;
    layered.data_window = {10, 20, 11, 20};
    layered.display_window = {0, 0, 31, 31};
    layered.channels.push_back(float_channel("beauty.R", {0.25F, 0.75F}));
    layered.channels.push_back(float_channel("beauty.G", {0.5F, 0.25F}));
    layered.channels.push_back(float_channel("beauty.B", {0.75F, 0.5F}));
    layered.channels.push_back(float_channel("beauty.A", {1.0F, 0.5F}));
    snow::image::MetadataBlock opaque;
    opaque.type = "snowCustom";
    opaque.content_type = "snowOpaqueTest";
    opaque.data = {std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};
    layered.attributes.push_back(opaque);
    source.exr_parts.push_back(std::move(layered));

    snow::image::ExrPart tiled;
    tiled.name = "mipmap";
    tiled.type = snow::image::ExrPartType::tiled;
    tiled.data_window = {0, 0, 3, 3};
    tiled.display_window = {0, 0, 31, 31};
    tiled.tile_width = 2;
    tiled.tile_height = 2;
    tiled.level_mode = snow::image::ExrLevelMode::mipmap;
    tiled.channels.push_back(float_channel("R", {0.0F, 0.1F, 0.2F, 0.3F, 0.4F, 0.5F, 0.6F, 0.7F,
                                                 0.8F, 0.9F, 1.0F, 0.9F, 0.8F, 0.7F, 0.6F, 0.5F}));
    snow::image::ExrLevel mip1;
    mip1.x_level = 1;
    mip1.y_level = 1;
    mip1.data_window = {0, 0, 1, 1};
    mip1.channels.push_back(float_channel("R", {0.2F, 0.4F, 0.6F, 0.8F}));
    tiled.levels.push_back(std::move(mip1));
    snow::image::ExrLevel mip2;
    mip2.x_level = 2;
    mip2.y_level = 2;
    mip2.data_window = {0, 0, 0, 0};
    mip2.channels.push_back(float_channel("R", {0.5F}));
    tiled.levels.push_back(std::move(mip2));
    source.exr_parts.push_back(std::move(tiled));

    snow::image::ExrPart deep;
    deep.name = "deep";
    deep.type = snow::image::ExrPartType::deep_scanline;
    deep.data_window = {0, 0, 0, 0};
    deep.display_window = {0, 0, 31, 31};
    snow::image::DeepSamples samples;
    samples.counts = {2};
    samples.channels.push_back(float_channel("R", {1.0F, 0.0F}));
    samples.channels.push_back(float_channel("G", {0.0F, 0.0F}));
    samples.channels.push_back(float_channel("B", {0.0F, 1.0F}));
    samples.channels.push_back(float_channel("A", {0.5F, 1.0F}));
    samples.channels.push_back(float_channel("Z", {1.0F, 2.0F}));
    deep.deep_samples = std::move(samples);
    source.exr_parts.push_back(std::move(deep));

    snow::image::ExrPart ripmap;
    ripmap.name = "ripmap";
    ripmap.type = snow::image::ExrPartType::tiled;
    ripmap.data_window = {0, 0, 1, 1};
    ripmap.display_window = {0, 0, 31, 31};
    ripmap.tile_width = 1;
    ripmap.tile_height = 1;
    ripmap.level_mode = snow::image::ExrLevelMode::ripmap;
    ripmap.channels.push_back(float_channel("R", {0.1F, 0.2F, 0.3F, 0.4F}));
    snow::image::ExrLevel rip_x;
    rip_x.x_level = 1;
    rip_x.y_level = 0;
    rip_x.data_window = {0, 0, 0, 1};
    rip_x.channels.push_back(float_channel("R", {0.15F, 0.35F}));
    ripmap.levels.push_back(std::move(rip_x));
    snow::image::ExrLevel rip_y;
    rip_y.x_level = 0;
    rip_y.y_level = 1;
    rip_y.data_window = {0, 0, 1, 0};
    rip_y.channels.push_back(float_channel("R", {0.2F, 0.3F}));
    ripmap.levels.push_back(std::move(rip_y));
    snow::image::ExrLevel rip_xy;
    rip_xy.x_level = 1;
    rip_xy.y_level = 1;
    rip_xy.data_window = {0, 0, 0, 0};
    rip_xy.channels.push_back(float_channel("R", {0.25F}));
    ripmap.levels.push_back(std::move(rip_xy));
    source.exr_parts.push_back(std::move(ripmap));

    snow::image::ExrPart deep_tiled;
    deep_tiled.name = "deep-tiled";
    deep_tiled.type = snow::image::ExrPartType::deep_tiled;
    deep_tiled.data_window = {0, 0, 0, 0};
    deep_tiled.display_window = {0, 0, 31, 31};
    deep_tiled.tile_width = 1;
    deep_tiled.tile_height = 1;
    snow::image::DeepSamples tiled_samples;
    tiled_samples.counts = {1};
    tiled_samples.channels.push_back(float_channel("R", {0.75F}));
    tiled_samples.channels.push_back(float_channel("G", {0.5F}));
    tiled_samples.channels.push_back(float_channel("B", {0.25F}));
    tiled_samples.channels.push_back(float_channel("A", {1.0F}));
    deep_tiled.deep_samples = std::move(tiled_samples);
    source.exr_parts.push_back(std::move(deep_tiled));

    auto multipart_bytes = std::make_shared<std::vector<std::byte>>();
    status = service.encode(source, snow::image::memory_output(multipart_bytes), options);
    if (!status) {
        std::cerr << "FAILED: multipart, tiled, and deep OpenEXR encode succeeds: "
                  << status.error().message << '\n';
        std::exit(1);
    }
    const snow::image::DocumentInfo info = take(
        service.inspect(snow::image::memory_input(multipart_bytes)), "inspect multipart OpenEXR");
    require(info.exr_parts.size() == 5 &&
                info.exr_parts[1].level_mode == snow::image::ExrLevelMode::mipmap,
            "OpenEXR inspection exposes multipart and tiled semantics");
    Document decoded = take(service.decode(snow::image::memory_input(multipart_bytes)),
                            "decode multipart OpenEXR");
    require(decoded.exr_parts.size() == 5 && decoded.frames.size() == 5,
            "OpenEXR decode preserves every part and display raster");
    require(decoded.exr_parts[0].name == "layered" && decoded.exr_parts[0].attributes.size() == 1 &&
                decoded.exr_parts[0].attributes[0].data == opaque.data,
            "OpenEXR preserves part names and opaque attributes");
    require(decoded.exr_parts[1].levels.size() == 2 &&
                std::abs(first_float(decoded.exr_parts[1].levels[1].channels[0]) - 0.5F) < 0.0001F,
            "OpenEXR preserves all mip levels and arbitrary channels");
    const auto& compact_deep_samples = decoded.exr_parts[2].deep_samples;
    require(compact_deep_samples.has_value() &&
                compact_deep_samples->counts == std::vector<std::uint32_t>{2},
            "OpenEXR preserves compact deep sample counts");
    require(decoded.exr_parts[3].level_mode == snow::image::ExrLevelMode::ripmap &&
                decoded.exr_parts[3].levels.size() == 3,
            "OpenEXR preserves every ripmap level");
    const auto& tiled_deep_samples = decoded.exr_parts[4].deep_samples;
    require(decoded.exr_parts[4].type == snow::image::ExrPartType::deep_tiled &&
                tiled_deep_samples.has_value() &&
                tiled_deep_samples->counts == std::vector<std::uint32_t>{1},
            "OpenEXR preserves deep tiled samples");
    const auto deep_pixels = decoded.frames[2].image.pixels();
    float deep_red = 0.0F;
    float deep_blue = 0.0F;
    float deep_alpha = 0.0F;
    std::memcpy(&deep_red, deep_pixels.data(), sizeof(float));
    std::memcpy(&deep_blue, deep_pixels.data() + 2U * sizeof(float), sizeof(float));
    std::memcpy(&deep_alpha, deep_pixels.data() + 3U * sizeof(float), sizeof(float));
    require(std::abs(deep_red - 0.5F) < 0.0001F && std::abs(deep_blue - 0.5F) < 0.0001F &&
                std::abs(deep_alpha - 1.0F) < 0.0001F,
            "OpenEXR deep samples flatten in depth order");

    auto reencoded_bytes = std::make_shared<std::vector<std::byte>>();
    status = service.encode(decoded, snow::image::memory_output(reencoded_bytes), options);
    require(status.has_value(), "decoded OpenEXR document re-encodes without semantic loss");
    Document redecoded = take(service.decode(snow::image::memory_input(reencoded_bytes)),
                              "decode re-encoded OpenEXR");
    require(redecoded.exr_parts.size() == 5 && redecoded.exr_parts[3].levels.size() == 3 &&
                redecoded.exr_parts[4].deep_samples.has_value(),
            "OpenEXR re-encode preserves multipart, ripmap, and deep tiled structures");

    snow::image::DecodeOptions limited;
    limited.limits.maximum_deep_samples = 1;
    Result<Document> rejected = service.decode(snow::image::memory_input(multipart_bytes), limited);
    require(!rejected && rejected.error().code == ErrorCode::limit_exceeded,
            "OpenEXR deep decode enforces configured sample limits");
}

void test_jpeg_round_trip(Service& service) {
    if (!service.encoder_info(Format::jpeg))
        return;
    snow::image::MutableImage source_image =
        take(snow::image::MutableImage::allocate(7, 5, snow::image::kRgba8),
             "allocate odd-sized JPEG source");
    for (std::uint32_t y = 0; y < source_image.height(); ++y) {
        for (std::uint32_t x = 0; x < source_image.width(); ++x) {
            const std::size_t offset =
                static_cast<std::size_t>(y) * source_image.row_stride() + x * 4U;
            source_image.pixels()[offset] = static_cast<std::byte>((x * 29U + y * 7U) & 0xFFU);
            source_image.pixels()[offset + 1U] = static_cast<std::byte>((x * 3U + y * 43U) & 0xFFU);
            source_image.pixels()[offset + 2U] =
                static_cast<std::byte>((x * 17U + y * 13U) & 0xFFU);
            source_image.pixels()[offset + 3U] = std::byte{0xFF};
        }
    }
    Document source;
    source.canvas_width = source_image.width();
    source.canvas_height = source_image.height();
    Frame source_frame;
    source_frame.image = std::move(source_image).freeze();
    source.frames.push_back(std::move(source_frame));

    auto encoded = std::make_shared<std::vector<std::byte>>();
    snow::image::EncodeOptions options;
    options.format = Format::jpeg;
    options.quality = 95;
    options.progressive = true;
    options.chroma_subsampling = snow::image::ChromaSubsampling::yuv420;
    Result<snow::image::EncodeResult> status =
        service.encode(source, snow::image::memory_output(encoded), options);
    require(status.has_value(), "JPEG encode succeeds");
    require(status.value().receipt.jpeg_chroma_subsampling ==
                snow::image::ChromaSubsampling::yuv420,
            "JPEG receipt reports manually selected 4:2:0 sampling");
    const std::array<std::byte, 2> progressiveMarker{std::byte{0xFF}, std::byte{0xC2}};
    // Check the SOF2 component sampling factors independently of the encoder receipt.
    const auto hasSampling = [&](const std::vector<std::byte>& data,
                                 snow::image::ChromaSubsampling sampling) {
        const auto marker = std::search(data.begin(), data.end(), progressiveMarker.begin(),
                                        progressiveMarker.end());
        if (data.end() - marker < 19 || marker[9] != std::byte{3})
            return false;
        const auto luma = sampling == snow::image::ChromaSubsampling::yuv444   ? 0x11
                          : sampling == snow::image::ChromaSubsampling::yuv422 ? 0x21
                                                                               : 0x22;
        return marker[11] == static_cast<std::byte>(luma) && marker[14] == std::byte{0x11} &&
               marker[17] == std::byte{0x11};
    };
    require(hasSampling(*encoded, snow::image::ChromaSubsampling::yuv420),
            "progressive JPEG output uses the requested 4:2:0 sampling");

    // ICC profiles are opaque to the codec. Split a large payload across APP2
    // markers to exercise libjpeg-turbo's assembly as well as every decode route.
    const std::vector<std::byte> profile(70'000, std::byte{0xA5});
    std::vector<std::byte> markers;
    for (int index = 0; index < 2; ++index) {
        constexpr std::size_t chunk_size = 35'000;
        constexpr std::size_t marker_size = 2 + 14 + chunk_size;
        markers.insert(markers.end(),
                       {std::byte{0xFF}, std::byte{0xE2}, static_cast<std::byte>(marker_size >> 8U),
                        static_cast<std::byte>(marker_size & 0xFFU)});
        for (const char byte : std::string_view("ICC_PROFILE\0", 12))
            markers.push_back(static_cast<std::byte>(byte));
        markers.push_back(static_cast<std::byte>(index + 1));
        markers.push_back(std::byte{2});
        const auto first = profile.begin() + index * static_cast<std::ptrdiff_t>(chunk_size);
        markers.insert(markers.end(), first, first + static_cast<std::ptrdiff_t>(chunk_size));
    }
    auto profiled_bytes = std::make_shared<std::vector<std::byte>>(*encoded);
    profiled_bytes->insert(profiled_bytes->begin() + 2, markers.begin(), markers.end());
    const auto profiled_input = snow::image::memory_input(profiled_bytes);
    const auto profiled_info = take(service.inspect(profiled_input), "inspect profiled JPEG");
    require(profiled_info.color.icc_profile == profile &&
                profiled_info.frames.front().color.icc_profile == profile,
            "JPEG inspection preserves the complete ICC profile on document and frame");
    const auto profiled_document = take(service.decode(profiled_input), "decode profiled JPEG");
    require(profiled_document.color.icc_profile == profile &&
                profiled_document.frames.front().color.icc_profile == profile,
            "owning JPEG decode retains its ICC profile");
    StorageSink profiled_sink;
    require(service.decode_to_sink(profiled_input, profiled_sink).has_value() &&
                profiled_sink.info.color.icc_profile == profile &&
                profiled_sink.info.frames.front().color.icc_profile == profile,
            "streaming JPEG decode retains its ICC profile");
    snow::image::DecodeOptions profile_limit;
    profile_limit.limits.maximum_metadata_bytes = profile.size() - 1;
    const auto rejected_profile = service.decode(profiled_input, profile_limit);
    require(!rejected_profile && rejected_profile.error().code == ErrorCode::limit_exceeded,
            "JPEG color metadata respects the configured size limit");
    profile_limit.preserve_metadata = false;
    const auto stripped_profile =
        take(service.decode(profiled_input, profile_limit), "decode JPEG without metadata");
    require(stripped_profile.color.icc_profile.empty() &&
                stripped_profile.frames.front().color.icc_profile.empty(),
            "JPEG metadata stripping omits ICC profiles without rejecting their size");

    const auto input = snow::image::memory_input(encoded);
    require(take(service.inspect(input), "inspect JPEG").format == Format::jpeg,
            "JPEG detected by signature");
    const snow::image::DocumentInfo info = take(service.inspect(input), "inspect JPEG");
    require(info.canvas_width == 7 && info.canvas_height == 5, "JPEG dimensions inspected");
    Document decoded = take(service.decode(input), "decode JPEG");
    require(decoded.frames.front().image.format() == snow::image::kRgb8,
            "JPEG RGB source decodes as native RGB8");
    StorageSink sink;
    require(service.decode_to_sink(input, sink).has_value() && sink.ended &&
                sink.storage_requests == 1 && sink.callback_rows == 0 &&
                sink.pixels.size() == 7U * 5U * 4U,
            "JPEG decodes directly into RGBA storage-backed sinks");

    snow::image::DecodeOptions scaled_options;
    scaled_options.maximum_extent = 3;
    scaled_options.output_format = snow::image::kRgba8;
    const auto scaled_descriptor =
        take(service.inspect(input, scaled_options), "inspect scaled JPEG preview");
    Document scaled_preview =
        take(service.decode(input, scaled_options), "decode scaled JPEG preview");
    require(scaled_descriptor.canvas_width <= 3 && scaled_descriptor.canvas_height <= 3 &&
                scaled_preview.canvas_width == scaled_descriptor.canvas_width &&
                scaled_preview.canvas_height == scaled_descriptor.canvas_height &&
                scaled_preview.frames.front().image.width() == scaled_descriptor.canvas_width &&
                scaled_preview.frames.front().image.height() == scaled_descriptor.canvas_height,
            "JPEG maximum_extent uses native scaled IDCT dimensions consistently");

    snow::image::MutableImage gray_image =
        take(snow::image::MutableImage::allocate(5, 3, snow::image::kGray8),
             "allocate grayscale JPEG source");
    for (std::size_t index = 0; index < gray_image.pixels().size(); ++index)
        gray_image.pixels()[index] = static_cast<std::byte>((index * 19U) & 0xFFU);
    Document gray_document;
    gray_document.canvas_width = gray_image.width();
    gray_document.canvas_height = gray_image.height();
    Frame gray_frame;
    gray_frame.image = std::move(gray_image).freeze();
    gray_document.frames.push_back(std::move(gray_frame));
    auto gray_encoded = std::make_shared<std::vector<std::byte>>();
    auto gray_status =
        service.encode(gray_document, snow::image::memory_output(gray_encoded), options);
    require(gray_status.has_value(), "grayscale JPEG encode succeeds");
    require(gray_status.value().receipt.jpeg_chroma_subsampling ==
                snow::image::ChromaSubsampling::none,
            "grayscale JPEG receipt resolves to grayscale sampling");
    const auto gray_info =
        take(service.inspect(snow::image::memory_input(gray_encoded)), "inspect gray JPEG");
    require(gray_info.canvas_width == 5 && gray_info.canvas_height == 3 &&
                gray_info.frames.front().native_format == snow::image::kGray8,
            "grayscale JPEG inspection preserves dimensions and pixel format");

    for (const auto& [quality, expected] :
         std::array<std::pair<int, snow::image::ChromaSubsampling>, 6>{
             std::pair{1, snow::image::ChromaSubsampling::yuv420},
             std::pair{79, snow::image::ChromaSubsampling::yuv420},
             std::pair{80, snow::image::ChromaSubsampling::yuv422},
             std::pair{89, snow::image::ChromaSubsampling::yuv422},
             std::pair{90, snow::image::ChromaSubsampling::yuv444},
             std::pair{100, snow::image::ChromaSubsampling::yuv444}}) {
        snow::image::EncodeOptions automatic = options;
        automatic.quality = quality;
        automatic.chroma_subsampling.reset();
        auto bytes = std::make_shared<std::vector<std::byte>>();
        auto automatic_status =
            service.encode(source, snow::image::memory_output(bytes), automatic);
        require(automatic_status.has_value() &&
                    automatic_status.value().receipt.jpeg_chroma_subsampling == expected &&
                    hasSampling(*bytes, expected),
                "JPEG Auto sampling follows the quality thresholds");
    }
    for (const auto manual :
         {snow::image::ChromaSubsampling::yuv444, snow::image::ChromaSubsampling::yuv422,
          snow::image::ChromaSubsampling::yuv420}) {
        snow::image::EncodeOptions selected = options;
        selected.quality = 75;
        selected.chroma_subsampling = manual;
        auto bytes = std::make_shared<std::vector<std::byte>>();
        auto selected_status = service.encode(source, snow::image::memory_output(bytes), selected);
        require(selected_status.has_value() &&
                    selected_status.value().receipt.jpeg_chroma_subsampling == manual &&
                    hasSampling(*bytes, manual),
                "JPEG manual sampling is reported by the receipt");
    }

    snow::image::MutableImage noisy =
        take(snow::image::MutableImage::allocate(1024, 1024, snow::image::kRgb8),
             "allocate streaming JPEG fixture");
    std::uint32_t random = 0x12345678U;
    for (std::byte& value : noisy.pixels()) {
        random = random * 1664525U + 1013904223U;
        value = static_cast<std::byte>(random >> 24U);
    }
    Document noisy_document;
    noisy_document.canvas_width = noisy.width();
    noisy_document.canvas_height = noisy.height();
    Frame noisy_frame;
    noisy_frame.image = std::move(noisy).freeze();
    noisy_document.frames.push_back(std::move(noisy_frame));
    snow::image::EncodeOptions streaming_options;
    streaming_options.format = Format::jpeg;
    streaming_options.quality = 100;
    streaming_options.chroma_subsampling = snow::image::ChromaSubsampling::yuv444;
    auto bounded = std::make_shared<BoundedCollectingSink>();
    auto bounded_status = service.encode(noisy_document, bounded, streaming_options);
    require(bounded_status.has_value() && bounded->writes > 1 &&
                bounded->maximum_write <= (std::size_t{256} << 10U),
            "streaming JPEG output never exceeds the 256 KiB destination bound");

    auto failing = std::make_shared<FailingByteSink>();
    auto sink_failure = service.encode(noisy_document, failing, streaming_options);
    require(!sink_failure && sink_failure.error().code == ErrorCode::io_error &&
                failing->writes == 1,
            "JPEG destination manager propagates incremental sink failures");

    std::stop_source packed_stop;
    auto cancelling = std::make_shared<CancellingByteSink>(&packed_stop);
    auto cancelled =
        service.encode(noisy_document, cancelling, streaming_options, packed_stop.get_token());
    require(!cancelled && cancelled.error().code == ErrorCode::cancelled && cancelling->writes == 1,
            "packed JPEG scanline encoding cooperatively observes cancellation");
}

void test_jpeg_alpha_matte(Service& service) {
    if (!service.encoder_info(Format::jpeg))
        return;
    struct MatteCase {
        std::string_view label;
        snow::image::AlphaMode mode;
        std::array<std::uint8_t, 3> stored;
        std::uint8_t opacity;
        std::array<int, 3> expected;
    };
    // Uniform rasters survive JPEG's DC-only blocks within a small tolerance,
    // while the superseded white matte would land far outside it.
    constexpr std::array matte_cases{
        MatteCase{"straight semi-transparent pixels composite onto black",
                  snow::image::AlphaMode::straight,
                  {200, 120, 60},
                  128,
                  {100, 60, 30}},
        MatteCase{"straight fully transparent pixels composite onto black",
                  snow::image::AlphaMode::straight,
                  {200, 120, 60},
                  0,
                  {0, 0, 0}},
        MatteCase{"premultiplied pixels pass through onto black",
                  snow::image::AlphaMode::premultiplied,
                  {100, 60, 30},
                  128,
                  {100, 60, 30}}};
    constexpr std::uint32_t matte_width = 8;
    constexpr std::uint32_t matte_height = 6;
    for (std::size_t index = 0; index < matte_cases.size(); ++index) {
        const MatteCase& matte = matte_cases[index];
        snow::image::PixelFormat format = snow::image::kRgba8;
        format.alpha = matte.mode;
        snow::image::MutableImage image =
            take(snow::image::MutableImage::allocate(matte_width, matte_height, format),
                 "allocate JPEG alpha matte fixture");
        for (std::size_t offset = 0; offset < image.pixels().size(); offset += 4) {
            image.pixels()[offset] = static_cast<std::byte>(matte.stored[0]);
            image.pixels()[offset + 1] = static_cast<std::byte>(matte.stored[1]);
            image.pixels()[offset + 2] = static_cast<std::byte>(matte.stored[2]);
            image.pixels()[offset + 3] = static_cast<std::byte>(matte.opacity);
        }
        snow::image::EncodeOptions options;
        options.format = Format::jpeg;
        options.quality = 95;
        auto encoded = std::make_shared<std::vector<std::byte>>();
        ImageRows source(std::move(image).freeze());
        take(service.encode(source, snow::image::memory_output(encoded), options),
             "JPEG alpha matte encode succeeds");
        Document decoded = take(service.decode(snow::image::memory_input(encoded)),
                                "decode JPEG alpha matte artifact");
        const Image& raster = decoded.frames.front().image;
        require(raster.format() == snow::image::kRgb8 && raster.width() == matte_width &&
                    raster.height() == matte_height,
                "JPEG alpha matte artifact decodes as an RGB8 raster");
        for (std::size_t offset = 0; offset + 2 < raster.pixels().size(); offset += 3) {
            for (std::size_t channel = 0; channel < 3; ++channel) {
                const int value = std::to_integer<int>(raster.pixels()[offset + channel]);
                require(std::abs(value - matte.expected[channel]) <= 3, matte.label);
            }
        }
    }
}

void test_gif_animation(Service& service) {
    if (!service.encoder_info(Format::gif))
        return;
    Document document = sample_document();
    document.format = Format::gif;
    document.loop_count = 0;
    document.frames.front().duration = std::chrono::milliseconds(120);
    document.frames.front().disposal = snow::image::FrameDisposal::background;

    snow::image::MutableImage second =
        take(snow::image::MutableImage::allocate(1, 1, snow::image::kRgba8), "allocate GIF frame");
    second.pixels()[0] = std::byte{0};
    second.pixels()[1] = std::byte{0};
    second.pixels()[2] = std::byte{0xFF};
    second.pixels()[3] = std::byte{0xFF};
    Frame frame;
    frame.image = std::move(second).freeze();
    frame.x = 1;
    frame.y = 1;
    frame.duration = std::chrono::milliseconds(30);
    frame.blend = snow::image::FrameBlend::over;
    frame.disposal = snow::image::FrameDisposal::previous;
    document.frames.push_back(std::move(frame));

    auto encoded = std::make_shared<std::vector<std::byte>>();
    snow::image::EncodeOptions options;
    options.format = Format::gif;
    Result<snow::image::EncodeResult> status =
        service.encode(document, snow::image::memory_output(encoded), options);
    require(status.has_value(), "animated GIF encode succeeds");
    Document decoded =
        take(service.decode(snow::image::memory_input(encoded)), "decode animated GIF");
    require(decoded.frames.size() == 2, "GIF preserves frame count");
    require(decoded.loop_count == 0, "GIF preserves infinite loop count");
    require(decoded.frames[0].duration == std::chrono::milliseconds(120),
            "GIF preserves first frame duration");
    require(decoded.frames[1].x == 1 && decoded.frames[1].y == 1, "GIF preserves frame rectangle");
    require(decoded.frames[1].disposal == snow::image::FrameDisposal::previous,
            "GIF preserves disposal mode");
    AnimationStreamingSink sink;
    require(service.decode_to_sink(snow::image::memory_input(encoded), sink).has_value() &&
                sink.ended && sink.frames_started == 2 && sink.frames_ended == 2 &&
                sink.rows == 3 && sink.info.frames.size() == 2 && sink.info.loop_count == 0 &&
                sink.info.frames[0].duration == std::chrono::milliseconds(120) &&
                sink.info.frames[1].disposal == snow::image::FrameDisposal::previous,
            "GIF publishes rows from one bounded frame at a time");

    snow::image::DecodeOptions selected_options;
    selected_options.frame_index = 1;
    const snow::image::DocumentInfo selected_info =
        take(service.inspect(snow::image::memory_input(encoded), selected_options),
             "inspect selected GIF frame");
    Document selected = take(service.decode(snow::image::memory_input(encoded), selected_options),
                             "decode selected GIF frame");
    require(selected_info.frames.size() == 1 && selected.frames.size() == 1 &&
                selected.frames.front().x == 1 && selected.frames.front().image.width() == 1,
            "GIF frame selection agrees across inspection and owning decode");

    snow::image::DecodeOptions limited_options;
    limited_options.limits.maximum_working_bytes = 9;
    AnimationStreamingSink limited_sink;
    const Result<void> limited_status =
        service.decode_to_sink(snow::image::memory_input(encoded), limited_sink, limited_options);
    require(!limited_status && limited_status.error().code == ErrorCode::limit_exceeded &&
                !limited_sink.ended,
            "GIF streaming enforces its bounded scanline working set");

    Document interlaced_document;
    interlaced_document.format = Format::gif;
    interlaced_document.canvas_width = 3;
    interlaced_document.canvas_height = 7;
    snow::image::MutableImage interlaced_pixels =
        take(snow::image::MutableImage::allocate(3, 7, snow::image::kRgba8),
             "allocate interlaced GIF frame");
    for (std::uint32_t y = 0; y < 7; ++y) {
        for (std::uint32_t x = 0; x < 3; ++x) {
            const std::size_t offset =
                static_cast<std::size_t>(y) * interlaced_pixels.row_stride() +
                static_cast<std::size_t>(x) * 4U;
            interlaced_pixels.pixels()[offset] =
                static_cast<std::byte>((y & 1U) != 0 ? 0xFF : 0x00);
            interlaced_pixels.pixels()[offset + 1U] =
                static_cast<std::byte>((y & 2U) != 0 ? 0xFF : 0x00);
            interlaced_pixels.pixels()[offset + 2U] =
                static_cast<std::byte>((y & 4U) != 0 ? 0xFF : 0x00);
            interlaced_pixels.pixels()[offset + 3U] = std::byte{0xFF};
        }
    }
    Frame interlaced_frame;
    interlaced_frame.image = std::move(interlaced_pixels).freeze();
    interlaced_document.frames.push_back(std::move(interlaced_frame));
    auto interlaced_bytes = std::make_shared<std::vector<std::byte>>();
    options.interlaced = true;
    require(
        service.encode(interlaced_document, snow::image::memory_output(interlaced_bytes), options)
            .has_value(),
        "interlaced GIF encode succeeds");
    Document interlaced_decoded =
        take(service.decode(snow::image::memory_input(interlaced_bytes)), "decode interlaced GIF");
    StorageSink interlaced_storage_sink;
    require(
        service.decode_to_sink(snow::image::memory_input(interlaced_bytes), interlaced_storage_sink)
                .has_value() &&
            interlaced_storage_sink.ended &&
            interlaced_storage_sink.pixels ==
                std::vector<std::byte>(interlaced_decoded.frames.front().image.pixels().begin(),
                                       interlaced_decoded.frames.front().image.pixels().end()),
        "interlaced GIF deinterlaces directly into sink-owned storage");
    AnimationStreamingSink interlaced_row_sink;
    require(service.decode_to_sink(snow::image::memory_input(interlaced_bytes), interlaced_row_sink)
                    .has_value() &&
                interlaced_row_sink.ended && interlaced_row_sink.rows == 7,
            "interlaced GIF publishes ordered rows with one bounded index frame");
}

void test_icon_containers(Service& service) {
    if (!service.encoder_info(Format::ico))
        return;
    Document icon = sample_document();
    icon.format = Format::ico;
    auto encoded_icon = std::make_shared<std::vector<std::byte>>();
    snow::image::EncodeOptions options;
    options.format = Format::ico;
    Result<snow::image::EncodeResult> status =
        service.encode(icon, snow::image::memory_output(encoded_icon), options);
    require(status.has_value(), "ICO encode succeeds");
    Document decoded_icon =
        take(service.decode(snow::image::memory_input(encoded_icon)), "decode ICO");
    require(decoded_icon.frames.size() == 1 && decoded_icon.frames[0].image.width() == 2,
            "ICO preserves embedded image");
    require(decoded_icon.frames[0].image.pixels()[7] == std::byte{0x80},
            "ICO PNG payload preserves alpha");

    Document multi_icon = sample_document();
    multi_icon.format = Format::ico;
    snow::image::MutableImage small_icon =
        take(snow::image::MutableImage::allocate(1, 1, snow::image::kRgba8),
             "allocate second ICO image");
    std::fill(small_icon.pixels().begin(), small_icon.pixels().end(), std::byte{0x7F});
    Frame small_icon_frame;
    small_icon_frame.image = std::move(small_icon).freeze();
    multi_icon.frames.push_back(std::move(small_icon_frame));
    auto multi_icon_bytes = std::make_shared<std::vector<std::byte>>();
    require(service.encode(multi_icon, snow::image::memory_output(multi_icon_bytes), options)
                .has_value(),
            "multi-image ICO encode succeeds");
    AnimationStreamingSink icon_sink;
    require(service.decode_to_sink(snow::image::memory_input(multi_icon_bytes), icon_sink)
                    .has_value() &&
                icon_sink.ended && icon_sink.frames_started == 2 && icon_sink.frames_ended == 2 &&
                icon_sink.rows == 3 && icon_sink.info.frames.size() == 2,
            "ICO publishes one bounded embedded image at a time");
    snow::image::DecodeOptions selected_icon_options;
    selected_icon_options.frame_index = 1;
    const snow::image::DocumentInfo selected_icon_info =
        take(service.inspect(snow::image::memory_input(multi_icon_bytes), selected_icon_options),
             "inspect selected ICO image");
    require(selected_icon_info.frames.size() == 1 && selected_icon_info.frames.front().width == 1,
            "ICO frame selection is reflected during inspection");
    snow::image::DecodeOptions limited_icon_options;
    limited_icon_options.limits.maximum_working_bytes = 15;
    AnimationStreamingSink limited_icon_sink;
    const Result<void> limited_icon_status = service.decode_to_sink(
        snow::image::memory_input(multi_icon_bytes), limited_icon_sink, limited_icon_options);
    require(!limited_icon_status && limited_icon_status.error().code == ErrorCode::limit_exceeded &&
                !limited_icon_sink.ended,
            "ICO streaming enforces its one-image working-memory limit");

    Document cursor = sample_document();
    cursor.format = Format::cur;
    cursor.frames[0].cursor_hotspot = std::array<std::uint32_t, 2>{1, 1};
    auto encoded_cursor = std::make_shared<std::vector<std::byte>>();
    options.format = Format::cur;
    status = service.encode(cursor, snow::image::memory_output(encoded_cursor), options);
    require(status.has_value(), "CUR encode succeeds");
    Document decoded_cursor =
        take(service.decode(snow::image::memory_input(encoded_cursor)), "decode CUR");
    const auto& cursor_hotspot = decoded_cursor.frames[0].cursor_hotspot;
    require(cursor_hotspot.has_value() &&
                cursor_hotspot.value() == std::array<std::uint32_t, 2>{1, 1},
            "CUR preserves hotspot");
}

void test_xbitmap_formats(Service& service) {
    if (service.encoder_info(Format::xbm)) {
        auto encoded = std::make_shared<std::vector<std::byte>>();
        snow::image::EncodeOptions options;
        options.format = Format::xbm;
        Result<snow::image::EncodeResult> status =
            service.encode(sample_document(), snow::image::memory_output(encoded), options);
        require(status.has_value(), "XBM encode succeeds");
        Document decoded = take(service.decode(snow::image::memory_input(encoded)), "decode XBM");
        require(decoded.frames[0].image.format() == snow::image::kGray8, "XBM decodes to Gray8");
        require(decoded.frames[0].image.pixels()[0] == std::byte{0},
                "XBM dark pixel survives threshold encoding");
    }
    if (service.encoder_info(Format::xpm)) {
        auto encoded = std::make_shared<std::vector<std::byte>>();
        snow::image::EncodeOptions options;
        options.format = Format::xpm;
        Result<snow::image::EncodeResult> status =
            service.encode(sample_document(), snow::image::memory_output(encoded), options);
        require(status.has_value(), "XPM encode succeeds");
        Document decoded = take(service.decode(snow::image::memory_input(encoded)), "decode XPM");
        require(decoded.frames[0].image.pixels()[0] == std::byte{0xFF}, "XPM preserves opaque red");
        require(decoded.frames[0].image.pixels()[7] == std::byte{0xFF},
                "XPM alpha threshold keeps alpha 128 opaque");
        require(decoded.frames[0].image.pixels()[11] == std::byte{0},
                "XPM encodes low alpha as None");
    }
}

std::shared_ptr<std::vector<std::byte>>
webp_offset_animation(std::span<const std::byte> still, std::uint32_t width = 8,
                      std::uint32_t height = 6, std::uint32_t x = 2, std::uint32_t y = 2,
                      std::uint32_t frame_width = 4, std::uint32_t frame_height = 2) {
    const auto append_number = [](std::vector<std::byte>& output, std::uint32_t value,
                                  unsigned count) {
        for (unsigned index = 0; index < count; ++index)
            output.push_back(static_cast<std::byte>((value >> (index * 8U)) & 0xffU));
    };
    const auto append_chunk = [&append_number](std::vector<std::byte>& output, const char* name,
                                               std::span<const std::byte> payload) {
        for (unsigned index = 0; index < 4; ++index)
            output.push_back(static_cast<std::byte>(name[index]));
        append_number(output, static_cast<std::uint32_t>(payload.size()), 4);
        output.insert(output.end(), payload.begin(), payload.end());
        if ((payload.size() & 1U) != 0)
            output.push_back(std::byte{0});
    };
    std::vector<std::byte> fragment;
    std::vector<std::byte> metadata;
    for (std::size_t offset = 12; offset + 8 <= still.size();) {
        std::uint32_t length = 0;
        for (unsigned index = 0; index < 4; ++index)
            length |= std::to_integer<std::uint32_t>(still[offset + 4 + index]) << (index * 8U);
        const std::size_t end = offset + 8 + length + (length & 1U);
        require(end <= still.size(), "offset WebP fixture has valid source chunks");
        if (std::memcmp(still.data() + offset, "VP8L", 4) == 0 ||
            std::memcmp(still.data() + offset, "VP8 ", 4) == 0 ||
            std::memcmp(still.data() + offset, "ALPH", 4) == 0) {
            fragment.insert(fragment.end(), still.begin() + static_cast<std::ptrdiff_t>(offset),
                            still.begin() + static_cast<std::ptrdiff_t>(end));
        } else if (std::memcmp(still.data() + offset, "ICCP", 4) == 0 ||
                   std::memcmp(still.data() + offset, "EXIF", 4) == 0 ||
                   std::memcmp(still.data() + offset, "XMP ", 4) == 0) {
            metadata.insert(metadata.end(), still.begin() + static_cast<std::ptrdiff_t>(offset),
                            still.begin() + static_cast<std::ptrdiff_t>(end));
        }
        offset = end;
    }
    require(!fragment.empty(), "offset WebP fixture contains an encoded fragment");
    auto output = std::make_shared<std::vector<std::byte>>();
    for (const char value : std::string_view("RIFF\0\0\0\0WEBP", 12))
        output->push_back(static_cast<std::byte>(value));
    std::vector<std::byte> extended{std::byte{0x3e}, std::byte{0}, std::byte{0}, std::byte{0}};
    append_number(extended, width - 1U, 3);
    append_number(extended, height - 1U, 3);
    append_chunk(*output, "VP8X", extended);
    // A nontransparent animation background must not fill the first canvas.
    std::vector<std::byte> animation{std::byte{0xff}, std::byte{0xff}, std::byte{0xff},
                                     std::byte{0xff}, std::byte{3},    std::byte{0}};
    append_chunk(*output, "ANIM", animation);
    for (unsigned index = 0; index < 2; ++index) {
        std::vector<std::byte> frame;
        append_number(frame, index == 0 ? x / 2U : 0, 3);
        append_number(frame, index == 0 ? y / 2U : 0, 3);
        append_number(frame, frame_width - 1U, 3);
        append_number(frame, frame_height - 1U, 3);
        append_number(frame, index == 0 ? 37U : 51U, 3);
        frame.push_back(index == 0 ? std::byte{1} : std::byte{2});
        frame.insert(frame.end(), fragment.begin(), fragment.end());
        append_chunk(*output, "ANMF", frame);
    }
    output->insert(output->end(), metadata.begin(), metadata.end());
    const auto riff_size = static_cast<std::uint32_t>(output->size() - 8U);
    for (unsigned index = 0; index < 4; ++index)
        (*output)[4 + index] = static_cast<std::byte>((riff_size >> (index * 8U)) & 0xffU);
    return output;
}

void test_webp_first_frame_preview(Service& service) {
    if (!service.encoder_info(Format::webp))
        return;
    Document source;
    source.format = Format::webp;
    source.canvas_width = 4;
    source.canvas_height = 2;
    auto pixels = take(snow::image::MutableImage::allocate(4, 2, snow::image::kRgba8),
                       "allocate offset WebP fragment");
    const std::array color{std::byte{80}, std::byte{120}, std::byte{160}, std::byte{128}};
    for (std::size_t offset = 0; offset < pixels.pixels().size(); offset += 4)
        std::copy(color.begin(), color.end(),
                  pixels.pixels().begin() + static_cast<std::ptrdiff_t>(offset));
    Frame frame;
    frame.image = std::move(pixels).freeze();
    source.frames.push_back(std::move(frame));
    source.color.icc_profile = {std::byte{'i'}, std::byte{'c'}, std::byte{'c'}};
    source.metadata.xmp = {std::byte{'<'}, std::byte{'x'}, std::byte{'/'}, std::byte{'>'}};
    source.metadata.exif = {
        std::byte{'I'}, std::byte{'I'}, std::byte{42}, std::byte{0}, std::byte{8},    std::byte{0},
        std::byte{0},   std::byte{0},   std::byte{1},  std::byte{0}, std::byte{0x12}, std::byte{1},
        std::byte{3},   std::byte{0},   std::byte{1},  std::byte{0}, std::byte{0},    std::byte{0},
        std::byte{6},   std::byte{0},   std::byte{0},  std::byte{0}, std::byte{0},    std::byte{0},
        std::byte{0},   std::byte{0}};
    auto still = std::make_shared<std::vector<std::byte>>();
    snow::image::EncodeOptions encode;
    encode.format = Format::webp;
    encode.lossless = true;
    require(service.encode(source, snow::image::memory_output(still), encode).has_value(),
            "encode offset WebP fragment");
    const auto encoded = webp_offset_animation(*still);
    snow::image::DecodeOptions inspect_options;
    inspect_options.limits.maximum_working_bytes = 0;
    inspect_options.limits.maximum_owned_output_bytes = 0;
    const auto info = take(service.inspect(snow::image::memory_input(encoded), inspect_options),
                           "inspect animation without raster memory");
    require(info.canvas_width == 8 && info.canvas_height == 6 && info.frames.size() == 2 &&
                info.loop_count == 3 && info.metadata.exif == source.metadata.exif &&
                info.color.icc_profile == source.color.icc_profile,
            "animation inspection publishes metadata without allocating canvases");
    const Document reference = take(service.decode(snow::image::memory_input(encoded)),
                                    "decode reference offset animation");
    snow::image::DecodeOptions first = inspect_options;
    first.frame_index = 0;
    StorageSink unscaled;
    require(
        service.decode_to_sink(snow::image::memory_input(encoded), unscaled, first).has_value() &&
            unscaled.ended && unscaled.storage_requests == 1 && unscaled.callback_rows == 0 &&
            std::equal(unscaled.pixels.begin(), unscaled.pixels.end(),
                       reference.frames.front().image.pixels().begin()),
        "frame-zero external storage preserves exact composited pixels without history");
    require(unscaled.info.frames.size() == 1 &&
                unscaled.info.frames.front().duration == std::chrono::milliseconds(37) &&
                unscaled.info.loop_count == 3 &&
                unscaled.info.metadata.orientation == snow::image::Orientation::rotate_90 &&
                unscaled.info.metadata.xmp == source.metadata.xmp,
            "frame-zero preview retains duration, loop, alpha, orientation and metadata");
    Document transparent_source = source;
    auto transparent_pixels = take(snow::image::MutableImage::allocate(4, 2, snow::image::kRgba8),
                                   "allocate exact transparent offset fragment");
    std::copy(source.frames.front().image.pixels().begin(),
              source.frames.front().image.pixels().end(), transparent_pixels.pixels().begin());
    transparent_pixels.pixels()[3] = std::byte{0};
    transparent_source.frames.front().image = std::move(transparent_pixels).freeze();
    auto transparent_still = std::make_shared<std::vector<std::byte>>();
    require(
        service.encode(transparent_source, snow::image::memory_output(transparent_still), encode)
            .has_value(),
        "encode exact transparent offset fragment");
    const auto transparent_encoded = webp_offset_animation(*transparent_still);
    const Document transparent_reference =
        take(service.decode(snow::image::memory_input(transparent_encoded)),
             "decode exact transparent offset reference");
    StorageSink transparent_preview;
    require(service.decode_to_sink(snow::image::memory_input(transparent_encoded),
                                   transparent_preview, first)
                    .has_value() &&
                std::equal(transparent_preview.pixels.begin(), transparent_preview.pixels.end(),
                           transparent_reference.frames.front().image.pixels().begin()) &&
                transparent_preview.pixels[(2U * 8U + 2U) * 4U] == color[0] &&
                transparent_preview.pixels[(2U * 8U + 2U) * 4U + 3U] == std::byte{0},
            "unscaled first-frame decoding retains color underneath transparent alpha");
    first.maximum_extent = 4;
    const auto preview_info = take(service.inspect(snow::image::memory_input(encoded), first),
                                   "inspect frame-zero preview with an extent hint");
    StorageSink hinted;
    require(
        service.decode_to_sink(snow::image::memory_input(encoded), hinted, first).has_value() &&
            hinted.pixels == unscaled.pixels && hinted.callback_rows == 0 &&
            preview_info.canvas_width == 8 && preview_info.canvas_height == 6 &&
            preview_info.frames.size() == 1 && hinted.info.canvas_width == 8 &&
            hinted.info.canvas_height == 6,
        "animated frame-zero decoding preserves the canvas and leaves caller scaling unchanged");
    for (std::uint32_t y = 0; y < 6; ++y) {
        for (std::uint32_t x = 0; x < 8; ++x) {
            const auto offset = static_cast<std::size_t>(y * 8U + x) * 4U;
            const std::array transparent{std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0}};
            const auto& expected = (y == 2 || y == 3) && x >= 2 && x < 6 ? color : transparent;
            require(std::equal(expected.begin(), expected.end(),
                               hinted.pixels.begin() + static_cast<std::ptrdiff_t>(offset)),
                    "exact frame offsets retain transparent canvas and straight alpha");
        }
    }
    first.limits.maximum_owned_output_bytes = hinted.pixels.size();
    first.limits.maximum_working_bytes = hinted.pixels.size();
    const Document owned = take(service.decode(snow::image::memory_input(encoded), first),
                                "decode owned frame-zero preview");
    require(owned.frames.size() == 1 && std::equal(hinted.pixels.begin(), hinted.pixels.end(),
                                                   owned.frames.front().image.pixels().begin()),
            "owned frame-zero decode allocates only its complete output canvas");
    first.orientation = snow::image::OrientationPolicy::apply;
    const Document oriented = take(service.decode(snow::image::memory_input(encoded), first),
                                   "apply first-frame WebP orientation");
    require(oriented.frames.size() == 1 && oriented.canvas_width == 6 &&
                oriented.canvas_height == 8 &&
                oriented.metadata.orientation == snow::image::Orientation::identity,
            "first-frame orientation rotates one exact canvas without materializing later frames");
    first.orientation = snow::image::OrientationPolicy::preserve;
    first.limits.maximum_working_bytes = hinted.pixels.size() - 1;
    AnimationStreamingSink row_limited;
    const auto row_failure =
        service.decode_to_sink(snow::image::memory_input(encoded), row_limited, first);
    require(!row_failure && row_failure.error().code == ErrorCode::limit_exceeded &&
                !row_limited.ended,
            "row-only first-frame sinks enforce the canvas working allocation limit");
    first.limits.maximum_working_bytes = hinted.pixels.size();
    AnimationStreamingSink rows;
    require(service.decode_to_sink(snow::image::memory_input(encoded), rows, first).has_value() &&
                rows.ended && rows.frames_started == 1 && rows.frames_ended == 1 && rows.rows == 6,
            "row-only first-frame sinks publish one complete canvas");
    class CancellingPreviewSink final : public PixelSink {
      public:
        explicit CancellingPreviewSink(std::stop_source& stop) : stop_(stop) {}
        Result<void> begin(const snow::image::DocumentInfo&) override {
            return {};
        }
        Result<void> begin_frame(std::uint32_t, const snow::image::FrameInfo&) override {
            return {};
        }
        Result<void> write_rows(std::uint32_t, std::uint32_t, std::size_t,
                                std::span<const std::byte>) override {
            stop_.request_stop();
            return {};
        }
        Result<void> end_frame(std::uint32_t) override {
            completed = true;
            return {};
        }
        Result<void> end() override {
            ended = true;
            return {};
        }
        bool completed = false;
        bool ended = false;

      private:
        std::stop_source& stop_;
    };
    std::stop_source cancellation;
    CancellingPreviewSink cancelling(cancellation);
    const auto cancelled = service.decode_to_sink(snow::image::memory_input(encoded), cancelling,
                                                  first, cancellation.get_token());
    require(!cancelled && cancelled.error().code == ErrorCode::cancelled && !cancelling.completed &&
                !cancelling.ended,
            "row callback cancellation prevents first-frame completion publication");
    for (unsigned limit = 0; limit < 3; ++limit) {
        snow::image::DecodeOptions limited = inspect_options;
        if (limit == 0)
            limited.limits.maximum_width = 7;
        else if (limit == 1)
            limited.limits.maximum_pixels = 47;
        else
            limited.limits.maximum_frames = 1;
        const auto inspected = service.inspect(snow::image::memory_input(encoded), limited);
        limited.frame_index = 0;
        StorageSink rejected;
        const auto decoded =
            service.decode_to_sink(snow::image::memory_input(encoded), rejected, limited);
        require(!inspected && inspected.error().code == ErrorCode::limit_exceeded && !decoded &&
                    decoded.error().code == ErrorCode::limit_exceeded &&
                    rejected.storage_requests == 0,
                "animation header limits reject before allocating sink pixels");
    }
    const auto large_canvas = webp_offset_animation(*still, 1024, 768, 1020, 766);
    first.limits.maximum_working_bytes = 0;
    first.limits.maximum_owned_output_bytes = 0;
    StorageSink edge;
    require(
        service.decode_to_sink(snow::image::memory_input(large_canvas), edge, first).has_value() &&
            edge.pixels.size() == 1024U * 768U * 4U &&
            std::equal(color.begin(), color.end(), edge.pixels.end() - 4),
        "edge fragments decode into one exact external canvas without history allocations");
}

void test_webp(Service& service) {
    const snow::image::EncoderInfo* info = service.encoder_info(Format::webp);
    if (!info)
        return;
    test_webp_first_frame_preview(service);
    require(snow::image::has_feature(info->features, snow::image::EncoderFeature::animation) &&
                snow::image::has_feature(info->features, snow::image::EncoderFeature::alpha) &&
                snow::image::has_feature(info->features, snow::image::EncoderFeature::metadata) &&
                info->limits.maximum_width == 16'383 && info->limits.maximum_height == 16'383 &&
                info->lossless_effort.minimum == 0 && info->lossless_effort.maximum == 9 &&
                info->lossless_effort.default_value == 6,
            "WebP encoder advertises metadata, limits, and lossless effort");
    snow::image::EncodeOptions normalization;
    normalization.format = Format::webp;
    normalization.lossless = true;
    normalization.quality = 91;
    normalization.effort = 5;
    normalization.lossless_effort = 12;
    auto normalized = take(snow::image::normalize_encode_options(*info, normalization),
                           "normalize lossless WebP options");
    require(normalized.quality == 0 && normalized.effort == 0 && normalized.lossless_effort == 9,
            "lossless WebP normalization removes lossy options and clamps compression");
    normalization.lossless = false;
    normalized = take(snow::image::normalize_encode_options(*info, normalization),
                      "normalize lossy WebP options");
    require(normalized.quality == 91 && normalized.effort == 5 && normalized.lossless_effort == 0,
            "lossy WebP normalization removes lossless compression effort");
    Document animation = sample_document();
    animation.format = Format::webp;
    animation.loop_count = 4;
    animation.frames[0].duration = std::chrono::milliseconds(40);
    Frame second;
    snow::image::MutableImage second_pixels =
        take(snow::image::MutableImage::allocate(2, 2, snow::image::kRgba8),
             "allocate WebP second frame");
    std::fill(second_pixels.pixels().begin(), second_pixels.pixels().end(), std::byte{0x60});
    second.image = std::move(second_pixels).freeze();
    second.duration = std::chrono::milliseconds(70);
    animation.frames.push_back(std::move(second));
    auto encoded = std::make_shared<std::vector<std::byte>>();
    snow::image::EncodeOptions encode;
    encode.format = Format::webp;
    encode.lossless = true;
    encode.quality = 100;
    encode.effort = 4;
    auto still_bytes = std::make_shared<std::vector<std::byte>>();
    require(service.encode(sample_document(), snow::image::memory_output(still_bytes), encode)
                .has_value(),
            "static WebP encode succeeds");
    StorageSink still_sink;
    require(
        service.decode_to_sink(snow::image::memory_input(still_bytes), still_sink).has_value() &&
            still_sink.ended && still_sink.storage_requests == 1 && still_sink.callback_rows == 0 &&
            still_sink.pixels.size() == 16,
        "static WebP decodes directly into storage-backed sinks");

    snow::image::MutableImage exact_pixels =
        take(snow::image::MutableImage::allocate(3, 1, snow::image::kRgba8),
             "allocate exact transparent WebP fixture");
    const std::array<std::byte, 12> exact_values{std::byte{17},  std::byte{29},  std::byte{43},
                                                 std::byte{0},   std::byte{71},  std::byte{83},
                                                 std::byte{97},  std::byte{1},   std::byte{101},
                                                 std::byte{113}, std::byte{127}, std::byte{255}};
    std::copy(exact_values.begin(), exact_values.end(), exact_pixels.pixels().begin());
    Document exact_document;
    exact_document.format = Format::webp;
    exact_document.canvas_width = 3;
    exact_document.canvas_height = 1;
    Frame exact_frame;
    exact_frame.image = std::move(exact_pixels).freeze();
    exact_document.frames.push_back(std::move(exact_frame));
    for (const int preset : {0, 6, 9}) {
        auto preset_bytes = std::make_shared<std::vector<std::byte>>();
        snow::image::EncodeOptions preset_options;
        preset_options.format = Format::webp;
        preset_options.lossless = true;
        preset_options.lossless_effort = preset;
        const auto preset_encoded = service.encode(
            exact_document, snow::image::memory_output(preset_bytes), preset_options);
        require(preset_encoded &&
                    preset_encoded.value().round_trip == snow::image::PixelRoundTrip::exact,
                "every tested WebP lossless preset reports an exact round trip");
        const Document preset_decoded =
            take(service.decode(snow::image::memory_input(preset_bytes)),
                 "decode exact transparent WebP fixture");
        require(std::equal(exact_values.begin(), exact_values.end(),
                           preset_decoded.frames.front().image.pixels().begin()),
                "lossless WebP preserves RGB values beneath transparent alpha");
    }

    snow::image::MutableImage four_k_pixels =
        take(snow::image::MutableImage::allocate(3840, 2160, snow::image::kRgba8),
             "allocate 4K WebP fixture");
    Document four_k;
    four_k.format = Format::webp;
    four_k.canvas_width = four_k_pixels.width();
    four_k.canvas_height = four_k_pixels.height();
    Frame four_k_frame;
    four_k_frame.image = std::move(four_k_pixels).freeze();
    four_k.frames.push_back(std::move(four_k_frame));
    auto four_k_lossless = std::make_shared<std::vector<std::byte>>();
    snow::image::EncodeOptions four_k_lossless_options;
    four_k_lossless_options.format = Format::webp;
    four_k_lossless_options.lossless = true;
    four_k_lossless_options.lossless_effort = 6;
    require(
        service.encode(four_k, snow::image::memory_output(four_k_lossless), four_k_lossless_options)
                .has_value() &&
            !four_k_lossless->empty(),
        "4K packed static lossless WebP encode succeeds");
    auto four_k_lossy = std::make_shared<std::vector<std::byte>>();
    snow::image::EncodeOptions four_k_lossy_options;
    four_k_lossy_options.format = Format::webp;
    four_k_lossy_options.quality = 75;
    four_k_lossy_options.effort = 4;
    require(service.encode(ImageRows(four_k.frames.front().image),
                           snow::image::memory_output(four_k_lossy), four_k_lossy_options)
                    .has_value() &&
                !four_k_lossy->empty(),
            "4K streamed static lossy WebP encode succeeds without animation state");

    const auto boundary_document = [](std::uint32_t width, std::uint32_t height) {
        snow::image::MutableImage pixels =
            take(snow::image::MutableImage::allocate(width, height, snow::image::kRgba8),
                 "allocate WebP dimension boundary fixture");
        Document document;
        document.format = Format::webp;
        document.canvas_width = width;
        document.canvas_height = height;
        Frame frame;
        frame.image = std::move(pixels).freeze();
        document.frames.push_back(std::move(frame));
        return document;
    };
    for (const auto& [width, height] : {std::pair{16'383U, 1U}, std::pair{1U, 16'383U}}) {
        auto boundary_bytes = std::make_shared<std::vector<std::byte>>();
        require(service
                    .encode(boundary_document(width, height),
                            snow::image::memory_output(boundary_bytes), four_k_lossless_options)
                    .has_value(),
                "WebP accepts dimensions at the 16,383 boundary");
    }
    auto invalid_bytes = std::make_shared<std::vector<std::byte>>();
    const Document invalid_document = boundary_document(16'384, 1);
    auto invalid_status = service.encode(
        invalid_document, snow::image::memory_output(invalid_bytes), four_k_lossless_options);
    require(!invalid_status && invalid_status.error().code == ErrorCode::limit_exceeded &&
                invalid_bytes->empty(),
            "document WebP encode rejects width 16,384 before writing");
    const Document invalid_raster_document = boundary_document(1, 16'384);
    invalid_status =
        service.encode(ImageRows(invalid_raster_document.frames.front().image),
                       snow::image::memory_output(invalid_bytes), four_k_lossless_options);
    require(!invalid_status && invalid_status.error().code == ErrorCode::limit_exceeded,
            "raster WebP encode rejects height 16,384 before reading pixels");

    snow::image::MutableImage odd_pixels =
        take(snow::image::MutableImage::allocate(7, 5, snow::image::kRgba8),
             "allocate odd alpha WebP source");
    for (std::uint32_t y = 0; y < odd_pixels.height(); ++y) {
        std::byte* row =
            odd_pixels.pixels().data() + static_cast<std::size_t>(y) * odd_pixels.row_stride();
        for (std::uint32_t x = 0; x < odd_pixels.width(); ++x) {
            const std::size_t offset = static_cast<std::size_t>(x) * 4U;
            row[offset] = static_cast<std::byte>((x * 31U + y * 7U) & 0xFFU);
            row[offset + 1U] = static_cast<std::byte>((x * 11U + y * 43U) & 0xFFU);
            row[offset + 2U] = static_cast<std::byte>((x * 53U + y * 17U) & 0xFFU);
            row[offset + 3U] = static_cast<std::byte>((x * 37U + y * 29U + 13U) & 0xFFU);
        }
    }
    Document odd_document;
    odd_document.format = Format::webp;
    odd_document.canvas_width = odd_pixels.width();
    odd_document.canvas_height = odd_pixels.height();
    Frame odd_frame;
    odd_frame.image = std::move(odd_pixels).freeze();
    odd_document.frames.push_back(std::move(odd_frame));
    snow::image::EncodeOptions lossy;
    lossy.format = Format::webp;
    lossy.lossless = false;
    lossy.quality = 92;
    lossy.effort = 4;
    auto lossy_bytes = std::make_shared<std::vector<std::byte>>();
    require(
        service.encode(odd_document, snow::image::memory_output(lossy_bytes), lossy).has_value(),
        "static lossy alpha WebP encode succeeds");
    StorageSink odd_sink;
    require(service.decode_to_sink(snow::image::memory_input(lossy_bytes), odd_sink).has_value() &&
                odd_sink.pixels.size() == 7U * 5U * 4U,
            "odd lossy WebP decodes to packed RGBA8");
    for (std::size_t offset = 3; offset < odd_sink.pixels.size(); offset += 4)
        require(odd_sink.pixels[offset] == odd_document.frames.front().image.pixels()[offset],
                "lossy WebP preserves every alpha value");
    snow::image::DecodeOptions scaled;
    scaled.maximum_extent = 3;
    const auto scaled_descriptor =
        take(service.inspect(snow::image::memory_input(lossy_bytes), scaled),
             "inspect scaled native WebP preview");
    Document scaled_document = take(service.decode(snow::image::memory_input(lossy_bytes), scaled),
                                    "decode scaled packed WebP preview");
    require(scaled_descriptor.canvas_width == 3 && scaled_descriptor.canvas_height == 2 &&
                scaled_document.canvas_width == scaled_descriptor.canvas_width &&
                scaled_document.canvas_height == scaled_descriptor.canvas_height,
            "WebP scaled inspection and codec decode dimensions agree");

    const auto exif_orientation = [](std::uint16_t orientation) {
        return std::vector<std::byte>{std::byte{'I'},
                                      std::byte{'I'},
                                      std::byte{42},
                                      std::byte{0},
                                      std::byte{8},
                                      std::byte{0},
                                      std::byte{0},
                                      std::byte{0},
                                      std::byte{1},
                                      std::byte{0},
                                      std::byte{0x12},
                                      std::byte{0x01},
                                      std::byte{3},
                                      std::byte{0},
                                      std::byte{1},
                                      std::byte{0},
                                      std::byte{0},
                                      std::byte{0},
                                      static_cast<std::byte>(orientation & 0xffU),
                                      static_cast<std::byte>(orientation >> 8U),
                                      std::byte{0},
                                      std::byte{0},
                                      std::byte{0},
                                      std::byte{0},
                                      std::byte{0},
                                      std::byte{0}};
    };
    exact_document.color.icc_profile = {std::byte{'i'}, std::byte{'c'}, std::byte{'c'}};
    exact_document.metadata.exif = exif_orientation(6);
    exact_document.metadata.xmp = {std::byte{'<'}, std::byte{'x'}, std::byte{'/'}, std::byte{'>'}};
    auto metadata_bytes = std::make_shared<std::vector<std::byte>>();
    snow::image::EncodeOptions metadata_options;
    metadata_options.format = Format::webp;
    metadata_options.lossless = true;
    metadata_options.preserve_metadata = true;
    require(
        service.encode(exact_document, snow::image::memory_output(metadata_bytes), metadata_options)
            .has_value(),
        "static WebP with ICC, EXIF, and XMP metadata encodes");
    Document metadata_preserved = take(service.decode(snow::image::memory_input(metadata_bytes)),
                                       "decode preserved WebP metadata");
    require(metadata_preserved.color.icc_profile == exact_document.color.icc_profile &&
                metadata_preserved.metadata.exif == exact_document.metadata.exif &&
                metadata_preserved.metadata.xmp == exact_document.metadata.xmp &&
                metadata_preserved.metadata.orientation == snow::image::Orientation::rotate_90,
            "static WebP round-trips ICC, EXIF, XMP, and orientation");
    snow::image::DecodeOptions apply_orientation_options;
    apply_orientation_options.orientation = snow::image::OrientationPolicy::apply;
    Document oriented =
        take(service.decode(snow::image::memory_input(metadata_bytes), apply_orientation_options),
             "apply WebP EXIF orientation");
    require(oriented.canvas_width == 1 && oriented.canvas_height == 3 &&
                oriented.metadata.orientation == snow::image::Orientation::identity &&
                oriented.metadata.exif != exact_document.metadata.exif,
            "WebP orientation application swaps dimensions and normalizes retained EXIF");
    auto stripped_bytes = std::make_shared<std::vector<std::byte>>();
    metadata_options.preserve_metadata = false;
    require(
        service.encode(exact_document, snow::image::memory_output(stripped_bytes), metadata_options)
            .has_value(),
        "static WebP metadata stripping encode succeeds");
    const Document stripped = take(service.decode(snow::image::memory_input(stripped_bytes)),
                                   "decode metadata-stripped WebP");
    require(stripped.color.icc_profile.empty() && stripped.metadata.exif.empty() &&
                stripped.metadata.xmp.empty(),
            "WebP metadata stripping removes ICC, EXIF, and XMP completely");

    animation.color.icc_profile = exact_document.color.icc_profile;
    animation.metadata.exif = exif_orientation(1);
    animation.metadata.xmp = exact_document.metadata.xmp;

    require(service.encode(animation, snow::image::memory_output(encoded), encode).has_value(),
            "animated WebP encode succeeds");
    AnimationStreamingSink animation_sink;
    require(
        service.decode_to_sink(snow::image::memory_input(encoded), animation_sink).has_value() &&
            animation_sink.ended && animation_sink.frames_started == 2 &&
            animation_sink.frames_ended == 2 && animation_sink.rows == 4 &&
            animation_sink.info.frames.size() == 2 &&
            animation_sink.info.frames[0].duration == std::chrono::milliseconds(40) &&
            animation_sink.info.frames[1].duration == std::chrono::milliseconds(70),
        "animated WebP publishes one composited frame at a time with durations");
    snow::image::DecodeOptions animation_limited;
    animation_limited.limits.maximum_working_bytes = 15;
    AnimationStreamingSink limited_animation_sink;
    const Result<void> animation_limited_status = service.decode_to_sink(
        snow::image::memory_input(encoded), limited_animation_sink, animation_limited);
    require(!animation_limited_status &&
                animation_limited_status.error().code == ErrorCode::limit_exceeded &&
                !limited_animation_sink.ended,
            "animated WebP enforces its single-canvas working-memory limit");
    require(take(service.inspect(snow::image::memory_input(encoded)), "inspect WebP").format ==
                Format::webp,
            "WebP content detection succeeds");
    Document decoded =
        take(service.decode(snow::image::memory_input(encoded)), "decode animated WebP");
    require(decoded.frames.size() == 2 && decoded.loop_count == 4,
            "WebP animation frame count and loop survive round trip");
    require(decoded.color.icc_profile == animation.color.icc_profile &&
                decoded.metadata.exif == animation.metadata.exif &&
                decoded.metadata.xmp == animation.metadata.xmp,
            "animated WebP round-trips ICC, EXIF, and XMP metadata");
    require(
        std::chrono::duration_cast<std::chrono::milliseconds>(decoded.frames[0].duration).count() ==
                40 &&
            std::chrono::duration_cast<std::chrono::milliseconds>(decoded.frames[1].duration)
                    .count() == 70,
        "WebP frame durations survive round trip");
    Document overflowing_animation = animation;
    overflowing_animation.frames[0].duration =
        std::chrono::milliseconds(std::numeric_limits<int>::max());
    overflowing_animation.frames[1].duration = std::chrono::milliseconds(1);
    auto overflow_bytes = std::make_shared<std::vector<std::byte>>();
    const auto overflow_status =
        service.encode(overflowing_animation, snow::image::memory_output(overflow_bytes), encode);
    require(!overflow_status && overflow_status.error().code == ErrorCode::limit_exceeded &&
                overflow_bytes->empty(),
            "WebP rejects cumulative animation timestamp overflow before allocation");
}

void test_shared_image_ownership() {
    snow::image::MutableImage mutable_image = take(
        snow::image::MutableImage::allocate(4, 3, snow::image::kRgba8), "allocate shared image");
    std::byte* allocation = mutable_image.pixels().data();
    mutable_image.pixels().front() = std::byte{0x5A};
    Image frozen = std::move(mutable_image).freeze();
    require(frozen.pixels().data() == allocation && frozen.pixels().front() == std::byte{0x5A},
            "freezing a mutable image preserves the allocation without copying");
    // This copy is the subject of the following shared-ownership assertion.
    // NOLINTNEXTLINE(performance-unnecessary-copy-initialization)
    Image copied = frozen;
    frozen = {};
    require(copied.pixels().data() == allocation && copied.pixels().front() == std::byte{0x5A},
            "an immutable copy retains the original pixels after the first owner is gone");

    auto large = take(snow::image::MutableImage::allocate(1025, 1025, snow::image::kRgba8),
                      "allocate large image");
    require(std::all_of(large.pixels().begin(), large.pixels().end(),
                        [](std::byte byte) { return byte == std::byte{0}; }),
            "large image storage is zero-initialized");
    large.pixels().back() = std::byte{0x6A};
    const auto* middle = large.pixels().data() + large.pixels().size() / 2;
    Image large_frozen = std::move(large).freeze();
    Image large_copy = large_frozen;
    large_frozen = {};
    require(snow::test_support::virtualMemoryMapped(middle) &&
                large_copy.pixels().back() == std::byte{0x6A},
            "frozen large image copies retain their mapped pixels");
    large_copy = {};
    require(!snow::test_support::virtualMemoryMapped(middle),
            "last large image owner releases its VM region");
}

void test_codec_scratch_lifetime(Service& service) {
    auto pixels = take(snow::image::MutableImage::allocate(1024, 512, snow::image::kRgba8),
                       "allocate codec scratch fixture");
    for (std::size_t offset = 0; offset < pixels.pixels().size(); offset += 4) {
        pixels.pixels()[offset] = std::byte{0x25};
        pixels.pixels()[offset + 1] = std::byte{0x56};
        pixels.pixels()[offset + 2] = std::byte{0xA8};
        pixels.pixels()[offset + 3] = std::byte{0x80};
    }
    Document document;
    document.canvas_width = pixels.width();
    document.canvas_height = pixels.height();
    Frame frame;
    frame.image = std::move(pixels).freeze();
    document.frames.push_back(std::move(frame));
    for (const Format format : {Format::png, Format::webp}) {
        if (!service.encoder_info(format))
            continue;
        snow::image::EncodeOptions encode;
        encode.format = format;
        encode.lossless = true;
        encode.interlaced = format == Format::png;
        auto encoded = std::make_shared<std::vector<std::byte>>();
        require(service.encode(document, snow::image::memory_output(encoded), encode).has_value(),
                "encode large codec scratch fixture");
        for (const bool reject : {false, true}) {
            ScratchLifetimeSink sink(document.frames.front().image.pixels(), reject);
            const Result<void> decoded =
                service.decode_to_sink(snow::image::memory_input(encoded), sink);
            require(reject ? !decoded && decoded.error().code == ErrorCode::cancelled
                           : decoded.has_value(),
                    "scratch row callback status reaches the caller");
            require(sink.address && !snow::test_support::virtualMemoryMapped(sink.address),
                    "large codec scratch releases its pages on success and row rejection");
        }
    }
    if (service.encoder_info(Format::jxl)) {
        ImageRows source(document.frames.front().image);
        snow::image::EncodeOptions options;
        options.format = Format::jxl;
        options.lossless = true;
        options.verified_alpha_content = snow::image::AlphaContent::non_opaque;
        auto encoded = std::make_shared<std::vector<std::byte>>();
        const auto status = service.encode(source, snow::image::memory_output(encoded), options);
        require(status.has_value() && source.address.load(),
                "native JPEG XL encode stages large source rows successfully");
        require(!snow::test_support::virtualMemoryMapped(source.address.load()),
                "native JPEG XL encode releases its full raster staging allocation");
        Document decoded = take(service.decode(snow::image::memory_input(encoded)),
                                "decode staged JPEG XL fixture");
        require(std::equal(decoded.frames.front().image.pixels().begin(),
                           decoded.frames.front().image.pixels().end(),
                           document.frames.front().image.pixels().begin()),
                "mapped native JPEG XL staging preserves all input pixels");
    }
}

Document opaque_document(std::uint32_t width = 8, std::uint32_t height = 6) {
    snow::image::MutableImage image =
        take(snow::image::MutableImage::allocate(width, height, snow::image::kRgba8),
             "allocate opaque image");
    for (std::uint32_t y = 0; y < height; ++y) {
        for (std::uint32_t x = 0; x < width; ++x) {
            const std::size_t offset = static_cast<std::size_t>(y) * image.row_stride() + x * 4U;
            image.pixels()[offset] = static_cast<std::byte>((x * 31U + y * 7U) & 0xFFU);
            image.pixels()[offset + 1U] = static_cast<std::byte>((x * 3U + y * 47U) & 0xFFU);
            image.pixels()[offset + 2U] = static_cast<std::byte>((x * 19U + y * 11U) & 0xFFU);
            image.pixels()[offset + 3U] = std::byte{0xFF};
        }
    }
    Document document;
    document.canvas_width = width;
    document.canvas_height = height;
    Frame frame;
    frame.image = std::move(image).freeze();
    document.frames.push_back(std::move(frame));
    return document;
}

void test_alpha_vector_boundaries() {
    const std::array<snow::image::PixelFormat, 4> formats{
        snow::image::PixelFormat{snow::image::SampleType::unsigned_integer,
                                 snow::image::ChannelLayout::gray_alpha,
                                 snow::image::AlphaMode::straight, 8, true},
        snow::image::kRgba8, snow::image::kBgra8, snow::image::kRgba16};
    for (auto format : formats) {
        for (bool little_endian : {false, true}) {
            format.little_endian = little_endian;
            const std::size_t sample_bytes = format.bits_per_channel / 8U;
            const std::size_t pixel_bytes = format.channel_count() * sample_bytes;
            for (std::uint32_t width : {1U, 3U, 4U, 7U, 8U, 9U, 16U, 17U, 33U}) {
                for (std::size_t alignment : {0U, 1U, 3U, 7U}) {
                    const std::size_t stride = width * pixel_bytes + 13;
                    std::vector<std::byte> pixels(stride * 3 + alignment, std::byte{0});
                    auto* first = pixels.data() + alignment;
                    for (std::size_t y = 0; y < 3; ++y) {
                        for (std::uint32_t x = 0; x < width; ++x) {
                            std::fill_n(first + y * stride + (x + 1) * pixel_bytes - sample_bytes,
                                        sample_bytes, std::byte{0xFF});
                        }
                    }
                    const ImageView view{
                        width, 3, format, stride, {first, pixels.size() - alignment}};
                    require(take(snow::image::classify_alpha(view), "classify vector alpha") ==
                                snow::image::AlphaContent::opaque,
                            "SIMD alpha classification ignores color, padding, and alignment");
                    for (std::uint32_t x = 0; x < width; ++x) {
                        auto* alpha = first + stride + (x + 1) * pixel_bytes - sample_bytes;
                        for (std::size_t byte = 0; byte < sample_bytes; ++byte) {
                            alpha[byte] = std::byte{0xFE};
                            require(
                                take(snow::image::classify_alpha(view), "classify alpha lane") ==
                                    snow::image::AlphaContent::non_opaque,
                                "every alpha byte in SIMD batches and scalar tails is checked");
                            alpha[byte] = std::byte{0xFF};
                        }
                    }
                }
            }
        }
    }
}

void test_alpha_classification() {
    Document opaque = opaque_document();
    require(take(snow::image::classify_alpha(opaque.frames[0].image), "classify opaque RGBA8") ==
                snow::image::AlphaContent::opaque,
            "opaque RGBA8 alpha is classified without conversion");
    const Image sharedCopy = opaque.frames[0].image;
    require(take(snow::image::classify_alpha(sharedCopy), "classify shared opaque image") ==
                snow::image::AlphaContent::opaque,
            "copied immutable images share cached alpha classification");
    Document transparent = opaque;
    snow::image::MutableImage changed =
        take(snow::image::MutableImage::copy(transparent.frames[0].image.view()),
             "copy transparent image");
    changed.pixels()[3] = std::byte{0x80};
    transparent.frames[0].image = std::move(changed).freeze();
    require(take(snow::image::classify_alpha(transparent.frames[0].image),
                 "classify transparent RGBA8") == snow::image::AlphaContent::non_opaque,
            "non-opaque RGBA8 alpha is detected");
    const std::array<snow::image::PixelFormat, 4> formats{
        snow::image::PixelFormat{snow::image::SampleType::unsigned_integer,
                                 snow::image::ChannelLayout::gray_alpha,
                                 snow::image::AlphaMode::straight, 8, true},
        snow::image::kBgra8, snow::image::kRgba16, snow::image::kRgba32Float};
    for (const auto& format : formats) {
        snow::image::MutableImage image = take(snow::image::MutableImage::allocate(2, 1, format),
                                               "allocate alpha-layout fixture");
        std::fill(image.pixels().begin(), image.pixels().end(), std::byte{0});
        const std::size_t sample_bytes = format.bits_per_channel / 8U;
        const std::size_t pixel_bytes = format.channel_count() * sample_bytes;
        for (std::size_t pixel = 0; pixel < 2; ++pixel) {
            std::byte* alpha =
                image.pixels().data() + pixel * pixel_bytes + pixel_bytes - sample_bytes;
            if (format.sample_type == snow::image::SampleType::floating_point) {
                const float one = 1.0F;
                std::memcpy(alpha, &one, sizeof(one));
            } else {
                std::fill_n(alpha, sample_bytes, std::byte{0xFF});
            }
        }
        require(take(snow::image::classify_alpha(image.view()), "classify alpha layout") ==
                    snow::image::AlphaContent::opaque,
                "supported alpha layouts classify full-scale alpha as opaque");
    }
    Document retryable = opaque_document(2048, 2048);
    std::stop_source cancelled;
    cancelled.request_stop();
    Result<snow::image::AlphaContent> stopped =
        snow::image::classify_alpha(retryable.frames[0].image, cancelled.get_token());
    require(!stopped && stopped.error().code == ErrorCode::cancelled,
            "alpha classification honors cancellation");
    require(take(snow::image::classify_alpha(retryable.frames[0].image),
                 "retry alpha classification") == snow::image::AlphaContent::opaque,
            "cancelled cached alpha classification remains retryable");

    Document concurrent = opaque_document(1024, 1024);
    auto classify = [&concurrent] {
        return snow::image::classify_alpha(concurrent.frames[0].image);
    };
    auto first = std::async(std::launch::async, classify);
    auto second = std::async(std::launch::async, classify);
    require(take(first.get(), "first concurrent alpha classification") ==
                    snow::image::AlphaContent::opaque &&
                take(second.get(), "second concurrent alpha classification") ==
                    snow::image::AlphaContent::opaque,
            "concurrent immutable-image alpha callers share a successful result");
}

void test_persistent_file_input() {
    const auto path =
        std::filesystem::temp_directory_path() /
        ("snow-image-input-" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".bin");
    std::vector<std::byte> expected(8192);
    for (std::size_t index = 0; index < expected.size(); ++index) {
        expected[index] = static_cast<std::byte>((index * 37U) & 0xFFU);
    }
    {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output.write(reinterpret_cast<const char*>(expected.data()),
                     static_cast<std::streamsize>(expected.size()));
        require(output.good(), "write persistent file-input fixture");
    }
    auto input = take(snow::image::file_input(path), "open persistent file input");
    require(take(input.source->size(), "persistent file size") == expected.size(),
            "file input caches its opened size");
    const auto readRange = [&input, &expected](std::size_t offset, std::size_t count) {
        std::vector<std::byte> actual(count);
        const std::size_t read =
            take(input.source->read_at(offset, actual), "persistent random read");
        return read == count && std::equal(actual.begin(), actual.end(),
                                           expected.begin() + static_cast<std::ptrdiff_t>(offset));
    };
    require(
        readRange(17, 311) && readRange(4096, 1024) &&
            take(input.source->read_at(expected.size(), std::span<std::byte>(expected).first(1)),
                 "persistent EOF") == 0,
        "persistent file input supports repeated random reads and exact EOF");
    auto first = std::async(std::launch::async, readRange, 100U, 500U);
    auto second = std::async(std::launch::async, readRange, 6000U, 700U);
    require(first.get() && second.get(),
            "persistent file input serializes concurrent seek and read operations");
    input = {};
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
}

void test_encode_receipts(Service& service) {
    const std::array formats{Format::bmp, Format::png,  Format::jpeg, Format::pbm,
                             Format::pgm, Format::ppm,  Format::gif,  Format::ico,
                             Format::cur, Format::webp, Format::xbm,  Format::xpm};
    for (const Format format : formats) {
        if (!service.encoder_info(format))
            continue;
        Document document = sample_document();
        document.format = format;
        snow::image::EncodeOptions options;
        options.format = format;
        options.lossless = format == Format::png || format == Format::webp;
        auto bytes = std::make_shared<std::vector<std::byte>>();
        const auto encoded = service.encode(document, snow::image::memory_output(bytes), options);
        require(encoded.has_value() && !bytes->empty(),
                "receipt fixture encodes for every enabled simple codec");
        const auto& receipt = encoded.value().receipt;
        require(receipt.format == format &&
                    receipt.document_kind == snow::image::DocumentKind::raster &&
                    receipt.encoder_finalized_and_sink_flushed &&
                    receipt.emitted_frame_count == receipt.emitted_frame_extents.size() &&
                    encoded.value().bytes_written == bytes->size(),
                "codec receipt reports finalized bytes and format");
        const auto inspected = take(service.inspect(snow::image::memory_input(bytes)),
                                    "independently inspect receipt fixture");
        require(receipt.canvas_width == inspected.canvas_width &&
                    receipt.canvas_height == inspected.canvas_height &&
                    receipt.emitted_frame_extents.size() == inspected.frames.size(),
                "codec receipt canvas and frame count agree with independent inspection");
        for (std::size_t index = 0; index < inspected.frames.size(); ++index) {
            const auto& extent = receipt.emitted_frame_extents[index];
            const auto& frame = inspected.frames[index];
            require(extent.x == frame.x && extent.y == frame.y && extent.width == frame.width &&
                        extent.height == frame.height,
                    "codec receipt extents agree with independent inspection");
        }
    }

    if (service.encoder_info(Format::png)) {
        const Document document = sample_document();
        auto bytes = std::make_shared<std::vector<std::byte>>();
        snow::image::EncodeOptions options;
        options.format = Format::png;
        const auto finished = service.encode(ImageRows(document.frames.front().image),
                                             snow::image::memory_output(bytes), options);
        require(finished.has_value() && finished.value().receipt.format == Format::png &&
                    finished.value().receipt.emitted_frame_count == 1 &&
                    finished.value().receipt.encoder_finalized_and_sink_flushed,
                "row encoding returns a validated artifact receipt");
    }

    if (service.encoder_info(Format::svg)) {
        const std::string svg =
            "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"7\" height=\"5\"></svg>";
        Document vector;
        vector.format = Format::svg;
        vector.canvas_width = 7;
        vector.canvas_height = 5;
        vector.vector = snow::image::VectorDocument{
            std::vector<std::byte>(reinterpret_cast<const std::byte*>(svg.data()),
                                   reinterpret_cast<const std::byte*>(svg.data()) + svg.size()),
            false};
        snow::image::EncodeOptions options;
        options.format = Format::svg;
        auto bytes = std::make_shared<std::vector<std::byte>>();
        const auto encoded = service.encode(vector, snow::image::memory_output(bytes), options);
        require(encoded.has_value() &&
                    encoded.value().receipt.document_kind == snow::image::DocumentKind::vector &&
                    encoded.value().receipt.canvas_width == 7 &&
                    encoded.value().receipt.canvas_height == 5 &&
                    encoded.value().receipt.emitted_frame_count == 0,
                "SVG receipt reports the outer vector artifact");
    }

    if (service.encoder_info(Format::png)) {
        auto sink = std::make_shared<FlushFailingByteSink>();
        snow::image::EncodeOptions options;
        options.format = Format::png;
        const auto failed = service.encode(sample_document(), sink, options);
        require(!failed && failed.error().code == ErrorCode::io_error && sink->flushes == 1 &&
                    sink->bytes != 0,
                "codec wrapper reports a sink flush failure after native finalization");
    }
}

Document png_palette_document(snow::image::PixelFormat format, std::uint32_t color_count) {
    snow::image::MutableImage image =
        take(snow::image::MutableImage::allocate(color_count, 1, format),
             "allocate PNG palette fixture");
    const std::size_t pixelBytes = take(format.bytes_per_pixel(), "measure PNG palette pixel");
    const bool bgr = format.channels == snow::image::ChannelLayout::bgr ||
                     format.channels == snow::image::ChannelLayout::bgra;
    const bool alpha = format.channels == snow::image::ChannelLayout::rgba ||
                       format.channels == snow::image::ChannelLayout::bgra;
    for (std::uint32_t x = 0; x < color_count; ++x) {
        std::byte* pixel = image.pixels().data() + static_cast<std::size_t>(x) * pixelBytes;
        const std::byte red = static_cast<std::byte>(x & 0xFFU);
        const std::byte green = static_cast<std::byte>((x >> 8U) & 0xFFU);
        const std::byte blue = static_cast<std::byte>((x * 73U) & 0xFFU);
        pixel[bgr ? 2U : 0U] = red;
        pixel[1] = green;
        pixel[bgr ? 0U : 2U] = blue;
        if (alpha)
            pixel[3] = static_cast<std::byte>(x == 0 ? 0 : 0xFF);
    }
    Document document;
    document.format = Format::png;
    document.canvas_width = color_count;
    document.canvas_height = 1;
    Frame frame;
    frame.image = std::move(image).freeze();
    document.frames.push_back(std::move(frame));
    return document;
}

void test_png_palette_behavior(Service& service) {
    if (!service.encoder_info(Format::png))
        return;
    snow::image::EncodeOptions options;
    options.format = Format::png;
    const std::array<std::uint32_t, 4> counts{1, 2, 255, 256};
    for (const std::uint32_t count : counts) {
        auto bytes = std::make_shared<std::vector<std::byte>>();
        const auto encoded = service.encode(png_palette_document(snow::image::kRgb8, count),
                                            snow::image::memory_output(bytes), options);
        require(encoded.has_value() && bytes->size() > 25U && (*bytes)[25] == std::byte{3},
                "eligible PNG color counts use deterministic indexed encoding");
    }
    auto photographic = std::make_shared<std::vector<std::byte>>();
    require(service.encode(png_palette_document(snow::image::kRgb8, 257),
                           snow::image::memory_output(photographic), options)
                    .has_value() &&
                photographic->size() > 25U && (*photographic)[25] == std::byte{2},
            "257-color PNG input falls back to direct RGB encoding");

    const snow::image::PixelFormat bgr8{snow::image::SampleType::unsigned_integer,
                                        snow::image::ChannelLayout::bgr,
                                        snow::image::AlphaMode::none, 8, true};
    const std::array<snow::image::PixelFormat, 4> channelFormats{
        snow::image::kRgb8, snow::image::kRgba8, bgr8, snow::image::kBgra8};
    for (const snow::image::PixelFormat format : channelFormats) {
        Document document = png_palette_document(format, 2);
        auto first = std::make_shared<std::vector<std::byte>>();
        auto second = std::make_shared<std::vector<std::byte>>();
        require(
            service.encode(document, snow::image::memory_output(first), options).has_value() &&
                service.encode(document, snow::image::memory_output(second), options).has_value() &&
                *first == *second,
            "PNG palette ordering is deterministic across channel layouts");
        const Document decoded = take(service.decode(snow::image::memory_input(first)),
                                      "decode channel-order PNG palette fixture");
        require(decoded.frames.front().image.pixels()[0] == std::byte{0} &&
                    decoded.frames.front().image.pixels()[1] == std::byte{0} &&
                    decoded.frames.front().image.pixels()[2] == std::byte{0} &&
                    decoded.frames.front().image.pixels()[4] == std::byte{1} &&
                    decoded.frames.front().image.pixels()[5] == std::byte{0} &&
                    decoded.frames.front().image.pixels()[6] == std::byte{73},
                "PNG palette preserves RGB/BGR channel ordering");
    }

    auto transparent = std::make_shared<std::vector<std::byte>>();
    require(service
                .encode(png_palette_document(snow::image::kRgba8, 2),
                        snow::image::memory_output(transparent), options)
                .has_value(),
            "transparent PNG palette fixture encodes");
    const std::array<std::byte, 4> trns{std::byte{'t'}, std::byte{'R'}, std::byte{'N'},
                                        std::byte{'S'}};
    require(std::search(transparent->begin(), transparent->end(), trns.begin(), trns.end()) !=
                transparent->end(),
            "transparent PNG palette emits a tRNS chunk");
    const auto decodedTransparent = take(service.decode(snow::image::memory_input(transparent)),
                                         "decode transparent PNG palette fixture");
    require(decodedTransparent.frames.front().image.pixels()[3] == std::byte{0},
            "transparent PNG palette retains alpha samples");

    std::stop_source cancelled;
    cancelled.request_stop();
    const auto stopped =
        service.encode(png_palette_document(snow::image::kRgb8, 256),
                       snow::image::memory_output(std::make_shared<std::vector<std::byte>>()),
                       options, cancelled.get_token());
    require(!stopped && stopped.error().code == ErrorCode::cancelled,
            "PNG palette discovery honors pre-cancelled encoding");
}

Result<Image> resize_fixture(const Document& document, const snow::image::ResizeOptions& options,
                             std::stop_token stop = {}, std::stop_source* cancel = nullptr) {
    ImageRows source(document.frames.front().image, cancel);
    auto image = take(snow::image::MutableImage::allocate(options.width, options.height,
                                                          source.descriptor().format),
                      "allocate resize destination");
    auto status = snow::image::resize_raster_into(source, options, image.mutable_view(), stop);
    if (!status)
        return status.error();
    return std::move(image).freeze();
}

void test_parallel_resize_determinism() {
    Document source = opaque_document(37, 29);
    const auto single =
        snow::image::ResizeOptions{19, 11, snow::image::ResamplingMethod::lanczos3, true, true, 1};
    auto parallel = single;
    parallel.maximum_threads = 4;
    Image one = take(resize_fixture(source, single), "single-threaded Lanczos resize");
    Image many = take(resize_fixture(source, parallel), "parallel Lanczos resize");
    require(one.pixels().size() == many.pixels().size() &&
                std::equal(one.pixels().begin(), one.pixels().end(), many.pixels().begin()),
            "Lanczos output is bit-identical across thread limits");

    snow::image::MutableImage bgra =
        take(snow::image::MutableImage::allocate(37, 29, snow::image::kBgra8),
             "allocate BGRA resize fixture");
    const auto rgbaPixels = source.frames[0].image.pixels();
    for (std::size_t offset = 0; offset < rgbaPixels.size(); offset += 4U) {
        bgra.pixels()[offset] = rgbaPixels[offset + 2U];
        bgra.pixels()[offset + 1U] = rgbaPixels[offset + 1U];
        bgra.pixels()[offset + 2U] = rgbaPixels[offset];
        bgra.pixels()[offset + 3U] = rgbaPixels[offset + 3U];
    }
    Document bgraSource = source;
    bgraSource.frames[0].image = std::move(bgra).freeze();
    Image bgraOne = take(resize_fixture(bgraSource, single), "single-threaded BGRA Lanczos resize");
    Image bgraMany = take(resize_fixture(bgraSource, parallel), "parallel BGRA Lanczos resize");
    require(std::equal(bgraOne.pixels().begin(), bgraOne.pixels().end(), bgraMany.pixels().begin()),
            "BGRA8 Lanczos fast path is bit-identical across thread limits");

    auto one_estimate =
        take(snow::image::estimate_resize_resources(37, 29, snow::image::kRgba8, single),
             "single-thread resize estimate");
    auto many_estimate =
        take(snow::image::estimate_resize_resources(37, 29, snow::image::kRgba8, parallel),
             "parallel resize estimate");
    require(many_estimate.working_bytes > one_estimate.working_bytes,
            "resize estimates include per-thread row-ring storage");

    std::stop_source cancellation;
    cancellation.request_stop();
    Result<Image> stopped = resize_fixture(source, parallel, cancellation.get_token());
    require(!stopped && stopped.error().code == ErrorCode::cancelled,
            "parallel resize honors cancellation");
}

void test_resize_table_resource_estimates() {
    using snow::image::ResamplingMethod;
    using snow::image::ResizeOptions;
    const ResizeOptions extreme{1, 1, ResamplingMethod::lanczos3, true, false, 1};
    const auto horizontal =
        take(snow::image::estimate_resize_resources(65'536, 1, snow::image::kRgba8, extreme),
             "estimate extreme horizontal resize tables");
    const auto vertical =
        take(snow::image::estimate_resize_resources(1, 65'536, snow::image::kRgba8, extreme),
             "estimate extreme vertical resize tables");
    require(horizontal.retained_bytes >= 65'536U * 8U &&
                horizontal.working_bytes >= (std::uint64_t{8} << 20U) &&
                vertical.retained_bytes >= 65'536U * 8U &&
                vertical.working_bytes < (std::uint64_t{32} << 20U),
            "resize admission includes both axis tables and bounded inversion scratch");
    auto nearest = extreme;
    nearest.method = ResamplingMethod::nearest;
    const auto sparse =
        take(snow::image::estimate_resize_resources(1, 65'536, snow::image::kRgba8, nearest),
             "estimate nearest sampling tables");
    require(sparse.retained_bytes < vertical.retained_bytes,
            "nearest sampling does not budget a Lanczos-sized coefficient table");
    const auto identity = take(snow::image::estimate_resize_resources(
                                   65'536, 1, snow::image::kRgba8, ResizeOptions{65'536, 1}),
                               "estimate identity rows");
    require(identity.retained_bytes == 0, "identity rows retain no filter tables");
    require(!snow::image::estimate_resize_resources(0, 1, snow::image::kRgba8, extreme) &&
                !snow::image::estimate_resize_resources(
                    1, 1, snow::image::kRgba8,
                    ResizeOptions{std::numeric_limits<std::uint32_t>::max(), 1}),
            "resize estimates reject unsupported dimensions before allocation");
}

Document patterned_resize_document(std::uint32_t width, std::uint32_t height,
                                   snow::image::PixelFormat format) {
    snow::image::MutableImage image =
        take(snow::image::MutableImage::allocate(width, height, format),
             "allocate streaming resize fixture");
    const bool floating = format.sample_type == snow::image::SampleType::floating_point;
    const bool bgr = format.channels == snow::image::ChannelLayout::bgra;
    const std::size_t pixel_bytes = take(format.bytes_per_pixel(), "get resize fixture pixel size");
    for (std::uint32_t y = 0; y < height; ++y) {
        for (std::uint32_t x = 0; x < width; ++x) {
            const float alpha = static_cast<float>(17U + ((x * 29U + y * 13U) % 239U)) / 255.0F;
            float red = static_cast<float>((x * 41U + y * 7U) & 0xFFU) / 255.0F;
            float green = static_cast<float>((x * 11U + y * 31U) & 0xFFU) / 255.0F;
            float blue = static_cast<float>((x * 3U + y * 47U) & 0xFFU) / 255.0F;
            if (format.alpha == snow::image::AlphaMode::premultiplied) {
                red *= alpha;
                green *= alpha;
                blue *= alpha;
            }
            std::byte* pixel = image.pixels().data() +
                               static_cast<std::size_t>(y) * image.row_stride() +
                               static_cast<std::size_t>(x) * pixel_bytes;
            if (floating) {
                const std::array<float, 4> values{bgr ? blue : red, green, bgr ? red : blue, alpha};
                std::memcpy(pixel, values.data(), sizeof(values));
            } else {
                pixel[0] = static_cast<std::byte>(std::lround((bgr ? blue : red) * 255.0F));
                pixel[1] = static_cast<std::byte>(std::lround(green * 255.0F));
                pixel[2] = static_cast<std::byte>(std::lround((bgr ? red : blue) * 255.0F));
                pixel[3] = static_cast<std::byte>(std::lround(alpha * 255.0F));
            }
        }
    }
    Document document;
    document.canvas_width = width;
    document.canvas_height = height;
    Frame frame;
    frame.image = std::move(image).freeze();
    document.frames.push_back(std::move(frame));
    return document;
}

void test_streaming_resize() {
    snow::image::PixelFormat premultiplied_rgba = snow::image::kRgba8;
    premultiplied_rgba.alpha = snow::image::AlphaMode::premultiplied;
    const std::array<snow::image::PixelFormat, 4> formats{
        snow::image::kRgba8, snow::image::kBgra8, premultiplied_rgba, snow::image::kRgba32Float};
    for (const snow::image::PixelFormat& format : formats) {
        const Document source = patterned_resize_document(23, 257, format);
        for (snow::image::ResamplingMethod method :
             {snow::image::ResamplingMethod::linear, snow::image::ResamplingMethod::lanczos3}) {
            for (bool premultiply : {false, true}) {
                const auto cached = snow::image::ResizeOptions{
                    17, 3, method, premultiply, true, 1, std::numeric_limits<std::uint64_t>::max()};
                auto streaming = cached;
                streaming.maximum_worker_cache_bytes = 1;
                const Image reference =
                    take(resize_fixture(source, cached), "cached polyphase resize reference");
                const Image bounded =
                    take(resize_fixture(source, streaming), "source-major polyphase resize");
                require(reference.pixels().size() == bounded.pixels().size() &&
                            std::equal(reference.pixels().begin(), reference.pixels().end(),
                                       bounded.pixels().begin()),
                        "source-major resize is bit-identical to cached polyphase");
            }
        }
    }

    const Document tall = patterned_resize_document(64, 32'768, snow::image::kRgba8);
    const auto bounded_options =
        snow::image::ResizeOptions{64, 1, snow::image::ResamplingMethod::lanczos3, true, true, 1};
    const Image reduced =
        take(resize_fixture(tall, bounded_options), "bounded extreme-aspect-ratio resize");
    require(reduced.width() == 64 && reduced.height() == 1 && reduced.pixels().size() == 64U * 4U,
            "extreme vertical downscale completes with bounded accumulators");

    const auto bounded_estimate = take(
        snow::image::estimate_resize_resources(64, 32'768, snow::image::kRgba8, bounded_options),
        "estimate bounded extreme resize");
    auto cached_options = bounded_options;
    cached_options.maximum_worker_cache_bytes = std::numeric_limits<std::uint64_t>::max();
    const auto cached_estimate = take(
        snow::image::estimate_resize_resources(64, 32'768, snow::image::kRgba8, cached_options),
        "estimate unbounded-cache extreme resize");
    require(bounded_estimate.working_bytes < cached_estimate.working_bytes &&
                bounded_estimate.working_bytes < (std::uint64_t{32} << 20U),
            "streaming resize estimates reflect the bounded working set");

    std::stop_source pre_cancelled;
    pre_cancelled.request_stop();
    Result<Image> stopped = resize_fixture(tall, bounded_options, pre_cancelled.get_token());
    require(!stopped && stopped.error().code == ErrorCode::cancelled,
            "streaming resize honors pre-cancellation");

    std::stop_source in_flight;
    stopped = resize_fixture(tall, bounded_options, in_flight.get_token(), &in_flight);
    require(!stopped && stopped.error().code == ErrorCode::cancelled,
            "streaming resize honors in-flight cancellation");
}

void test_opaque_codec_alpha_omission(Service& service) {
    for (Format format : {Format::png, Format::heif, Format::avif, Format::jxl}) {
        if (!service.encoder_info(format))
            continue;
        Document document = opaque_document(32, 32);
        document.format = format;
        snow::image::EncodeOptions options;
        options.format = format;
        options.lossless = format == Format::png || format == Format::jxl;
        auto bytes = std::make_shared<std::vector<std::byte>>();
        Result<snow::image::EncodeResult> encoded =
            service.encode(document, snow::image::memory_output(bytes), options);
        require(encoded.has_value(), "opaque alpha-omission fixture encodes");
        auto info = take(service.inspect(snow::image::memory_input(bytes)),
                         "inspect opaque alpha-omission fixture");
        if (info.frames.empty() || info.frames.front().has_alpha) {
            std::cerr << "opaque alpha omission failed for format " << static_cast<int>(format)
                      << '\n';
        }
        require(!info.frames.empty() && !info.frames.front().has_alpha,
                "opaque alpha-capable codec omits its alpha channel");
    }
}

void test_jxl_opaque_progressive_preview(Service& service) {
    if (!service.encoder_info(Format::jxl))
        return;
    Document document = opaque_document(128, 64);
    document.format = Format::jxl;
    document.frames.front().duration = std::chrono::milliseconds(40);
    Frame second = document.frames.front();
    second.duration = std::chrono::milliseconds(60);
    second.blend = snow::image::FrameBlend::over;
    document.frames.push_back(std::move(second));
    snow::image::EncodeOptions options;
    options.format = Format::jxl;
    options.quality = 75;
    options.effort = 7;
    options.progressive = true;
    auto bytes = std::make_shared<std::vector<std::byte>>();
    Result<snow::image::EncodeResult> encoded =
        service.encode(document, snow::image::memory_output(bytes), options);
    if (!encoded) {
        std::cerr << "opaque progressive JPEG XL encode failed: " << encoded.error().message
                  << '\n';
    }
    require(encoded.has_value(),
            "opaque blended JPEG XL animation encodes with the preview defaults");
    const auto info = take(service.inspect(snow::image::memory_input(bytes)),
                           "inspect opaque progressive JPEG XL");
    require(info.frames.size() == 2 && !info.frames.front().has_alpha,
            "opaque blended JPEG XL animation omits its alpha channel");

    snow::image::MutableImage float_image =
        take(snow::image::MutableImage::allocate(128, 64, snow::image::kRgba16Float),
             "allocate opaque JPEG XL GPU preview fixture");
    const std::array<std::uint16_t, 4> half_pixel{0x3800U, 0x3400U, 0x3000U, 0x3C00U};
    for (std::size_t offset = 0; offset < float_image.pixels().size();
         offset += sizeof(half_pixel)) {
        std::memcpy(float_image.pixels().data() + offset, half_pixel.data(), sizeof(half_pixel));
    }
    Document float_document;
    float_document.canvas_width = float_image.width();
    float_document.canvas_height = float_image.height();
    float_document.color.primaries = snow::image::ColorPrimaries::srgb;
    float_document.color.transfer = snow::image::TransferFunction::linear;
    Frame float_frame;
    float_frame.image = std::move(float_image).freeze();
    float_document.frames.push_back(std::move(float_frame));
    bytes = std::make_shared<std::vector<std::byte>>();
    encoded = service.encode(float_document, snow::image::memory_output(bytes), options);
    if (!encoded) {
        std::cerr << "opaque float16 progressive JPEG XL encode failed: " << encoded.error().message
                  << '\n';
    }
    require(encoded.has_value(), "opaque RGBA16F JPEG XL encodes with the GPU preview defaults");
}

} // namespace

int main(int argc, char* argv[]) {
    if (argc == 2 && std::string_view(argv[1]) == "--alpha-only") {
        test_alpha_classification();
        test_alpha_vector_boundaries();
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--resize-only") {
        test_parallel_resize_determinism();
        test_streaming_resize();
        test_resize_table_resource_estimates();
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--webp-only") {
        Service service;
        test_webp(service);
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--export-codecs-only") {
        Service service;
        test_bmp_round_trip(service);
        test_png_round_trip(service);
        test_jpeg_round_trip(service);
        test_jpeg_alpha_matte(service);
        test_jpeg_xl(service);
        test_jxl_mixed_8bit_animation(service);
        test_jxl_opaque_progressive_preview(service);
        test_webp(service);
        test_opaque_codec_alpha_omission(service);
        test_parallel_resize_determinism();
        test_streaming_resize();
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--buffer-paths-only") {
        Service service;
        test_codec_scratch_lifetime(service);
        test_bmp_round_trip(service);
        test_netpbm(service);
        test_png_round_trip(service);
        test_jpeg_round_trip(service);
        test_gif_animation(service);
        test_jpeg_xl(service);
        test_jxl_mixed_8bit_animation(service);
        test_jxl_opaque_progressive_preview(service);
        test_openexr(service);
        test_webp(service);
        test_xbitmap_formats(service);
        test_parallel_resize_determinism();
        test_streaming_resize();
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--ownership-only") {
        test_shared_image_ownership();
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--png-only") {
        Service service;
        test_png_round_trip(service);
        test_png_palette_behavior(service);
        std::cout << "snow_image PNG tests passed\n";
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--jpeg-only") {
        Service service;
        test_jpeg_round_trip(service);
        test_jpeg_alpha_matte(service);
        std::cout << "snow_image JPEG tests passed\n";
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--jxl-only") {
        Service service;
        test_jpeg_xl(service);
        test_jxl_mixed_8bit_animation(service);
        test_jxl_opaque_progressive_preview(service);
        std::cout << "snow_image JPEG XL tests passed\n";
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--heif-only") {
        Service service;
        test_heif_family(service);
        std::cout << "snow_image HEIF tests passed\n";
        return 0;
    }
    test_shared_image_ownership();
    test_alpha_classification();
    test_alpha_vector_boundaries();
    test_persistent_file_input();
    test_format_mapping();
    Service service;
    test_codec_scratch_lifetime(service);
    test_bmp_round_trip(service);
    test_netpbm(service);
    test_limits(service);
    test_png_round_trip(service);
    test_png_palette_behavior(service);
    test_encode_receipts(service);
    test_jpeg_round_trip(service);
    test_jpeg_alpha_matte(service);
    test_gif_animation(service);
    test_icon_containers(service);
    test_xbitmap_formats(service);
    test_svg_vector_round_trip(service);
    test_heif_family(service);
    test_jpeg_xl(service);
    test_jxl_mixed_8bit_animation(service);
    test_openexr(service);
    test_parallel_resize_determinism();
    test_streaming_resize();
    test_opaque_codec_alpha_omission(service);
    test_jxl_opaque_progressive_preview(service);
    test_webp(service);
    std::cout << "snow_image core tests passed\n";
    return 0;
}
