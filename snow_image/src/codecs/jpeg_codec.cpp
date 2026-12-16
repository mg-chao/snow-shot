#include "codecs/jpeg_codec.h"

#include <snow/memory/pixel_array.h>

#include <csetjmp>
#include <cstdio>
#include "jpeg_headers.h"
#include <turbojpeg.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324 4611)
#endif

namespace snow::image::internal {
namespace {

struct TjDeleter final {
    void operator()(void* handle) const noexcept {
        tj3Destroy(handle);
    }
};
using TjHandle = std::unique_ptr<void, TjDeleter>;

Status tj_error(void* handle, ErrorCode code) {
    const char* message = tj3GetErrorStr(handle);
    return Status::error(code, message && *message ? message : "libjpeg-turbo operation failed.",
                         "libjpeg-turbo");
}

struct JpegInfo final {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    int colorspace = TJCS_RGB;
    PixelFormat pixel_format = kRgb8;
    int turbo_pixel_format = TJPF_RGB;
    ColorEncoding color;
};

Result<std::pair<TjHandle, JpegInfo>> read_header(std::span<const std::byte> bytes,
                                                  const DecodeOptions& options) {
    if (bytes.size() > std::numeric_limits<std::size_t>::max()) {
        return Status::error(ErrorCode::limit_exceeded, "JPEG input is too large.",
                             "libjpeg-turbo");
    }
    TjHandle handle(tj3Init(TJINIT_DECOMPRESS));
    if (!handle) {
        return Status::error(ErrorCode::out_of_memory, "Could not create the JPEG decoder.",
                             "libjpeg-turbo");
    }
    if (tj3Set(handle.get(), TJPARAM_SAVEMARKERS, options.preserve_metadata ? 4 : 0) != 0) {
        return tj_error(handle.get(), ErrorCode::decode_failed);
    }
    if (tj3DecompressHeader(handle.get(), reinterpret_cast<const unsigned char*>(bytes.data()),
                            bytes.size()) != 0) {
        return tj_error(handle.get(), ErrorCode::corrupt_data);
    }
    const int width = tj3Get(handle.get(), TJPARAM_JPEGWIDTH);
    const int height = tj3Get(handle.get(), TJPARAM_JPEGHEIGHT);
    if (width <= 0 || height <= 0) {
        return Status::error(ErrorCode::corrupt_data, "JPEG dimensions are invalid.",
                             "libjpeg-turbo");
    }
    Result<void> dimensions = validate_dimensions(
        static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height), options.limits);
    if (!dimensions)
        return dimensions.error();
    JpegInfo info;
    info.width = static_cast<std::uint32_t>(width);
    info.height = static_cast<std::uint32_t>(height);
    info.colorspace = tj3Get(handle.get(), TJPARAM_COLORSPACE);
    if (options.preserve_metadata) {
        std::size_t profile_size = 0;
        // TurboJPEG reports an absent ICC profile as a warning with size zero.
        // Untagged JPEGs are valid; other retrieval failures remain decode errors.
        if (tj3GetICCProfile(handle.get(), nullptr, &profile_size) != 0 &&
            (profile_size != 0 || tj3GetErrorCode(handle.get()) != TJERR_WARNING))
            return tj_error(handle.get(), ErrorCode::corrupt_data);
        if (profile_size > options.limits.maximum_metadata_bytes) {
            return Status::error(ErrorCode::limit_exceeded,
                                 "JPEG ICC profile exceeds the metadata limit.", "libjpeg-turbo");
        }
        if (profile_size != 0) {
            unsigned char* raw_profile = nullptr;
            if (tj3GetICCProfile(handle.get(), &raw_profile, &profile_size) != 0)
                return tj_error(handle.get(), ErrorCode::corrupt_data);
            const std::unique_ptr<unsigned char, decltype(&tj3Free)> profile(raw_profile, &tj3Free);
            const auto* first = reinterpret_cast<const std::byte*>(profile.get());
            info.color.icc_profile.assign(first, first + profile_size);
        }
    }
    if (info.colorspace == TJCS_GRAY) {
        info.pixel_format = kGray8;
        info.turbo_pixel_format = TJPF_GRAY;
    } else if (info.colorspace == TJCS_CMYK || info.colorspace == TJCS_YCCK) {
        info.pixel_format = {SampleType::unsigned_integer, ChannelLayout::cmyk, AlphaMode::none, 8,
                             true};
        info.turbo_pixel_format = TJPF_CMYK;
    }
    return std::pair{std::move(handle), std::move(info)};
}

Result<JpegInfo> scaled_info(void* handle, JpegInfo info, const DecodeOptions& options) {
    if (!options.maximum_extent || *options.maximum_extent == 0 ||
        (info.width <= *options.maximum_extent && info.height <= *options.maximum_extent))
        return info;
    int count = 0;
    const tjscalingfactor* factors = tj3GetScalingFactors(&count);
    if (!factors || count <= 0) {
        return Status::error(ErrorCode::unsupported_feature,
                             "The JPEG decoder exposes no scaling factors.", "libjpeg-turbo");
    }
    const tjscalingfactor* selected = nullptr;
    std::uint64_t selected_pixels = 0;
    for (int index = 0; index < count; ++index) {
        const int width = TJSCALED(static_cast<int>(info.width), factors[index]);
        const int height = TJSCALED(static_cast<int>(info.height), factors[index]);
        if (width <= 0 || height <= 0 || width > static_cast<int>(*options.maximum_extent) ||
            height > static_cast<int>(*options.maximum_extent))
            continue;
        const std::uint64_t pixels =
            static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height);
        if (!selected || pixels > selected_pixels) {
            selected = &factors[index];
            selected_pixels = pixels;
        }
    }
    if (!selected) {
        return Status::error(
            ErrorCode::limit_exceeded,
            "The requested JPEG preview is smaller than the codec's minimum scaled output.",
            "libjpeg-turbo");
    }
    const tjscalingfactor selected_factor = *selected;
    if (tj3SetScalingFactor(handle, selected_factor) != 0)
        return tj_error(handle, ErrorCode::decode_failed);
    info.width =
        static_cast<std::uint32_t>(TJSCALED(static_cast<int>(info.width), selected_factor));
    info.height =
        static_cast<std::uint32_t>(TJSCALED(static_cast<int>(info.height), selected_factor));
    return info;
}

DocumentInfo document_info(const JpegInfo& info) {
    DocumentInfo document;
    document.format = Format::jpeg;
    document.canvas_width = info.width;
    document.canvas_height = info.height;
    document.color = info.color;
    document.frames.push_back({info.width, info.height, 0, 0, std::chrono::nanoseconds{0},
                               info.pixel_format, false, std::nullopt});
    document.frames.back().color = info.color;
    return document;
}

Result<int> turbo_pixel_format(const PixelFormat& format) {
    if (format.sample_type != SampleType::unsigned_integer || format.bits_per_channel != 8) {
        return Status::error(ErrorCode::unsupported_feature,
                             "JPEG encoding currently requires packed 8-bit unsigned pixels.",
                             "libjpeg-turbo");
    }
    switch (format.channels) {
    case ChannelLayout::gray:
        return TJPF_GRAY;
    case ChannelLayout::rgb:
        return TJPF_RGB;
    case ChannelLayout::rgba:
        return TJPF_RGBA;
    case ChannelLayout::bgr:
        return TJPF_BGR;
    case ChannelLayout::bgra:
        return TJPF_BGRA;
    case ChannelLayout::cmyk:
        return TJPF_CMYK;
    case ChannelLayout::gray_alpha:
    case ChannelLayout::indexed:
        return Status::error(ErrorCode::unsupported_feature,
                             "JPEG encoding does not accept this channel layout.", "libjpeg-turbo");
    }
    return Status::error(ErrorCode::unsupported_feature, "Unsupported JPEG pixel layout.",
                         "libjpeg-turbo");
}

constexpr std::size_t kJpegDestinationBytes = std::size_t{256} << 10U;
using JpegBoolean = decltype(jpeg_compress_struct::raw_data_in);

struct JpegErrorManager final {
    jpeg_error_mgr base{};
    std::jmp_buf jump{};
    std::array<char, JMSG_LENGTH_MAX> message{};
};

struct JpegDestinationManager final {
    jpeg_destination_mgr base{};
    ByteSink* sink = nullptr;
    JpegErrorManager* error = nullptr;
    std::array<JOCTET, kJpegDestinationBytes> buffer{};
    Status sink_error;
    bool has_sink_error = false;
};

struct JpegEncoderContext final {
    jpeg_compress_struct compressor{};
    JpegErrorManager error;
    JpegDestinationManager destination;
};

[[noreturn]] void jpeg_error_exit(j_common_ptr common) {
    auto* error = reinterpret_cast<JpegErrorManager*>(common->err);
    (*common->err->format_message)(common, error->message.data());
    std::longjmp(error->jump, 1);
}

void jpeg_init_destination(j_compress_ptr compressor) {
    auto* destination = reinterpret_cast<JpegDestinationManager*>(compressor->dest);
    destination->base.next_output_byte = destination->buffer.data();
    destination->base.free_in_buffer = destination->buffer.size();
}

JpegBoolean jpeg_empty_output_buffer(j_compress_ptr compressor) {
    auto* destination = reinterpret_cast<JpegDestinationManager*>(compressor->dest);
    bool failed = false;
    {
        Result<void> written = destination->sink->write(
            std::as_bytes(std::span(destination->buffer.data(), destination->buffer.size())));
        if (!written) {
            destination->sink_error = std::move(written).error();
            destination->has_sink_error = true;
            failed = true;
        }
    }
    // libjpeg's C error boundary must not bypass live C++ destructors.
    // Keep the failure on the heap and destroy the Result before jumping.
    if (failed)
        std::longjmp(destination->error->jump, 1);
    destination->base.next_output_byte = destination->buffer.data();
    destination->base.free_in_buffer = destination->buffer.size();
    return TRUE;
}

void jpeg_term_destination(j_compress_ptr compressor) {
    auto* destination = reinterpret_cast<JpegDestinationManager*>(compressor->dest);
    const std::size_t remaining = destination->buffer.size() - destination->base.free_in_buffer;
    if (remaining == 0)
        return;
    bool failed = false;
    {
        Result<void> written = destination->sink->write(
            std::as_bytes(std::span(destination->buffer.data(), remaining)));
        if (!written) {
            destination->sink_error = std::move(written).error();
            destination->has_sink_error = true;
            failed = true;
        }
    }
    if (failed)
        std::longjmp(destination->error->jump, 1);
}

void initialize_destination(JpegEncoderContext* context, ByteSink* sink) {
    context->destination.sink = sink;
    context->destination.error = &context->error;
    context->destination.base.init_destination = jpeg_init_destination;
    context->destination.base.empty_output_buffer = jpeg_empty_output_buffer;
    context->destination.base.term_destination = jpeg_term_destination;
    context->compressor.dest = &context->destination.base;
}

void configure_sampling(jpeg_compress_struct* compressor, ChromaSubsampling sampling) {
    if (sampling == ChromaSubsampling::none)
        return;
    compressor->comp_info[0].h_samp_factor = sampling == ChromaSubsampling::yuv444 ? 1 : 2;
    compressor->comp_info[0].v_samp_factor = sampling == ChromaSubsampling::yuv420 ? 2 : 1;
    compressor->comp_info[1].h_samp_factor = 1;
    compressor->comp_info[1].v_samp_factor = 1;
    compressor->comp_info[2].h_samp_factor = 1;
    compressor->comp_info[2].v_samp_factor = 1;
}

Result<J_COLOR_SPACE> jpeg_input_color_space(const PixelFormat& format) {
    if (format.sample_type != SampleType::unsigned_integer || format.bits_per_channel != 8) {
        return Status::error(ErrorCode::unsupported_feature,
                             "JPEG encoding requires packed 8-bit unsigned pixels.",
                             "libjpeg-turbo");
    }
    switch (format.channels) {
    case ChannelLayout::gray:
        return JCS_GRAYSCALE;
    case ChannelLayout::rgb:
        return JCS_EXT_RGB;
    case ChannelLayout::rgba:
        return JCS_EXT_RGBA;
    case ChannelLayout::bgr:
        return JCS_EXT_BGR;
    case ChannelLayout::bgra:
        return JCS_EXT_BGRA;
    case ChannelLayout::gray_alpha:
    case ChannelLayout::cmyk:
    case ChannelLayout::indexed:
        return Status::error(ErrorCode::unsupported_feature,
                             "JPEG encoding does not accept this channel layout.", "libjpeg-turbo");
    }
    return Status::error(ErrorCode::unsupported_feature, "Unsupported JPEG pixel layout.",
                         "libjpeg-turbo");
}

void begin_compression(JpegEncoderContext* context, std::uint32_t width, std::uint32_t height,
                       int components, J_COLOR_SPACE color_space, ChromaSubsampling sampling,
                       const EncodeOptions& options, ByteSink* sink) {
    context->compressor.err = jpeg_std_error(&context->error.base);
    context->error.base.error_exit = jpeg_error_exit;
    jpeg_CreateCompress(&context->compressor, JPEG_LIB_VERSION, sizeof(jpeg_compress_struct));
    initialize_destination(context, sink);
    context->compressor.image_width = width;
    context->compressor.image_height = height;
    context->compressor.input_components = components;
    context->compressor.in_color_space = color_space;
    jpeg_set_defaults(&context->compressor);
    configure_sampling(&context->compressor, sampling);
    jpeg_set_quality(&context->compressor, options.quality, TRUE);
    if (options.progressive)
        jpeg_simple_progression(&context->compressor);
    jpeg_start_compress(&context->compressor, TRUE);
}

Status compression_error(const JpegEncoderContext& context) {
    if (context.destination.has_sink_error)
        return context.destination.sink_error;
    return Status::error(ErrorCode::encode_failed,
                         context.error.message.front() != '\0'
                             ? std::string(context.error.message.data())
                             : std::string("libjpeg-turbo encoding failed."),
                         "libjpeg-turbo");
}

EncodedArtifactReceipt jpeg_receipt(const Document& document, ChromaSubsampling sampling) {
    EncodedArtifactReceipt receipt = receipt_for_document(document, Format::jpeg);
    receipt.jpeg_chroma_subsampling = sampling;
    return receipt;
}

EncodedArtifactReceipt jpeg_receipt(const RasterDescriptor& descriptor,
                                    ChromaSubsampling sampling) {
    EncodedArtifactReceipt receipt = receipt_for_descriptor(descriptor, Format::jpeg);
    receipt.jpeg_chroma_subsampling = sampling;
    return receipt;
}

} // namespace

int JpegCodec::probe(std::span<const std::byte> header, Format hint) const noexcept {
    if (header.size() >= 3 && header[0] == std::byte{0xFF} && header[1] == std::byte{0xD8} &&
        header[2] == std::byte{0xFF}) {
        return 100;
    }
    return hint == Format::jpeg ? 10 : 0;
}

Result<DocumentInfo> JpegCodec::inspect(const Input& input, const DecodeOptions& options,
                                        std::stop_token stop) const {
    if (stop.stop_requested())
        return cancelled_status();
    Result<InputBytes> bytes = read_contiguous(input, options.limits.maximum_input_bytes);
    if (!bytes)
        return bytes.error();
    Result<std::pair<TjHandle, JpegInfo>> header = read_header(bytes.value().bytes(), options);
    if (!header)
        return header.error();
    Result<JpegInfo> info =
        scaled_info(header.value().first.get(), std::move(header.value().second), options);
    if (!info)
        return info.error();
    return document_info(info.value());
}

Result<Document> JpegCodec::decode(const Input& input, const DecodeOptions& options,
                                   std::stop_token stop) const {
    Result<InputBytes> bytes = read_contiguous(input, options.limits.maximum_input_bytes);
    if (!bytes)
        return bytes.error();
    Result<std::pair<TjHandle, JpegInfo>> header = read_header(bytes.value().bytes(), options);
    if (!header)
        return header.error();
    TjHandle handle = std::move(header.value().first);
    Result<JpegInfo> scaled = scaled_info(handle.get(), std::move(header.value().second), options);
    if (!scaled)
        return scaled.error();
    JpegInfo info = std::move(scaled).value();
    if (options.output_format) {
        Result<int> output = turbo_pixel_format(*options.output_format);
        if (!output)
            return output.error();
        info.pixel_format = *options.output_format;
        info.turbo_pixel_format = output.value();
    }
    Result<std::size_t> pixel_bytes = info.pixel_format.bytes_per_pixel();
    if (!pixel_bytes)
        return pixel_bytes.error();
    const std::uint64_t output_bytes =
        static_cast<std::uint64_t>(info.width) * info.height * pixel_bytes.value();
    if (output_bytes > options.limits.maximum_owned_output_bytes) {
        return Status::error(ErrorCode::limit_exceeded,
                             "JPEG output exceeds the owning decode limit.", "libjpeg-turbo");
    }
    Result<MutableImage> allocated =
        MutableImage::allocate(info.width, info.height, info.pixel_format);
    if (!allocated)
        return allocated.error();
    MutableImage pixels = std::move(allocated).value();
    if (pixels.row_stride() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        return Status::error(ErrorCode::limit_exceeded, "JPEG output row is too large.",
                             "libjpeg-turbo");
    }
    if (stop.stop_requested())
        return cancelled_status();
    if (tj3Decompress8(handle.get(), reinterpret_cast<const unsigned char*>(bytes.value().data()),
                       bytes.value().size(),
                       reinterpret_cast<unsigned char*>(pixels.pixels().data()),
                       static_cast<int>(pixels.row_stride()), info.turbo_pixel_format) != 0) {
        return tj_error(handle.get(), ErrorCode::decode_failed);
    }
    if (stop.stop_requested())
        return cancelled_status();
    Document document;
    document.format = Format::jpeg;
    document.canvas_width = info.width;
    document.canvas_height = info.height;
    document.color = info.color;
    Frame frame;
    frame.color = info.color;
    frame.image = std::move(pixels).freeze();
    document.frames.push_back(std::move(frame));
    return document;
}

Result<void> JpegCodec::decode_to_sink(const Input& input, PixelSink& sink,
                                       const DecodeOptions& options, std::stop_token stop) const {
    Result<InputBytes> bytes = read_contiguous(input, options.limits.maximum_input_bytes);
    if (!bytes)
        return bytes.error();
    Result<std::pair<TjHandle, JpegInfo>> header = read_header(bytes.value().bytes(), options);
    if (!header)
        return header.error();
    TjHandle handle = std::move(header.value().first);
    Result<JpegInfo> scaled = scaled_info(handle.get(), std::move(header.value().second), options);
    if (!scaled)
        return scaled.error();
    const JpegInfo info = std::move(scaled).value();
    JpegInfo sinkInfo = info;
    sinkInfo.pixel_format = options.output_format.value_or(kRgba8);
    Result<int> sink_pixel_format = turbo_pixel_format(sinkInfo.pixel_format);
    if (!sink_pixel_format)
        return sink_pixel_format.error();
    sinkInfo.turbo_pixel_format = sink_pixel_format.value();
    Result<std::size_t> pixel_bytes = sinkInfo.pixel_format.bytes_per_pixel();
    if (!pixel_bytes)
        return pixel_bytes.error();
    if (info.width > std::numeric_limits<std::size_t>::max() / pixel_bytes.value()) {
        return Status::error(ErrorCode::limit_exceeded, "JPEG row size overflows.",
                             "libjpeg-turbo");
    }
    const std::size_t row_stride = static_cast<std::size_t>(info.width) * pixel_bytes.value();
    if (row_stride > static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
        info.height > std::numeric_limits<std::size_t>::max() / row_stride) {
        return Status::error(ErrorCode::limit_exceeded, "JPEG output size overflows.",
                             "libjpeg-turbo");
    }
    const std::size_t output_bytes = row_stride * info.height;
    const DocumentInfo metadata = document_info(sinkInfo);
    Result<void> status = sink.begin(metadata);
    if (!status)
        return status;
    status = sink.begin_frame(0, metadata.frames.front());
    if (!status)
        return status;

    std::span<std::byte> target = sink.frame_storage(0, row_stride, output_bytes);
    snow::memory::PixelArray<std::byte> owned;
    if (target.size() != output_bytes) {
        if (output_bytes > options.limits.maximum_owned_output_bytes) {
            return Status::error(
                ErrorCode::limit_exceeded,
                "JPEG output exceeds the owning decode limit; use a storage-backed sink.",
                "libjpeg-turbo");
        }
        try {
            owned.resize(output_bytes);
        } catch (const std::bad_alloc&) {
            return Status::error(ErrorCode::out_of_memory, "Could not allocate JPEG output pixels.",
                                 "libjpeg-turbo");
        }
        target = owned;
    }
    if (stop.stop_requested())
        return cancelled_status();
    if (tj3Decompress8(handle.get(), reinterpret_cast<const unsigned char*>(bytes.value().data()),
                       bytes.value().size(), reinterpret_cast<unsigned char*>(target.data()),
                       static_cast<int>(row_stride), sinkInfo.turbo_pixel_format) != 0) {
        return tj_error(handle.get(), ErrorCode::decode_failed);
    }
    if (stop.stop_requested())
        return cancelled_status();
    if (!owned.empty()) {
        status = sink.write_rows(0, info.height, row_stride, owned);
        if (!status)
            return status;
    }
    status = sink.end_frame(0);
    if (!status)
        return status;
    return sink.end();
}

Result<EncodedArtifactReceipt> JpegCodec::encode_to_sink(const Document& document,
                                                         const Output& output,
                                                         const EncodeOptions& options,
                                                         std::stop_token stop) const {
    if (document.frames.empty()) {
        return Status::error(ErrorCode::invalid_argument, "JPEG encoding requires one frame.",
                             "libjpeg-turbo");
    }
    const ImageView view = document.frames.front().image.view();
    Result<void> valid = view.validate();
    if (!valid)
        return valid.error();
    Result<J_COLOR_SPACE> color_space = jpeg_input_color_space(view.format);
    if (!color_space)
        return color_space.error();
    if (view.width > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
        view.height > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
        view.row_stride > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        return Status::error(ErrorCode::limit_exceeded,
                             "JPEG dimensions or stride exceed codec limits.", "libjpeg-turbo");
    }
    const bool grayscale = view.format.channels == ChannelLayout::gray;
    Result<ChromaSubsampling> resolved = resolve_jpeg_chroma_subsampling(options, grayscale);
    if (!resolved)
        return resolved.error();
    const ChromaSubsampling sampling = resolved.value();
    auto context = std::make_unique<JpegEncoderContext>();
    context->compressor.err = jpeg_std_error(&context->error.base);
    context->error.base.error_exit = jpeg_error_exit;
    if (setjmp(context->error.jump) != 0) {
        jpeg_destroy_compress(&context->compressor);
        return compression_error(*context);
    }
    if (stop.stop_requested())
        return cancelled_status();
    begin_compression(context.get(), view.width, view.height,
                      grayscale ? 1
                                : (view.format.channels == ChannelLayout::rgba ||
                                           view.format.channels == ChannelLayout::bgra
                                       ? 4
                                       : 3),
                      color_space.value(), sampling, options, output.get());
    while (context->compressor.next_scanline < context->compressor.image_height) {
        if (stop.stop_requested()) {
            jpeg_destroy_compress(&context->compressor);
            return cancelled_status();
        }
        const std::size_t offset =
            static_cast<std::size_t>(context->compressor.next_scanline) * view.row_stride;
        JSAMPROW row =
            reinterpret_cast<JSAMPROW>(const_cast<std::byte*>(view.pixels.data() + offset));
        if (jpeg_write_scanlines(&context->compressor, &row, 1) != 1) {
            jpeg_destroy_compress(&context->compressor);
            return Status::error(ErrorCode::encode_failed,
                                 "libjpeg-turbo did not consume a JPEG scanline.", "libjpeg-turbo");
        }
    }
    if (stop.stop_requested()) {
        jpeg_destroy_compress(&context->compressor);
        return cancelled_status();
    }
    jpeg_finish_compress(&context->compressor);
    jpeg_destroy_compress(&context->compressor);
    return jpeg_receipt(document, sampling);
}

Result<EncodedArtifactReceipt> JpegCodec::encode_raster_to_sink(const RasterSource& source,
                                                                const Output& output,
                                                                const EncodeOptions& options,
                                                                std::stop_token stop) const {
    const RasterDescriptor& descriptor = source.descriptor();
    Result<J_COLOR_SPACE> color_space = jpeg_input_color_space(descriptor.format);
    if (!color_space)
        return color_space.error();
    Result<std::size_t> row_bytes_result = descriptor.row_bytes();
    if (!row_bytes_result)
        return row_bytes_result.error();
    const std::size_t row_bytes = row_bytes_result.value();
    if (descriptor.width > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
        descriptor.height > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
        row_bytes > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        return Status::error(ErrorCode::limit_exceeded,
                             "JPEG dimensions or stride exceed codec limits.", "libjpeg-turbo");
    }
    const bool grayscale = descriptor.format.channels == ChannelLayout::gray;
    Result<ChromaSubsampling> selected = resolve_jpeg_chroma_subsampling(options, grayscale);
    if (!selected)
        return selected.error();
    const ChromaSubsampling sampling = selected.value();
    snow::memory::PixelArray<std::byte> row(row_bytes);
    auto context = std::make_unique<JpegEncoderContext>();
    context->compressor.err = jpeg_std_error(&context->error.base);
    context->error.base.error_exit = jpeg_error_exit;
    if (setjmp(context->error.jump) != 0) {
        jpeg_destroy_compress(&context->compressor);
        return compression_error(*context);
    }
    if (stop.stop_requested())
        return cancelled_status();
    const bool alpha = descriptor.format.channels == ChannelLayout::rgba ||
                       descriptor.format.channels == ChannelLayout::bgra;
    begin_compression(context.get(), descriptor.width, descriptor.height,
                      grayscale ? 1 : (alpha ? 4 : 3), color_space.value(), sampling, options,
                      output.get());
    while (context->compressor.next_scanline < context->compressor.image_height) {
        if (stop.stop_requested()) {
            jpeg_destroy_compress(&context->compressor);
            return cancelled_status();
        }
        const std::uint32_t y = context->compressor.next_scanline;
        {
            Result<void> read = source.read_rows(y, 1, row_bytes, row, stop);
            if (!read) {
                jpeg_destroy_compress(&context->compressor);
                return read.error();
            }
        }
        if (alpha && options.verified_alpha_content != AlphaContent::opaque) {
            auto* pixels = reinterpret_cast<std::uint8_t*>(row.data());
            for (std::uint32_t x = 0; x < descriptor.width; ++x) {
                std::uint8_t* pixel = pixels + static_cast<std::size_t>(x) * 4U;
                const unsigned int opacity = pixel[3];
                for (std::size_t channel = 0; channel < 3; ++channel) {
                    if (descriptor.format.alpha == AlphaMode::premultiplied) {
                        // Premultiplied samples already carry the black
                        // background's contribution and pass through.
                    } else {
                        // JPEG has no alpha channel: composite straight
                        // alpha onto black, matching the viewer's dark
                        // canvas instead of a white matte.
                        pixel[channel] = static_cast<std::uint8_t>(
                            (static_cast<unsigned int>(pixel[channel]) * opacity + 127U) / 255U);
                    }
                }
                pixel[3] = 255;
            }
        }
        JSAMPROW scanline = reinterpret_cast<JSAMPROW>(row.data());
        if (jpeg_write_scanlines(&context->compressor, &scanline, 1) != 1) {
            jpeg_destroy_compress(&context->compressor);
            return Status::error(ErrorCode::encode_failed,
                                 "libjpeg-turbo did not consume a JPEG scanline.", "libjpeg-turbo");
        }
    }
    if (stop.stop_requested()) {
        jpeg_destroy_compress(&context->compressor);
        return cancelled_status();
    }
    jpeg_finish_compress(&context->compressor);
    jpeg_destroy_compress(&context->compressor);
    return jpeg_receipt(descriptor, sampling);
}

} // namespace snow::image::internal

#if defined(_MSC_VER)
#pragma warning(pop)
#endif
