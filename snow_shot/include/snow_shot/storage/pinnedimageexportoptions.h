// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace snow_shot::storage {

struct PinnedImageExportOptions final {
    bool ignoreOpacity = false;
    bool ignoreScale = false;
    bool ignoreTransform = false;
};

[[nodiscard]] PinnedImageExportOptions pinnedImageExportOptions();

} // namespace snow_shot::storage
