// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/imagecropeffect.h"

namespace snow_shot::storage {

class ImageEditingSettings final {
  public:
    [[nodiscard]] ImageCropEffect cropEffect() const;
    // Merge just the fields edited in this window with the latest saved values.
    [[nodiscard]] bool updateCropEffect(const ImageCropEffect& previous,
                                        const ImageCropEffect& current) const;
};

} // namespace snow_shot::storage
