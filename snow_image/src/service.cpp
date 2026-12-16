#include "snow/image/service.h"

#include "codec_registry.h"

#include <algorithm>
#include <new>

namespace snow::image {
namespace {

bool supported_jpeg_sampling(ChromaSubsampling sampling) {
    return sampling == ChromaSubsampling::yuv444 || sampling == ChromaSubsampling::yuv422 ||
           sampling == ChromaSubsampling::yuv420;
}

Result<void> validate_encoder_limits(const EncoderInfo& encoder, const Document& document) {
    if (internal::first_frame_only(encoder.format) && !document.frames.empty()) {
        const Image& image = document.frames.front().image;
        if (!encoder.limits.supports_dimensions(image.width(), image.height()))
            return Status::error(ErrorCode::limit_exceeded,
                                 "Image dimensions exceed the selected encoder limits.");
        return {};
    }
    if (!encoder.limits.supports_dimensions(document.canvas_width, document.canvas_height) ||
        document.frames.size() > encoder.limits.maximum_frames)
        return Status::error(ErrorCode::limit_exceeded,
                             "Image dimensions or frame count exceed the selected encoder limits.");
    for (const Frame& frame : document.frames) {
        if (!encoder.limits.supports_dimensions(frame.image.width(), frame.image.height()))
            return Status::error(ErrorCode::limit_exceeded,
                                 "A frame exceeds the selected encoder dimension limits.");
    }
    return {};
}

} // namespace

Result<EncodeOptions> normalize_encode_options(const EncoderInfo& encoder,
                                               const EncodeOptions& options) {
    if (encoder.format == Format::unknown) {
        return Status::error(ErrorCode::invalid_argument,
                             "Cannot normalize options for an unknown encoder.");
    }
    EncodeOptions normalized = options;
    normalized.format = encoder.format;
    const auto normalize_range = [](int value, const EncoderOptionRange& range) {
        return std::clamp(value, range.minimum, range.maximum);
    };
    normalized.quality = has_feature(encoder.features, EncoderFeature::quality)
                             ? normalize_range(options.quality, encoder.quality)
                             : 0;
    normalized.effort = has_feature(encoder.features, EncoderFeature::effort)
                            ? normalize_range(options.effort, encoder.effort)
                            : 0;
    normalized.lossless_effort =
        has_feature(encoder.features, EncoderFeature::lossless)
            ? normalize_range(options.lossless_effort, encoder.lossless_effort)
            : 0;
    normalized.compression_level =
        has_feature(encoder.features, EncoderFeature::compression_level)
            ? normalize_range(options.compression_level, encoder.compression_level)
            : 0;
    normalized.lossless =
        has_feature(encoder.features, EncoderFeature::lossless) && options.lossless;
    normalized.progressive =
        has_feature(encoder.features, EncoderFeature::progressive) && options.progressive;
    normalized.interlaced =
        has_feature(encoder.features, EncoderFeature::interlaced) && options.interlaced;
    normalized.preserve_metadata =
        has_feature(encoder.features, EncoderFeature::metadata) && options.preserve_metadata;
    if (encoder.format == Format::webp) {
        if (normalized.lossless) {
            normalized.quality = 0;
            normalized.effort = 0;
        } else {
            normalized.lossless_effort = 0;
        }
    }
    if (!has_feature(encoder.features, EncoderFeature::chroma_subsampling)) {
        normalized.chroma_subsampling.reset();
    } else if (normalized.chroma_subsampling &&
               !supported_jpeg_sampling(*normalized.chroma_subsampling)) {
        return Status::error(ErrorCode::invalid_argument,
                             "JPEG chroma subsampling must be Auto, 4:4:4, 4:2:2, or 4:2:0.");
    }
    return normalized;
}

Result<ChromaSubsampling> resolve_jpeg_chroma_subsampling(const EncodeOptions& normalized_options,
                                                          bool grayscale) {
    if (grayscale)
        return ChromaSubsampling::none;
    if (normalized_options.chroma_subsampling) {
        if (!supported_jpeg_sampling(*normalized_options.chroma_subsampling)) {
            return Status::error(ErrorCode::invalid_argument,
                                 "JPEG chroma subsampling must be Auto, 4:4:4, 4:2:2, or 4:2:0.");
        }
        return *normalized_options.chroma_subsampling;
    }
    if (normalized_options.quality >= 90)
        return ChromaSubsampling::yuv444;
    if (normalized_options.quality >= 80)
        return ChromaSubsampling::yuv422;
    return ChromaSubsampling::yuv420;
}

Service::Service() : registry_(std::make_unique<internal::CodecRegistry>()) {}
Service::~Service() = default;
Service::Service(Service&&) noexcept = default;
Service& Service::operator=(Service&&) noexcept = default;

const EncoderInfo* Service::encoder_info(Format format) const noexcept {
    const auto* encoder = registry_->encoder(format);
    return encoder ? &encoder->info : nullptr;
}

Result<DocumentInfo> Service::inspect(const Input& input, const DecodeOptions& options,
                                      std::stop_token stop) const {
    try {
        auto codec = registry_->detect(input, stop);
        if (!codec)
            return codec.error();
        return codec.value()->inspect(input, options, stop);
    } catch (const std::bad_alloc&) {
        return Status::error(ErrorCode::out_of_memory, "Image inspection ran out of memory.");
    } catch (...) {
        return Status::error(ErrorCode::internal_error, "Image inspection failed unexpectedly.");
    }
}

Result<Document> Service::decode(const Input& input, const DecodeOptions& options,
                                 std::stop_token stop) const {
    try {
        auto codec = registry_->detect(input, stop);
        if (!codec)
            return codec.error();
        return codec.value()->decode(input, options, stop);
    } catch (const std::bad_alloc&) {
        return Status::error(ErrorCode::out_of_memory, "Image decoding ran out of memory.");
    } catch (...) {
        return Status::error(ErrorCode::internal_error, "Image decoding failed unexpectedly.");
    }
}

Result<void> Service::decode_to_sink(const Input& input, PixelSink& sink,
                                     const DecodeOptions& options, std::stop_token stop) const {
    try {
        auto codec = registry_->detect(input, stop);
        if (!codec)
            return codec.error();
        return codec.value()->decode_to_sink(input, sink, options, stop);
    } catch (const std::bad_alloc&) {
        return Status::error(ErrorCode::out_of_memory, "Streamed decoding ran out of memory.");
    } catch (...) {
        return Status::error(ErrorCode::internal_error, "Streamed decoding failed unexpectedly.");
    }
}

Result<EncodeResult> Service::encode(const RasterSource& source, const Output& output,
                                     const EncodeOptions& options, std::stop_token stop) const {
    try {
        Result<void> descriptor_status = source.descriptor().validate();
        if (!descriptor_status)
            return descriptor_status.error();
        if (!output)
            return Status::error(ErrorCode::invalid_argument, "Output has no byte sink.");
        const Format requested = options.format;
        const auto* encoder = registry_->encoder(requested);
        if (!encoder)
            return Status::error(ErrorCode::codec_unavailable,
                                 "No encoder is available for the requested format.");
        Result<EncodeOptions> normalized = normalize_encode_options(encoder->info, options);
        if (!normalized)
            return normalized.error();
        if (!encoder->info.limits.supports_dimensions(source.descriptor().width,
                                                      source.descriptor().height))
            return Status::error(ErrorCode::limit_exceeded,
                                 "Image dimensions exceed the selected encoder limits.");
        return encoder->codec->encode(source, output, normalized.value(), stop);
    } catch (const std::bad_alloc&) {
        return Status::error(ErrorCode::out_of_memory, "Raster encoding ran out of memory.");
    } catch (...) {
        return Status::error(ErrorCode::internal_error, "Raster encoding failed unexpectedly.");
    }
}

Result<EncodeResult> Service::encode(const Document& document, const Output& output,
                                     const EncodeOptions& options, std::stop_token stop) const {
    try {
        if (!output) {
            return Status::error(ErrorCode::invalid_argument, "Output has no byte sink.");
        }
        const Format requested =
            options.format == Format::unknown ? document.format : options.format;
        const auto* encoder = registry_->encoder(requested);
        if (!encoder) {
            return Status::error(ErrorCode::codec_unavailable,
                                 "No encoder is available for the requested format.");
        }
        Result<EncodeOptions> normalized = normalize_encode_options(encoder->info, options);
        if (!normalized)
            return normalized.error();
        Result<void> limits = validate_encoder_limits(encoder->info, document);
        if (!limits)
            return limits.error();
        return encoder->codec->encode(document, output, normalized.value(), stop);
    } catch (const std::bad_alloc&) {
        return Status::error(ErrorCode::out_of_memory, "Image encoding ran out of memory.");
    } catch (...) {
        return Status::error(ErrorCode::internal_error, "Image encoding failed unexpectedly.");
    }
}

} // namespace snow::image
