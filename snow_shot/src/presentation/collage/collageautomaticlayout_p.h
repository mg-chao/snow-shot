// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/collagedocument.h"

namespace snow_shot::presentation::image_stitching_detail {

// Sizes are transformed source pixels in image order. An empty result exceeds the output budget.
[[nodiscard]] ImageStitchingLayout calculateAutomaticLayout(const QVector<QSize>& sizes,
                                                            const ImageStitchingSettings& settings);

} // namespace snow_shot::presentation::image_stitching_detail
