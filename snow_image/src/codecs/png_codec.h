#pragma once

#include "codec_registry.h"

#include <algorithm>
#include <array>

namespace snow::image::internal {

inline bool has_png_signature(std::span<const std::byte> bytes) noexcept {
    static constexpr std::array<std::byte, 8> kPngSignature{
        std::byte{0x89}, std::byte{'P'},  std::byte{'N'},  std::byte{'G'},
        std::byte{0x0D}, std::byte{0x0A}, std::byte{0x1A}, std::byte{0x0A}};

    return bytes.size() >= kPngSignature.size() &&
           std::equal(kPngSignature.begin(), kPngSignature.end(), bytes.begin());
}

class PngCodec final : public Codec {
  public:
    [[nodiscard]] Format format() const noexcept override {
        return Format::png;
    }
    [[nodiscard]] int probe(std::span<const std::byte> header, Format hint) const noexcept override;
    [[nodiscard]] Result<DocumentInfo> inspect(const Input& input, const DecodeOptions& options,
                                               std::stop_token stop) const override;
    [[nodiscard]] Result<Document> decode(const Input& input, const DecodeOptions& options,
                                          std::stop_token stop) const override;
    [[nodiscard]] Result<void> decode_to_sink(const Input& input, PixelSink& sink,
                                              const DecodeOptions& options,
                                              std::stop_token stop) const override;
    [[nodiscard]] Result<EncodedArtifactReceipt>
    encode_to_sink(const Document& document, const Output& output, const EncodeOptions& options,
                   std::stop_token stop) const override;
    [[nodiscard]] Result<EncodedArtifactReceipt>
    encode_raster_to_sink(const RasterSource& source, const Output& output,
                          const EncodeOptions& options, std::stop_token stop) const override;
};

} // namespace snow::image::internal
