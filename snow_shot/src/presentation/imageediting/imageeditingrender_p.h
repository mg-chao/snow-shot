// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/imageeditingdocument.h"

namespace snow_shot::presentation {
// Freeze one source-resolution composition and the shape and cost of its
// final output. Both export and destructive rasterization execute this plan.
struct ImageEditingRenderPlan {
    using Cancelled = std::function<bool()>;
    std::function<QImage(const Cancelled&)> render;
    std::optional<ScreenshotClipboardAppearance> appearance;
    QSize size;
    // The shared raster retains outputBytes. workingBytes is the peak of
    // the composition and rotation stages, excluding pre-existing inputs.
    qint64 outputBytes = 0;
    qint64 workingBytes = 0;
    bool sharesInput = false;

    static ImageEditingRenderPlan make(const ImageEditingSource& source,
                                       ImageEditingError* error = nullptr);
    ScreenshotExportSource exportSource() &&;
    QImage rasterize(const Cancelled& cancelled) const;
};
} // namespace snow_shot::presentation
