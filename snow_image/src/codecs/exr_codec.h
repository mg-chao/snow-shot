#pragma once

#include "codec_registry.h"

namespace snow::image::internal {

class ExrCodec final : public Codec {
  public:
    [[nodiscard]] Format format() const noexcept override {
        return Format::exr;
    }
    [[nodiscard]] int probe(std::span<const std::byte> header, Format hint) const noexcept override;
    [[nodiscard]] Result<DocumentInfo> inspect(const Input& input, const DecodeOptions& options,
                                               std::stop_token stop) const override;
    [[nodiscard]] Result<Document> decode(const Input& input, const DecodeOptions& options,
                                          std::stop_token stop) const override;
    [[nodiscard]] Result<EncodedArtifactReceipt>
    encode_to_sink(const Document& document, const Output& output, const EncodeOptions& options,
                   std::stop_token stop) const override;
};

} // namespace snow::image::internal
