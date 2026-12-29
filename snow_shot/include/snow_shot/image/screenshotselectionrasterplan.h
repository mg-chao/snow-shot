// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/image/imageframe.h"
#include "snow_shot/image/screenshotresultcompositor.h"
#include <utility>

// The image already contains its effects. Retain their outline independently.
[[nodiscard]] inline snow_shot::ImageFrame
screenshotSelectionBorderAppearance(const QSize& contentSize, const ScreenshotResultStyle& style) {
    auto normalized = ScreenshotResultCompositor::normalizedStyle(style);
    const auto layout = ScreenshotResultCompositor::layoutForContent(contentSize, normalized);
    // Stored outlines are relative to the content in raster pixels. Bake any
    // region scale and its corner rounding together, just as the compositor does.
    if (normalized.region && !qFuzzyCompare(normalized.regionScale, 1.0)) {
        const auto path = screenshotSelectionPath(QRectF(QPointF(), contentSize), normalized.region,
                                                  normalized.cornerRadius, normalized.regionScale);
        normalized.region = ScreenshotRegionGeometry::fromPath(path, ScreenshotRegionType::Curve);
        normalized.cornerRadius = 0;
    }
    return {layout.outputRect.size(),
            QRectF(layout.contentRect),
            static_cast<qreal>(normalized.cornerRadius),
            normalized.borderType == ScreenshotSelectionBorderType::Shadow &&
                normalized.shadowWidth > 0,
            normalized.region,
            normalized.borderType == ScreenshotSelectionBorderType::Border &&
                normalized.borderWidth > 0};
}

// Resolve compaction on the render grid. Distinct bands can merge when
// rounded on a different grid, even with the same logical placement.
struct ScreenshotSelectionRasterPlan {
    QSize pixelSize;
    ScreenshotResultStyle outputStyle;
    std::shared_ptr<const ScreenshotLayoutCompactionPlan> layout;

    ScreenshotSelectionRasterPlan(const QSize& size, qreal scale,
                                  const ScreenshotResultStyle& style,
                                  std::shared_ptr<const ScreenshotLayoutCompactionPlan> plan)
        : pixelSize(size), outputStyle(ScreenshotResultCompositor::scaledStyle(style, scale)),
          layout(std::move(plan)) {
        if (layout && layout->isValid() && layout->changed)
            outputStyle = compactedScreenshotResultStyle(outputStyle, *layout);
    }

    static ScreenshotSelectionRasterPlan make(const QSize& size, qreal scale,
                                              const ScreenshotResultStyle& style,
                                              ScreenshotLayoutCompaction compaction) {
        return {
            size, scale, style,
            ScreenshotResultCompositor::layoutCompactionForContent(size, style, compaction, scale)};
    }
    [[nodiscard]] QSize contentSize() const {
        return layout ? layout->outputSize : pixelSize;
    }
    [[nodiscard]] snow_shot::ImageFrame frame() const {
        if (pixelSize.isEmpty() || (layout && !layout->isValid()))
            return {};
        return screenshotSelectionBorderAppearance(contentSize(), outputStyle);
    }
    static constexpr qint64 maximumRasterPixels = 100000000;

    [[nodiscard]] bool isValid() const {
        if (pixelSize.isEmpty() || (layout && !layout->isValid()))
            return false;
        const auto result =
            ScreenshotResultCompositor::layoutForContent(contentSize(), outputStyle);
        return result.isValid() && qint64(result.outputRect.width()) * result.outputRect.height() <=
                                       maximumRasterPixels;
    }
};
