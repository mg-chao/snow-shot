#pragma once

#include "snow/image/codec.h"
#include "snow/image/animation.h"
#include "snow/image/raster.h"

#include <memory>
#include <stop_token>

namespace snow::image {

namespace internal {
class CodecRegistry;
}

class Service final {
  public:
    Service();
    ~Service();
    Service(Service&&) noexcept;
    Service& operator=(Service&&) noexcept;
    Service(const Service&) = delete;
    Service& operator=(const Service&) = delete;

    [[nodiscard]] const EncoderInfo* encoder_info(Format format) const noexcept;
    [[nodiscard]] Result<AnimationDecodeSession>
    open_animation_decoder(const Input& input, const DecodeOptions& options = {},
                           std::stop_token stop = {},
                           const AnimationCancellationCheck& cancelled = {},
                           const AnimationAdmissionCheck& admit = {}) const;
    [[nodiscard]] Result<DocumentInfo>
    inspect(const Input& input, const DecodeOptions& options = {}, std::stop_token stop = {}) const;
    [[nodiscard]] Result<Document> decode(const Input& input, const DecodeOptions& options = {},
                                          std::stop_token stop = {}) const;
    [[nodiscard]] Result<void> decode_to_sink(const Input& input, PixelSink& sink,
                                              const DecodeOptions& options = {},
                                              std::stop_token stop = {}) const;
    [[nodiscard]] Result<EncodeResult> encode(const RasterSource& source, const Output& output,
                                              const EncodeOptions& options,
                                              std::stop_token stop = {}) const;
    [[nodiscard]] Result<EncodeResult> encode(const Document& document, const Output& output,
                                              const EncodeOptions& options,
                                              std::stop_token stop = {}) const;

  private:
    std::unique_ptr<internal::CodecRegistry> registry_;
};

} // namespace snow::image
