#include "snow/image/raster.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace snow::image {
namespace {

Status invalid(const char* message) {
    return Status::error(ErrorCode::invalid_argument, message);
}

Result<void> validate_color(const ColorEncoding& color) {
    if (color.primaries > ColorPrimaries::custom || color.transfer > TransferFunction::hlg ||
        color.dynamic_range > DynamicRange::high || !std::isfinite(color.source_peak_nits) ||
        !std::isfinite(color.diffuse_white_nits))
        return invalid("Raster color metadata is invalid.");
    if (color.mastering_primaries_and_white &&
        !std::all_of(color.mastering_primaries_and_white->begin(),
                     color.mastering_primaries_and_white->end(),
                     [](float value) { return std::isfinite(value); }))
        return invalid("Raster mastering-display metadata is invalid.");
    return {};
}

Result<void> validate_metadata(const Metadata& metadata) {
    if (metadata.orientation < Orientation::identity ||
        metadata.orientation > Orientation::rotate_270)
        return invalid("Raster orientation metadata is invalid.");
    const auto valid_dpi = [](const std::optional<double>& dpi) {
        return !dpi || (std::isfinite(*dpi) && *dpi > 0.0);
    };
    if (!valid_dpi(metadata.horizontal_dpi) || !valid_dpi(metadata.vertical_dpi))
        return invalid("Raster resolution metadata is invalid.");
    return {};
}

} // namespace

Result<std::size_t> RasterDescriptor::row_bytes() const {
    auto bytes = format.bytes_per_pixel();
    if (!bytes)
        return bytes.error();
    if (width > std::numeric_limits<std::size_t>::max() / bytes.value())
        return Status::error(ErrorCode::limit_exceeded, "Raster row size overflows.");
    return width * bytes.value();
}

Result<void> RasterDescriptor::validate() const {
    if (width == 0 || height == 0)
        return invalid("Raster dimensions must be non-zero.");
    auto row = row_bytes();
    if (!row)
        return row.error();
    auto status = validate_metadata(metadata);
    if (!status)
        return status;
    return validate_color(color);
}

} // namespace snow::image
