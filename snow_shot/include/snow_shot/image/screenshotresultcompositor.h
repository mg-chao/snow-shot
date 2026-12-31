#ifndef SNOW_SHOT_IMAGE_SCREENSHOTRESULTCOMPOSITOR_H
#define SNOW_SHOT_IMAGE_SCREENSHOTRESULTCOMPOSITOR_H

#include "snow_shot/image/screenshotlayoutcompaction.h"

#include "snow_shot/image/screenshotselectionbordertype.h"
#include "snow_shot/image/screenshotselectioneffect.h"

#include <QColor>
#include <QImage>
#include <QMargins>
#include <QRect>
#include <QRectF>
#include <QSize>
#include "snow_shot/image/screenshotregiongeometry.h"
#include <QPainterPath>
#include <optional>

class QPainter;

// Live selections know about independently created regions even when their
// outlines meet. Restored selections only have the combined geometry.
[[nodiscard]] inline bool
screenshotSelectionBackgroundAvailable(int effectWidth, std::optional<bool> multipleRegions,
                                       const std::optional<ScreenshotRegionGeometry>& region) {
    if (effectWidth > 0)
        return true;
    if (multipleRegions)
        return *multipleRegions;
    return region && screenshot_layout_compaction::hasMultipleComponents(*region);
}

struct ScreenshotResultStyle {
    // Lengths use the destination coordinate system: canvas units for a live
    // surface, output pixels after scaledStyle(). UI limits belong to the
    // selection model and persisted input, never to rendering normalization.
    int cornerRadius = 0;
    int shadowWidth = 0;
    QColor shadowColor = QColor(0x33, 0x33, 0x33);
    // Immutable source geometry, relative to the content origin. regionScale
    // maps that geometry into the same destination units as the effect lengths.
    std::optional<ScreenshotRegionGeometry> region = std::nullopt;
    qreal regionScale = 1.0;
    int backgroundOpacityPercent = 0;
    ScreenshotSelectionBorderType borderType = ScreenshotSelectionBorderType::Shadow;
    int borderWidth = 0;
    QColor borderColor = QColor(Qt::white);
    int backgroundBlurPercent = 0;
    QPoint shadowOffset = {};
    QPoint borderOffset = {};
    std::optional<bool> multipleRegions = std::nullopt;

    [[nodiscard]] QPoint effectOffset() const {
        return borderType == ScreenshotSelectionBorderType::Border ? borderOffset : shadowOffset;
    }

    [[nodiscard]] int effectWidth() const {
        return borderType == ScreenshotSelectionBorderType::Border ? borderWidth : shadowWidth;
    }
    [[nodiscard]] QColor effectColor() const {
        return borderType == ScreenshotSelectionBorderType::Border ? borderColor : shadowColor;
    }

    [[nodiscard]] bool requiresComposition() const {
        return region || cornerRadius > 0 || effectWidth() > 0;
    }

    // Multiple editable regions can merge into a plain rectangle. Its foreground
    // covers the entire result, including deliberately transparent source pixels.
    [[nodiscard]] bool shouldRenderBackground() const {
        return backgroundOpacityPercent > 0 && requiresComposition() &&
               screenshotSelectionBackgroundAvailable(effectWidth(), multipleRegions, region);
    }
};

struct ScreenshotResultLayout {
    QRect contentRect;
    QRect outputRect;
    QMargins effectInsets;
    qreal devicePixelRatio = 1.0;
    int effectWidth = 0;
    QPoint effectOffset = {};

    [[nodiscard]] bool isValid() const {
        return contentRect.isValid() && !contentRect.isEmpty() && outputRect.isValid() &&
               !outputRect.isEmpty() && outputRect.contains(contentRect);
    }
};

[[nodiscard]] QPainterPath screenshotRegionPath(const ScreenshotRegionGeometry& region,
                                                qreal radius = 0.0);

// Bounds and radius are in destination units; region geometry is relative to the
// content origin and is mapped by regionScale. Shared by masking and decoration.
[[nodiscard]] QPainterPath
screenshotSelectionPath(const QRectF& contentBounds,
                        const std::optional<ScreenshotRegionGeometry>& region, qreal cornerRadius,
                        qreal regionScale = 1.0);

class ScreenshotResultCompositor final {
  public:
    // Normalize rendering values without applying canvas-unit editor limits.
    [[nodiscard]] static ScreenshotResultStyle normalizedStyle(const ScreenshotResultStyle& style);
    // Convert all lengths and geometry once. Callers supply a positive finite
    // scale from their validated source/output geometry.
    [[nodiscard]] static ScreenshotResultStyle scaledStyle(const ScreenshotResultStyle& style,
                                                           qreal scale);
    // Resolve the active effect once here so every output reserves the same
    // spacing between components, regardless of inactive shadow/border settings.
    [[nodiscard]] static std::shared_ptr<const ScreenshotLayoutCompactionPlan>
    layoutCompactionForContent(const QSize& contentPixelSize, const ScreenshotResultStyle& style,
                               ScreenshotLayoutCompaction options, qreal scale = 1.0);
    [[nodiscard]] static ScreenshotResultLayout layoutForContent(const QSize& contentPixelSize,
                                                                 const ScreenshotResultStyle& style,
                                                                 qreal devicePixelRatio = 1.0);
    [[nodiscard]] static QImage normalizeImage(const QImage& image);
    // Prepare an output-aligned, premultiplied background for destination-over
    // painting. Geometric coverage keeps translucent selected pixels unchanged.
    // Preview surfaces use the same operation as exports before adding checkerboard.
    [[nodiscard]] static QImage maskBackgroundForSelection(QImage background, const QImage& content,
                                                           const QPainterPath& selectionPath,
                                                           const QPoint& contentOffset = {});
    // Background uses output pixel coordinates, including effect padding, and contains
    // capture pixels only. Its opacity is applied beneath the masked content and shadow.
    [[nodiscard]] static QImage compose(const QImage& content, const ScreenshotResultStyle& style,
                                        qreal devicePixelRatio = 1.0, qreal outputOpacity = 1.0,
                                        const QImage& background = {});
    // Isolate a single raster operation from any session caches on the calling thread.
    [[nodiscard]] static QImage composeOnce(const QImage& content,
                                            const ScreenshotResultStyle& style);
    // Compose only a pixel viewport of the DPR-1 result, preserving the full content origin,
    // rounded geometry, shadow tile phase and transparent padding outside the result bounds.
    [[nodiscard]] static QImage composeViewport(const QImage& content,
                                                const ScreenshotResultStyle& style,
                                                const QRect& viewport, qreal outputOpacity = 1.0);
    // Includes complete corner and border curves where clipping would change pixel coverage.
    // content is an unscaled tile of the full content raster at contentOffset.
    [[nodiscard]] static QImage composeViewport(const QImage& content, const QSize& fullContentSize,
                                                QPoint contentOffset,
                                                const ScreenshotResultStyle& style,
                                                const QRect& viewport, qreal outputOpacity = 1.0);

    [[nodiscard]] static QRect viewportRenderRect(const QSize& contentPixelSize,
                                                  const ScreenshotResultStyle& style,
                                                  const QRect& viewport);

    // Paint color over the viewport outside the selection, preserving its fill rule
    // and curves. Honors the caller's transform, clip and opacity and restores state.
    // Winding coverage uses bounded physical-pixel tiles; parity paths need no raster buffer.
    static void fillOutsideSelection(QPainter& painter, const QRectF& viewportBounds,
                                     const QPainterPath& selectionPath, const QColor& color);

    // Erase pixels outside the given path, preserving its fill rule and curves.
    static void maskLiveSurface(QPainter& painter, const QRectF& viewportBounds,
                                const QPainterPath& selectionPath);

    // Native pixel extents and widget extents can round independently.
    static void clearOutsideImage(QPainter& painter, const QRectF& viewportBounds,
                                  const QRectF& imageBounds);
};

// The compaction plan operates on pixels; bake the original mask before moving
// it so newly touching regions do not lose their individually rounded corners.
inline ScreenshotResultStyle
compactedScreenshotResultStyle(const ScreenshotResultStyle& style,
                               const ScreenshotLayoutCompactionPlan& plan) {
    if (!plan.changed || !style.region)
        return style;
    auto result = ScreenshotResultCompositor::normalizedStyle(style);
    // A changed layout moved separate bands, even if they now touch.
    result.multipleRegions = true;
    const qreal scale = result.regionScale;
    const auto mask = screenshotSelectionPath(QRectF(QPointF(), plan.sourceSize), result.region,
                                              result.cornerRadius, scale);
    result.region =
        ScreenshotRegionGeometry::fromPath(plan.mapPath(mask), ScreenshotRegionType::Curve);
    result.regionScale = 1.0;
    result.cornerRadius = 0;
    return result;
}

#endif // SNOW_SHOT_IMAGE_SCREENSHOTRESULTCOMPOSITOR_H
