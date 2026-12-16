#include "codec_registry.h"

#include "codecs/bmp_codec.h"
#include "codecs/pnm_codec.h"
#if defined(SNOW_IMAGE_HAS_GIF)
#include "codecs/gif_codec.h"
#endif
#if defined(SNOW_IMAGE_HAS_ICON)
#include "codecs/icon_codec.h"
#endif
#if defined(SNOW_IMAGE_HAS_XBITMAP)
#include "codecs/xbitmap_codec.h"
#endif
#if defined(SNOW_IMAGE_HAS_SVG)
#include "codecs/svg_codec.h"
#endif
#if defined(SNOW_IMAGE_HAS_HEIF)
#include "codecs/heif_codec.h"
#endif
#if defined(SNOW_IMAGE_HAS_JXL)
#include "codecs/jxl_codec.h"
#endif
#if defined(SNOW_IMAGE_HAS_EXR)
#include "codecs/exr_codec.h"
#endif
#if defined(SNOW_IMAGE_HAS_JPEG)
#include "codecs/jpeg_codec.h"
#endif
#if defined(SNOW_IMAGE_HAS_PNG)
#include "codecs/png_codec.h"
#endif
#if defined(SNOW_IMAGE_HAS_WEBP)
#include "codecs/webp_codec.h"
#endif
#if defined(SNOW_IMAGE_HAS_TIFF)
#include "codecs/tiff_codec.h"
#endif

#include <algorithm>
#include <array>
#include <limits>
#include <new>
#include <utility>

namespace snow::image::internal {
namespace {

EncoderInfo describe_encoder(Format format) {
    EncoderInfo info;
    info.format = format;
    if (format == Format::bmp)
        info.limits.maximum_pixels = kBmpMaximumPixels;
    switch (format) {
    case Format::png:
        info.features = EncoderFeature::alpha | EncoderFeature::indexed |
                        EncoderFeature::compression_level | EncoderFeature::interlaced |
                        EncoderFeature::pixel_exact | EncoderFeature::metadata;
        info.compression_level = {0, 9, 6};
        info.limits.maximum_width = std::numeric_limits<std::int32_t>::max();
        info.limits.maximum_height = info.limits.maximum_width;
        info.cancellation = CodecCancellation::cooperative;
        break;
    case Format::jpeg:
        info.features = EncoderFeature::quality | EncoderFeature::progressive |
                        EncoderFeature::chroma_subsampling;
        info.quality = {1, 100, 75};
        info.limits = {65'500, 65'500, 1};
        info.cancellation = CodecCancellation::cooperative;
        break;
    case Format::tiff:
        info.features = EncoderFeature::alpha | EncoderFeature::compression_level |
                        EncoderFeature::pixel_exact | EncoderFeature::metadata;
        info.compression_level = {0, 9, 6};
        info.cancellation = CodecCancellation::cooperative;
        break;
    case Format::webp:
        info.features = EncoderFeature::alpha | EncoderFeature::animation |
                        EncoderFeature::quality | EncoderFeature::lossless |
                        EncoderFeature::effort | EncoderFeature::metadata;
        info.quality = {0, 100, 75};
        info.effort = {0, 6, 4};
        info.lossless_effort = {0, 9, 6};
        info.limits = {16'383, 16'383, static_cast<std::uint32_t>(std::numeric_limits<int>::max())};
        break;
    case Format::avif:
        info.features = EncoderFeature::alpha | EncoderFeature::animation |
                        EncoderFeature::quality | EncoderFeature::lossless |
                        EncoderFeature::effort | EncoderFeature::metadata;
        info.quality = {0, 100, 50};
        info.effort = {1, 9, 6};
        break;
    case Format::jxl:
        info.features = EncoderFeature::alpha | EncoderFeature::animation |
                        EncoderFeature::quality | EncoderFeature::lossless |
                        EncoderFeature::effort | EncoderFeature::progressive |
                        EncoderFeature::metadata;
        info.quality = {0, 100, 75};
        info.effort = {1, 10, 7};
        break;
    case Format::gif:
        info.features = EncoderFeature::animation | EncoderFeature::indexed;
        break;
    case Format::bmp:
    case Format::cur:
    case Format::ico:
        info.features = EncoderFeature::alpha;
        info.cancellation = CodecCancellation::cooperative;
        break;
    case Format::heif:
        info.features = EncoderFeature::alpha | EncoderFeature::animation |
                        EncoderFeature::quality | EncoderFeature::lossless |
                        EncoderFeature::effort | EncoderFeature::metadata;
        info.quality = {0, 100, 75};
        info.effort = {1, 9, 6};
        break;
    case Format::svgz:
        info.features = EncoderFeature::compression_level;
        info.compression_level = {0, 9, 6};
        info.cancellation = CodecCancellation::cooperative;
        break;
    case Format::exr:
        info.features = EncoderFeature::compression_level | EncoderFeature::metadata;
        info.compression_level = {0, 9, 6};
        info.cancellation = CodecCancellation::cooperative;
        break;
    case Format::pbm:
    case Format::pgm:
    case Format::ppm:
    case Format::svg:
    case Format::xbm:
    case Format::xpm:
    case Format::unknown:
        info.cancellation = CodecCancellation::cooperative;
        break;
    }
    return info;
}

Result<void> validate_receipt_shape(const EncodedArtifactReceipt& receipt, Format format) {
    if (receipt.format != format ||
        static_cast<std::uint8_t>(receipt.document_kind) >
            static_cast<std::uint8_t>(DocumentKind::deep) ||
        receipt.emitted_frame_count != receipt.emitted_frame_extents.size()) {
        return Status::error(ErrorCode::encode_failed,
                             "The encoder returned an invalid artifact receipt.");
    }
    if (receipt.document_kind == DocumentKind::raster && receipt.emitted_frame_count == 0) {
        return Status::error(ErrorCode::encode_failed,
                             "The raster encoder returned no emitted frames.");
    }
    const bool icon = format == Format::ico || format == Format::cur;
    if (!icon && receipt.emitted_frame_count > 0 &&
        (receipt.canvas_width == 0 || receipt.canvas_height == 0)) {
        return Status::error(ErrorCode::encode_failed,
                             "The encoder returned an empty artifact canvas.");
    }
    for (const EncodedFrameExtent& extent : receipt.emitted_frame_extents) {
        if (extent.width == 0 || extent.height == 0 ||
            extent.x > std::numeric_limits<std::uint32_t>::max() - extent.width ||
            extent.y > std::numeric_limits<std::uint32_t>::max() - extent.height) {
            return Status::error(ErrorCode::encode_failed,
                                 "The encoder returned an out-of-range frame extent.");
        }
        if (!icon &&
            (extent.x > receipt.canvas_width || extent.width > receipt.canvas_width - extent.x ||
             extent.y > receipt.canvas_height ||
             extent.height > receipt.canvas_height - extent.y)) {
            return Status::error(ErrorCode::encode_failed,
                                 "The encoder returned a frame outside its canvas.");
        }
    }
    if (icon) {
        for (const EncodedFrameExtent& extent : receipt.emitted_frame_extents) {
            if (extent.width > receipt.canvas_width || extent.height > receipt.canvas_height) {
                return Status::error(ErrorCode::encode_failed,
                                     "The icon receipt canvas is smaller than an emitted frame.");
            }
        }
    }
    return {};
}

} // namespace

bool first_frame_only(Format format) noexcept {
    switch (format) {
    case Format::bmp:
    case Format::jpeg:
    case Format::pbm:
    case Format::pgm:
    case Format::png:
    case Format::ppm:
    case Format::tiff:
    case Format::xbm:
    case Format::xpm:
        return true;
    default:
        return false;
    }
}

EncodedArtifactReceipt receipt_for_descriptor(const RasterDescriptor& descriptor, Format format) {
    EncodedArtifactReceipt receipt;
    receipt.format = format;
    receipt.canvas_width = descriptor.width;
    receipt.canvas_height = descriptor.height;
    receipt.emitted_frame_count = 1;
    receipt.emitted_frame_extents.push_back({0, 0, descriptor.width, descriptor.height});
    return receipt;
}

EncodedArtifactReceipt receipt_for_document(const Document& document, Format format) {
    EncodedArtifactReceipt receipt;
    receipt.format = format;
    receipt.document_kind = document.vector              ? DocumentKind::vector
                            : document.exr_parts.empty() ? DocumentKind::raster
                                                         : DocumentKind::deep;
    receipt.canvas_width = document.canvas_width;
    receipt.canvas_height = document.canvas_height;
    const std::size_t frame_count = first_frame_only(format)
                                        ? std::min<std::size_t>(1, document.frames.size())
                                        : document.frames.size();
    receipt.emitted_frame_extents.reserve(frame_count);
    for (std::size_t index = 0; index < frame_count; ++index) {
        const Frame& frame = document.frames[index];
        EncodedFrameExtent extent{frame.x, frame.y, frame.image.width(), frame.image.height()};
        if (first_frame_only(format) || format == Format::ico || format == Format::cur) {
            extent.x = 0;
            extent.y = 0;
        }
        receipt.emitted_frame_extents.push_back(extent);
    }
    if (format == Format::ico || format == Format::cur) {
        receipt.canvas_width = 0;
        receipt.canvas_height = 0;
        for (const EncodedFrameExtent& extent : receipt.emitted_frame_extents) {
            receipt.canvas_width = std::max(receipt.canvas_width, extent.width);
            receipt.canvas_height = std::max(receipt.canvas_height, extent.height);
        }
    } else if (first_frame_only(format) && !receipt.emitted_frame_extents.empty()) {
        receipt.canvas_width = receipt.emitted_frame_extents.front().width;
        receipt.canvas_height = receipt.emitted_frame_extents.front().height;
    }
    receipt.emitted_frame_count = static_cast<std::uint32_t>(receipt.emitted_frame_extents.size());
    return receipt;
}

namespace {
template <typename Encode>
Result<EncodeResult> finalize_encode(const Output& output, Format format,
                                     const EncodeOptions& options, bool canonical_webp,
                                     Encode encode) {
    Result<std::uint64_t> start = output->position();
    if (!start)
        return start.error();
    Result<EncodedArtifactReceipt> encoded = encode();
    if (!encoded)
        return encoded.error();
    Result<void> flushed = output->flush();
    if (!flushed)
        return flushed.error();
    Result<std::uint64_t> end = output->position();
    if (!end)
        return end.error();
    if (end.value() < start.value()) {
        return Status::error(ErrorCode::io_error,
                             "The output sink position moved backwards while encoding.");
    }
    if (end.value() == start.value()) {
        return Status::error(ErrorCode::encode_failed, "The encoder finalized an empty artifact.");
    }
    PixelRoundTrip round_trip = PixelRoundTrip::codec_artifact;
    if (format == Format::png || format == Format::tiff || canonical_webp ||
        (format == Format::jxl && options.lossless)) {
        round_trip = PixelRoundTrip::exact;
    }
    EncodedArtifactReceipt receipt = std::move(encoded).value();
    Result<void> receipt_status = validate_receipt_shape(receipt, format);
    if (!receipt_status)
        return receipt_status.error();
    receipt.encoder_finalized_and_sink_flushed = true;
    return EncodeResult{end.value() - start.value(), round_trip, std::move(receipt)};
}

} // namespace

Result<EncodeResult> Codec::encode(const Document& document, const Output& output,
                                   const EncodeOptions& options, std::stop_token stop) const {
    const bool canonical_webp =
        format() == Format::webp && options.lossless &&
        std::all_of(document.frames.begin(), document.frames.end(),
                    [](const Frame& frame) { return frame.image.format() == kRgba8; });
    return finalize_encode(output, format(), options, canonical_webp,
                           [&] { return encode_to_sink(document, output, options, stop); });
}

Result<EncodeResult> Codec::encode(const RasterSource& source, const Output& output,
                                   const EncodeOptions& options, std::stop_token stop) const {
    const bool canonical_webp =
        format() == Format::webp && options.lossless && source.descriptor().format == kRgba8;
    return finalize_encode(output, format(), options, canonical_webp,
                           [&] { return encode_raster_to_sink(source, output, options, stop); });
}

Result<EncodedArtifactReceipt> Codec::encode_raster_to_sink(const RasterSource& source,
                                                            const Output& output,
                                                            const EncodeOptions& options,
                                                            std::stop_token stop) const {
    // Some encoders require a complete image, e.g. when alpha must be scanned first.
    if (stop.stop_requested())
        return cancelled_status();
    const auto& raster = source.descriptor();
    auto allocated = MutableImage::allocate(raster.width, raster.height, raster.format, 64);
    if (!allocated)
        return allocated.error();
    auto image = std::move(allocated).value();
    auto read = source.read_rows(0, raster.height, image.row_stride(), image.pixels(), stop);
    if (!read)
        return read.error();
    Document document;
    document.format = format();
    document.canvas_width = raster.width;
    document.canvas_height = raster.height;
    document.metadata = raster.metadata;
    document.color = raster.color;
    Frame frame;
    frame.image = std::move(image).freeze();
    document.frames.push_back(std::move(frame));
    return encode_to_sink(document, output, options, stop);
}

Result<void> Codec::decode_to_sink(const Input& input, PixelSink& sink,
                                   const DecodeOptions& options, std::stop_token stop) const {
    Result<Document> decoded = decode(input, options, stop);
    if (!decoded) {
        return decoded.error();
    }
    Document& document = decoded.value();
    DocumentInfo info;
    info.format = document.format;
    info.canvas_width = document.canvas_width;
    info.canvas_height = document.canvas_height;
    info.loop_count = document.loop_count;
    info.metadata = document.metadata;
    info.color = document.color;
    info.is_vector = document.vector.has_value();
    for (const Frame& frame : document.frames) {
        info.frames.push_back({frame.image.width(), frame.image.height(), frame.x, frame.y,
                               frame.duration, frame.image.format(),
                               frame.image.format().alpha != AlphaMode::none, frame.cursor_hotspot,
                               frame.color, frame.metadata, frame.blend, frame.disposal});
    }
    Result<void> status = sink.begin(info);
    if (!status) {
        return status;
    }
    for (std::uint32_t index = 0; index < document.frames.size(); ++index) {
        if (stop.stop_requested()) {
            return cancelled_status();
        }
        const Frame& frame = document.frames[index];
        status = sink.begin_frame(index, info.frames[index]);
        if (!status) {
            return status;
        }
        status = sink.write_rows(0, frame.image.height(), frame.image.row_stride(),
                                 frame.image.pixels());
        if (!status) {
            return status;
        }
        status = sink.end_frame(index);
        if (!status) {
            return status;
        }
    }
    return sink.end();
}

CodecRegistry::CodecRegistry() {
    codecs_.push_back(std::make_unique<BmpCodec>());
#if defined(SNOW_IMAGE_HAS_GIF)
    codecs_.push_back(std::make_unique<GifCodec>());
#endif
#if defined(SNOW_IMAGE_HAS_ICON)
    codecs_.push_back(std::make_unique<IconCodec>(false));
    codecs_.push_back(std::make_unique<IconCodec>(true));
#endif
#if defined(SNOW_IMAGE_HAS_XBITMAP)
    codecs_.push_back(std::make_unique<XbmCodec>());
    codecs_.push_back(std::make_unique<XpmCodec>());
#endif
#if defined(SNOW_IMAGE_HAS_SVG)
    codecs_.push_back(std::make_unique<SvgCodec>(false));
    codecs_.push_back(std::make_unique<SvgCodec>(true));
#endif
#if defined(SNOW_IMAGE_HAS_HEIF)
    codecs_.push_back(std::make_unique<HeifCodec>(Format::heif));
    codecs_.push_back(std::make_unique<HeifCodec>(Format::avif));
#endif
#if defined(SNOW_IMAGE_HAS_JXL)
    codecs_.push_back(std::make_unique<JxlCodec>());
#endif
#if defined(SNOW_IMAGE_HAS_EXR)
    codecs_.push_back(std::make_unique<ExrCodec>());
#endif
#if defined(SNOW_IMAGE_HAS_JPEG)
    codecs_.push_back(std::make_unique<JpegCodec>());
#endif
#if defined(SNOW_IMAGE_HAS_PNG)
    codecs_.push_back(std::make_unique<PngCodec>());
#endif
#if defined(SNOW_IMAGE_HAS_WEBP)
    codecs_.push_back(std::make_unique<WebpCodec>());
#endif
#if defined(SNOW_IMAGE_HAS_TIFF)
    codecs_.push_back(std::make_unique<TiffCodec>());
#endif
    codecs_.push_back(std::make_unique<PnmCodec>(Format::pbm));
    codecs_.push_back(std::make_unique<PnmCodec>(Format::pgm));
    codecs_.push_back(std::make_unique<PnmCodec>(Format::ppm));
    encoders_.reserve(codecs_.size());
    for (const auto& codec : codecs_) {
        if (codec->can_encode())
            encoders_.push_back({codec.get(), describe_encoder(codec->format())});
    }
}

Result<const Codec*> CodecRegistry::detect(const Input& input, std::stop_token stop) const {
    if (!input.source) {
        return Status::error(ErrorCode::invalid_argument, "Input has no byte source.");
    }
    if (stop.stop_requested()) {
        return cancelled_status();
    }
    Result<std::uint64_t> input_size = input.source->size();
    if (!input_size) {
        return input_size.error();
    }
    constexpr std::size_t kProbeBytes = 64U * 1024U;
    const std::size_t header_size =
        static_cast<std::size_t>(std::min<std::uint64_t>(input_size.value(), kProbeBytes));
    std::vector<std::byte> header;
    try {
        header.resize(header_size);
    } catch (const std::bad_alloc&) {
        return Status::error(ErrorCode::out_of_memory,
                             "Could not allocate the format probe buffer.");
    }
    if (!header.empty()) {
        Result<std::size_t> read = input.source->read_at(0, header);
        if (!read) {
            return read.error();
        }
        header.resize(read.value());
    }

    const auto hint = format_from_extension(input.name_hint);
    int best_score = 0;
    const Codec* best = nullptr;
    for (const auto& codec : codecs_) {
        const int score = codec->probe(header, hint);
        if (score > best_score) {
            best_score = score;
            best = codec.get();
        }
    }
    if (!best) {
        return Status::error(ErrorCode::unsupported_format,
                             "No registered codec recognized the input.");
    }
    return best;
}

const CodecRegistry::Encoder* CodecRegistry::encoder(Format format) const noexcept {
    for (const auto& encoder : encoders_) {
        if (encoder.info.format == format)
            return &encoder;
    }
    return nullptr;
}

Status cancelled_status() {
    return Status::error(ErrorCode::cancelled, "Image operation was cancelled.");
}

Result<void> validate_dimensions(std::uint32_t width, std::uint32_t height,
                                 const DecodeLimits& limits) {
    if (width == 0 || height == 0) {
        return Status::error(ErrorCode::corrupt_data, "Image dimensions are zero.");
    }
    if (width > limits.maximum_width || height > limits.maximum_height ||
        static_cast<std::uint64_t>(width) * height > limits.maximum_pixels) {
        return Status::error(ErrorCode::limit_exceeded,
                             "Image dimensions exceed the configured decode limits.");
    }
    return {};
}

} // namespace snow::image::internal
