#pragma once

#include "codec_registry.h"

namespace snow::image::internal {

class XbmCodec final : public Codec {
  public:
    [[nodiscard]] Format format() const noexcept override {
        return Format::xbm;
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

class XpmCodec final : public Codec {
  public:
    [[nodiscard]] Format format() const noexcept override {
        return Format::xpm;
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
