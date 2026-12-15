#include "previewrenderer.h"
#include "snow_shot/presentation/screenshotimagerendering.h"
#include "snow_shot/storage/pinnedwindowplacement.h"
#include "../pinned/screenshotpinnedgeometrymapping.h"
#include "../pinned/screenshotpinnedresizegeometry.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace {
namespace resize_geometry = screenshot_pinned_resize_geometry;
constexpr qint64 kMaximumFormulaPixels = 16'000'000;
// Bound a single premultiplied ARGB frame to 256 MiB. Larger original
// images use a viewport into the requested zoom level.
constexpr qint64 kMaximumImagePixels = 64LL * 1024 * 1024;
constexpr int kRasterExtentLimit = 32768;

bool finiteRect(const QRectF& rect) {
    return rect.isValid() && !rect.isEmpty() && std::isfinite(rect.x()) &&
           std::isfinite(rect.y()) && std::isfinite(rect.width()) && std::isfinite(rect.height()) &&
           std::isfinite(rect.x() + rect.width()) && std::isfinite(rect.y() + rect.height());
}

QRect alignPreview(QRect target, Qt::Edge side, const QRect& result, const QRect& work) {
    if (side == Qt::TopEdge) {
        if (target.width() <= work.width())
            target.moveLeft(
                std::clamp(result.left(), work.left(), work.right() - target.width() + 1));
    } else if (target.height() <= work.height()) {
        target.moveTop(std::clamp(result.top(), work.top(), work.bottom() - target.height() + 1));
    }
    return target;
}

bool fits(const QSize& size, qreal density, qint64 limit) {
    if (size.isEmpty() || !std::isfinite(density) || density <= 0)
        return false;
    const QSizeF pixels = QSizeF(size) * density;
    if (pixels.width() >= kRasterExtentLimit - 0.5 || pixels.height() >= kRasterExtentLimit - 0.5)
        return false;
    return qint64(std::max(1, qRound(pixels.width()))) * std::max(1, qRound(pixels.height())) <=
           limit;
}
} // namespace

bool ScreenshotOriginalImagePreviewState::isValid() const {
    if (!resultRect.isValid() || (!formula() && image.isNull()))
        return false;
    const QRect source = sourcePixels();
    return source.isValid() ? image.rect().contains(source) : finiteRect(imageRectInViewport);
}

bool ScreenshotOriginalImagePreviewState::setSourceRegion(const QRectF& imageCanvas,
                                                          const QRectF& visibleCanvas,
                                                          Qt::TransformationMode upscaling) {
    if (image.isNull() || !finiteRect(imageCanvas) || !finiteRect(visibleCanvas))
        return false;
    const QRectF visible = imageCanvas.intersected(visibleCanvas);
    if (visible.isEmpty())
        return false;
    const QRectF local = visible.translated(-imageCanvas.topLeft());
    const auto mapping = QTransform::fromScale(image.width() / imageCanvas.width(),
                                               image.height() / imageCanvas.height());
    const QRect pixels = ScreenshotPinnedGeometryMapping::roundedDeviceRect(mapping.mapRect(local))
                             .intersected(image.rect());
    if (pixels.isEmpty())
        return false;
    content = OriginalImageContent{pixels, upscaling};
    imageRectInViewport = {};
    return true;
}

ScreenshotOriginalImagePreviewWindow::Placement
ScreenshotOriginalImagePreviewWindow::placement(const QRect& result, const QRect& workArea, int gap,
                                                bool preferLeft, QSize desiredSize) {
    if (desiredSize.isEmpty())
        desiredSize = result.size();
    if (!result.isValid() || result.isEmpty())
        return {};
    gap = std::max(0, gap);
    if (!workArea.isValid() || workArea.isEmpty())
        return {QRect(result.x() - desiredSize.width() - gap, result.y(), desiredSize.width(),
                      desiredSize.height()),
                1.0};
    const QRectF work(workArea);
    const qreal leftEdge = std::clamp(qreal(result.x()) - gap, work.left(), work.right());
    const qreal topEdge = std::clamp(qreal(result.y()) - gap, work.top(), work.bottom());
    const qreal rightEdge =
        std::clamp(qreal(result.x()) + result.width() + gap, work.left(), work.right());
    const std::array<QSizeF, 3> available = {QSizeF(leftEdge - work.left(), work.height()),
                                             QSizeF(work.width(), topEdge - work.top()),
                                             QSizeF(work.right() - rightEdge, work.height())};
    std::size_t direction = 0;
    qreal fittingScale = 0;
    constexpr qreal minimumFittingScale = 0.5;
    for (std::size_t index = 0; index < available.size(); ++index) {
        const qreal scale =
            std::max(qreal(0), std::min({qreal(1), available[index].width() / desiredSize.width(),
                                         available[index].height() / desiredSize.height()}));
        if (scale > fittingScale) {
            fittingScale = scale;
            direction = index;
        }
        if (preferLeft && index == 0 && fittingScale >= minimumFittingScale)
            break;
    }
    const qreal scale = fittingScale >= minimumFittingScale ? fittingScale : 1.0;
    const QSize size = resize_geometry::scaledSize(desiredSize, scale);
    constexpr std::array sides{Qt::LeftEdge, Qt::TopEdge, Qt::RightEdge};
    const auto side = sides[direction];
    const bool fits = fittingScale >= minimumFittingScale;
    QRect target(result.topLeft(), size);
    if (side == Qt::LeftEdge)
        target.moveRight((fits ? qRound(leftEdge) : result.left() - gap) - 1);
    else if (side == Qt::TopEdge)
        target.moveBottom((fits ? qRound(topEdge) : result.top() - gap) - 1);
    else
        target.moveLeft(fits ? qRound(rightEdge) : result.right() + gap + 1);
    return {alignPreview(target, side, result, workArea), scale};
}

ScreenshotOriginalImagePreviewWindow::Placement
ScreenshotOriginalImagePreviewWindow::PlacementInputs::automatic() const {
    return placement(result, workArea, gap, preferLeft, baseline);
}

namespace snow_shot::presentation {

bool previewFitsRaster(const QSize& extent, qreal pixelsPerUnit) {
    return fits(extent, pixelsPerUnit, kMaximumImagePixels);
}

std::optional<PreviewRenderPlan> previewRenderPlan(const ScreenshotOriginalImagePreviewState& state,
                                                   const QRect& target, const QRect& client,
                                                   qreal scale, qreal dpr, bool physical,
                                                   const QFont& font) {
    const qreal density = physical ? 1.0 : dpr;
    const auto* formula = state.formula();
    if (!state.isValid() || !target.contains(client) || !std::isfinite(dpr) || dpr <= 0 ||
        !std::isfinite(scale) || scale <= 0 ||
        !fits(client.size(), density, formula ? kMaximumFormulaPixels : kMaximumImagePixels))
        return std::nullopt;

    PreviewRenderPlan plan;
    plan.sourceKey = state.image.cacheKey();
    plan.pixelSize = (QSizeF(client.size()) * density).toSize().expandedTo(QSize(1, 1));
    const QRect slice = state.sourcePixels();
    if (slice.isValid()) {
        plan.destinationPixels = QRectF(QPointF(), QSizeF(plan.pixelSize));
        if (target != client) {
            // Keep the full slice mapped into client coordinates. The painter clips the
            // output so bilinear filtering can sample neighbors beyond the client edges.
            plan.destinationPixels = QRectF(QPointF(target.topLeft() - client.topLeft()) * density,
                                            QSizeF(target.size()) * density);
        } else if (storage::kPinnedGeometryUnits == storage::PinnedGeometryUnits::PhysicalPixels &&
                   !physical && qFuzzyCompare(scale, qreal(1)) &&
                   client.size() ==
                       ScreenshotPinnedGeometryMapping::coveringLogicalSize(slice.size(), dpr)) {
            // The spare column/row of an integer covering widget stays transparent.
            plan.destinationPixels.setSize(slice.size());
        }
    } else {
        const qreal projection = scale * density;
        plan.destinationPixels = QRectF(state.imageRectInViewport.topLeft() * projection +
                                            QPointF(target.topLeft() - client.topLeft()) * density,
                                        state.imageRectInViewport.size() * projection);
    }
    if (!finiteRect(plan.destinationPixels))
        return std::nullopt;

    if (formula) {
        auto& layer = plan.layer.emplace<PreviewRenderPlan::Formula>();
        layer.content = *formula;
        if (!formula->status.isEmpty()) {
            layer.statusDpr = dpr;
            layer.statusFont = font;
            layer.statusFont->setPixelSize(std::max(1, qRound(12 * dpr)));
        }
    } else {
        auto& layer = std::get<PreviewRenderPlan::Image>(plan.layer);
        layer.sourcePixels = slice.isValid() ? slice : state.image.rect();
        layer.linear = pinnedImageUsesLinearFiltering(
            layer.sourcePixels.size().toSize(), plan.destinationPixels.size(),
            std::get<OriginalImageContent>(state.content).upscaling);
    }
    return plan;
}
} // namespace snow_shot::presentation
