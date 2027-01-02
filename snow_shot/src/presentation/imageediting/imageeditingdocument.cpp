// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/imageeditingdocument.h"
#include "imagecroppixels_p.h"
#include "imageeditingrender_p.h"
#include "snow_shot/image/imagecontentgeometry.h"
#include "snow_shot/presentation/screenshotcanvastoolstyles.h"
#include "snow_shot/presentation/screenshotselectionpin.h"
#include "snow_draw_qt/snow_canvas_image.h"
#include "snow_shot/presentation/collagedocument.h"
#include "snow_shot/runtime/runtimeactivitytracker.h"
#include <snow/memory/pixel_buffer.h>
#include <QtConcurrentRun>
#include <QPointer>
#include <QSet>
#include <cmath>
#include <cstring>
#include <algorithm>
#include <iterator>
#include <limits>
#include <new>
#include <utility>

namespace snow_shot::presentation {
namespace {
QList<SnowCanvasBaseImageSource>
exteriorSamplingSources(const QList<SnowCanvasBaseImageSource>& sources, const QRectF& bounds) {
    QList<SnowCanvasBaseImageSource> result;
    for (const auto& source : sources) {
        if (source.image.isNull() || source.canvasRect.isEmpty())
            continue;
        const auto coverage = source.coverage.isEmpty()
                                  ? source.canvasRect
                                  : source.canvasRect.intersected(source.coverage);
        const auto overlap = coverage.intersected(bounds);
        if (overlap.isEmpty()) {
            if (!coverage.isEmpty())
                result.append({source.image, source.canvasRect, coverage, source.smartEraseSource});
            continue;
        }
        // Keep only immutable context outside the editable image. In particular, transparent
        // pixels and strips removed by later crops must never reveal the original image below.
        const QRectF pieces[]{
            {coverage.left(), coverage.top(), coverage.width(), overlap.top() - coverage.top()},
            {coverage.left(), overlap.bottom(), coverage.width(),
             coverage.bottom() - overlap.bottom()},
            {coverage.left(), overlap.top(), overlap.left() - coverage.left(), overlap.height()},
            {overlap.right(), overlap.top(), coverage.right() - overlap.right(), overlap.height()}};
        for (const auto& piece : pieces)
            if (!piece.isEmpty())
                result.append({source.image, source.canvasRect, piece, source.smartEraseSource});
    }
    return result;
}

QList<SnowCanvasBaseImageSource> sourcesForImage(const QList<SnowCanvasBaseImageSource>& context,
                                                 const QImage& image, const QRectF& bounds) {
    auto sources = exteriorSamplingSources(context, bounds);
    sources.append({image, bounds, {}});
    return sources;
}

// Releasing the final reference to a large mapped image can take a frame on
// the UI thread. Keep the pixels and their budget reservation together until
// the previous image is no longer used by the document or its canvas.
QFuture<void> releaseReplacedSources(QList<SnowCanvasBaseImageSource> sources) {
    const auto large = [](const SnowCanvasBaseImageSource& source) {
        return source.image.sizeInBytes() >= qsizetype(snow::memory::kMappedPixelBufferMinimum);
    };
    if (std::none_of(sources.cbegin(), sources.cend(), large))
        return {};
    return QtConcurrent::run(
        runtime::trackRuntimeWork([sources = std::move(sources)]() mutable { sources.clear(); }));
}

QImage reorientRaster(const QImage& image, SnowCanvasOrientation axes,
                      const std::function<bool()>& cancelled) {
    const auto size = axes.mapSize(image.size());
    return retainImageStitchingRaster(size, snowCanvasImageStorageBytes(size, image.format()), [&] {
        return snowCanvasReorientImage(image, axes, cancelled);
    });
}

bool reorientSamplingSources(QList<SnowCanvasBaseImageSource>& sources, SnowCanvasOrientation axes,
                             const QTransform& transform, const std::function<bool()>& cancelled) {
    // Exterior coverage may split one donor into four rectangles. Transform its pixels once.
    QHash<qint64, QImage> transformed;
    for (auto& source : sources) {
        if (cancelled && cancelled())
            return false;
        auto& image = transformed[source.image.cacheKey()];
        if (image.isNull()) {
            image = reorientRaster(source.image, axes, cancelled);
            if (image.isNull())
                return false;
        }
        source.image = image;
        source.canvasRect = transform.mapRect(source.canvasRect);
        source.coverage = transform.mapRect(source.coverage);
    }
    return true;
}

QImage copyRetainedPixels(const QImage& image, const ImageStripPlan& plan, QSize size,
                          const std::function<bool()>& cancelled) {
    const crop::PixelSource from{image, plan.resultFormat};
    auto result = from.allocate(size);
    if (result.isNull())
        return {};
    const auto& strip = plan.strip;
    const int start = strip.start;
    const int end = start + strip.length();
    const qsizetype outputBytes = result.depth() / 8;
    const auto copy = [&](uchar* destination, qsizetype stride, int first, int last) {
        if (strip.rows()) {
            const int split = std::clamp(start, first, last);
            from.copyRect(destination, stride, {0, first, size.width(), split - first});
            from.copyRect(destination + (split - first) * stride, stride,
                          {0, split + strip.length(), size.width(), last - split});
            return;
        }
        for (int y = first; y < last; ++y) {
            const auto* line = from.data + y * from.stride;
            from.copySpan(destination, line, start);
            from.copySpan(destination + start * outputBytes, line + end * from.bytes,
                          size.width() - start);
            destination += stride;
        }
    };
    if (!crop::copyRows(result, cancelled, copy))
        return {};
    return result;
}

QImage removeStrip(const QImage& image, const ImageStripPlan& plan, const ImageCropHistory& history,
                   const std::function<bool()>& cancelled) {
    const auto& strip = plan.strip;
    const auto size = strip.expands() ? plan.sourceSize : plan.resultSize;
    const auto format = strip.expands() ? plan.sourceFormat : plan.resultFormat;
    return retainImageStitchingRaster(
        size, snowCanvasImageStorageBytes(size, format), [&]() -> QImage {
            auto result = copyRetainedPixels(image, plan, size, cancelled);
            if (result.isNull())
                return {};
            if (result.format() != format) {
                result = snowCanvasConvertImage(result, format);
                if (result.isNull())
                    return {};
            }
            ImageCropRenderer renderer(history);
            for (const auto& edge : plan.edges) {
                const auto origin = edge.reverse ? QPoint{} : -plan.suffixOffset();
                if (!renderer.paintEdge(result, origin, edge, cancelled))
                    return {};
            }
            return result;
        });
}

void repeatPixel(uchar* destination, std::size_t bytes, const QByteArray& pixel) {
    std::size_t filled = static_cast<std::size_t>(pixel.size());
    std::memcpy(destination, pixel.constData(), filled);
    while (filled < bytes) {
        const auto count = std::min(filled, bytes - filled);
        std::memcpy(destination + filled, destination, count);
        filled += count;
    }
}

bool restoresOriginalImage(const ImageEditingDocument::StripDelta& delta) {
    return !delta.plan.strip.expands() && delta.removed.size() == delta.plan.sourceSize;
}

QImage insertStrip(const QImage& image, const ImageEditingDocument::StripDelta& delta,
                   const std::function<bool()>& cancelled) {
    const auto& plan = delta.plan;
    const auto& strip = plan.strip;
    const bool rows = strip.rows();
    const auto size = strip.expands() ? plan.resultSize : plan.sourceSize;
    if (restoresOriginalImage(delta))
        return delta.removed;
    const qsizetype pixelBytes = image.depth() / 8;
    const int start = rows ? plan.insertBounds.top() : plan.insertBounds.left();
    const auto bandSize = plan.insertBounds.size();
    const int count = imageStripExtent(strip.axis, bandSize);
    if (strip.expands()
            ? delta.sample.size() != pixelBytes
            : (delta.removed.size() != bandSize || delta.removed.depth() != image.depth()))
        return {};
    return retainImageStitchingRaster(
        size, snowCanvasImageStorageBytes(size, image.format()), [&]() -> QImage {
            QImage result =
                snowCanvasAllocateImageLike(strip.expands() ? image : delta.removed, size);
            if (result.isNull())
                return {};

            const auto prefix = rows ? 0 : static_cast<std::size_t>(start * pixelBytes);
            const auto bandBytes = static_cast<std::size_t>(bandSize.width() * pixelBytes);
            const auto suffix =
                static_cast<std::size_t>(result.width() * pixelBytes) - prefix - bandBytes;
            const uchar* filled = nullptr;
            if (strip.expands()) {
                // Build one run in the destination and reuse it for all subsequent scanlines.
                uchar* first = result.scanLine(rows ? strip.start : 0) + prefix;
                repeatPixel(first, bandBytes, delta.sample);
                filled = first;
            }
            const auto copy = [&](uchar* line, qsizetype stride, int first, int last) {
                for (int y = first; y < last; ++y) {
                    auto* destination = line + (y - first) * stride;
                    if (rows) {
                        const uchar* source = nullptr;
                        if (y >= start && y < start + count)
                            source = filled ? filled : delta.removed.constScanLine(y - start);
                        else
                            source = image.constScanLine(y < strip.start ? y : y - strip.length());
                        if (destination != source)
                            std::memcpy(destination, source, bandBytes);
                    } else {
                        const uchar* source = image.constScanLine(y);
                        const uchar* band = filled ? filled : delta.removed.constScanLine(y);
                        std::memcpy(destination, source, prefix);
                        if (destination + prefix != band)
                            std::memcpy(destination + prefix, band, bandBytes);
                        std::memcpy(destination + prefix + bandBytes,
                                    source + image.width() * pixelBytes - suffix, suffix);
                    }
                }
            };
            if (!crop::copyRows(result, cancelled, copy))
                return {};
            return result;
        });
}
} // namespace

ImageEditingDocument::ImageEditingDocument(QObject* parent)
    : QObject(parent), m_runtime(SnowCanvasRuntimeConfig{screenshotCanvasToolStyleDefaults()}) {
    m_runtime.setDocumentChangedHandler([this] {
        m_exportCache = {};
        if (!m_publishingImageEdit) {
            if (!m_runtime.canRedo())
                discardRedoBranch(baseState());
            emit changed();
        }
    });
}

ImageEditingDocument::Load
ImageEditingDocument::prepareLoad(ImageEditingSource source,
                                  const std::function<bool()>& cancelled) {
    Load load;
    load.m_source = std::move(source);
    auto& input = load.m_source;
    if (!input.error.isEmpty() || !input.borderAppearance || input.image.isNull() ||
        !input.canvasRect.isValid() || input.resultStyle)
        return load;
    if (cancelled && cancelled()) {
        input.error = ImageEditingError::LoadFailed;
        return load;
    }
    try {
        auto& region = input.borderAppearance->region;
        if (region && !region->hasStorageLease()) {
            auto lease = reserveImageStitchingImport(region->operandBytesEstimate());
            if (!lease) {
                input.error = ImageEditingError::ImageTooLarge;
                return load;
            }
            region->retainStorage(std::move(lease));
        }
        auto geometry = ImageContentGeometry::forRaster(input.borderAppearance, input.image.size());
        if (region)
            region->clearDerivedCache();
        auto history = ImageCropHistory::prepare(std::move(geometry), cancelled);
        if (history)
            load.m_cropHistory = std::move(*history);
        else
            input.error = cancelled && cancelled() ? ImageEditingError::LoadFailed
                                                   : ImageEditingError::ImageTooLarge;
    } catch (const std::bad_alloc&) {
        input.error = ImageEditingError::ImageTooLarge;
    }
    return load;
}

bool ImageEditingDocument::load(ImageEditingSource source) {
    return applyLoad(prepareLoad(std::move(source)));
}

bool ImageEditingDocument::applyLoad(const Load& load) {
    const auto& source = load.m_source;
    if (m_publishingImageEdit || !source.error.isEmpty() || source.image.isNull() ||
        !source.canvasRect.isValid() || source.resultStyle)
        return false;
    QImage image = source.image.depth() < 8 ? source.image.convertToFormat(QImage::Format_ARGB32)
                                            : source.image;
    if (image.isNull())
        return false;
    // Restore builds and validates a replacement runtime before publishing it. A second
    // runtime and deep clone would duplicate the complete document and undo history.
    const bool restored =
        !source.canvasSession.isEmpty()
            ? m_runtime.restoreRenderSnapshot({source.canvasSession, source.canvasFont})
        : !source.canvasHistory.isEmpty() ? m_runtime.restoreDocumentHistory(source.canvasHistory)
                                          : m_runtime.reset();
    if (!restored)
        return false;
    m_image = std::move(image);
    if (m_image.devicePixelRatio() != 1)
        m_image.setDevicePixelRatio(1);
    m_originalFileName = source.originalFileName;
    m_origin = source.canvasRect.topLeft();
    m_unitsPerPixel = source.unitsPerPixel();
    m_samplingSources = exteriorSamplingSources(source.samplingSources, source.canvasRect);
    discardRedoBranch(0);
    m_serial = 0;
    ++m_baseGeneration;
    m_original = {m_image.cacheKey(), source.transform};
    m_originalAppearance = source.borderAppearance;
    m_originalCropHistory = load.m_cropHistory;
    m_rasterReferences.clear();
    m_exportCache = {};
    m_baseSources = sourcesForImage(m_samplingSources, m_image, bounds());
    m_runtime.setBaseImageSources(m_baseSources);
    m_runtime.seedSmartEraseSnapshot(source.smartErase);
    m_saved = checkpoint();
    notifyBaseImageChanged({});
    return true;
}

QRectF ImageEditingDocument::bounds() const {
    return boundsForPixelSize(m_image.size());
}
QRectF ImageEditingDocument::boundsForPixelSize(QSize size) const {
    return QRectF(m_origin, QSizeF(size.width() * m_unitsPerPixel.width(),
                                   size.height() * m_unitsPerPixel.height()));
}
QRectF ImageEditingDocument::stripBounds(const ImageEditingStrip& strip) const {
    const auto imageBounds = bounds();
    if (strip.rows())
        return {m_origin.x(), m_origin.y() + strip.start * m_unitsPerPixel.height(),
                imageBounds.width(), strip.length() * m_unitsPerPixel.height()};
    return {m_origin.x() + strip.start * m_unitsPerPixel.width(), m_origin.y(),
            strip.length() * m_unitsPerPixel.width(), imageBounds.height()};
}
QPointF ImageEditingDocument::imagePixelAt(QPointF point) const {
    return {(point.x() - m_origin.x()) / m_unitsPerPixel.width(),
            (point.y() - m_origin.y()) / m_unitsPerPixel.height()};
}

QTransform ImageEditingDocument::pixelsToCanvas() const {
    return QTransform::fromTranslate(m_origin.x(), m_origin.y())
        .scale(m_unitsPerPixel.width(), m_unitsPerPixel.height());
}

QTransform ImageEditingDocument::canvasToOutput() const {
    const auto projected = projection().pixelsToOutput;
    if (projected.isIdentity())
        return {};
    const auto canvas = pixelsToCanvas();
    return canvas.inverted() * projected * canvas;
}

ImageEditingDocument::Edit::Kind ImageEditingDocument::Edit::kind() const {
    if (!changesImage())
        return action == Action::Commit ? Kind::Unchanged : Kind::DrawingHistory;
    if (const auto* orientation = std::get_if<OrientationDelta>(&delta))
        return orientation->axes.isIdentity() ? Kind::Viewport : Kind::Reorient;
    return std::holds_alternative<StripDelta>(delta) ? Kind::Strip : Kind::Rasterize;
}

bool ImageEditingDocument::Edit::needsWorker() const {
    const auto work = kind();
    return work == Kind::Strip || work == Kind::Reorient || work == Kind::Rasterize;
}

ImageEditingDocument::Edit ImageEditingDocument::editRequest(Action action, Delta delta) const {
    Edit edit;
    edit.action = action;
    edit.state = baseState();
    edit.nextState = action == Action::Commit
                         ? m_serial + 1
                         : m_runtime.hostHistoryState(action == Action::Redo ? 1 : -1);
    edit.revision = m_runtime.documentRevision();
    edit.generation = m_baseGeneration;
    edit.sourceKey = m_image.cacheKey();
    if (action != Action::Commit && edit.state == edit.nextState)
        return edit;
    if (std::holds_alternative<std::monostate>(delta))
        return {};
    edit.delta = std::move(delta);
    if (edit.needsWorker())
        edit.previousRelease = m_rasterRelease;
    edit.sourceImage = m_image;
    if (action != Action::Undo)
        edit.cropHistory = cropHistory();
    edit.samplingSources = m_samplingSources;
    if (std::holds_alternative<OrientationDelta>(edit.delta)) {
        const auto axes = edit.axes();
        if (!axes.isIdentity())
            edit.canvasTransform = axes.anchored(bounds());
        edit.drawing =
            action == Action::Commit
                ? m_runtime.requestHostOrientation(edit.nextState, axes, bounds())
                : m_runtime.requestProjectionHistory(action == Action::Redo, edit.nextState);
    } else if (const auto* replacement = std::get_if<RasterizeDelta>(&edit.delta)) {
        edit.drawing =
            action == Action::Commit
                ? m_runtime.requestHostRasterization(edit.nextState)
                : m_runtime.requestProjectionHistory(action == Action::Redo, edit.nextState);
        edit.canvasTransform =
            action == Action::Commit ? (*replacement)->toOther.inverted() : (*replacement)->toOther;
        if (action == Action::Commit) {
            edit.composition = std::make_shared<const ImageEditingRenderPlan>(
                ImageEditingRenderPlan::make(renderSource()));
            edit.cropHistory = {};
        }
    }
    return edit;
}

ImageCropHistory ImageEditingDocument::cropHistory() const {
    const auto entry = m_imageEdits.constFind(baseState());
    return entry == m_imageEdits.cend() ? m_originalCropHistory : entry->cropHistory;
}

ImageEditingDocument::Edit ImageEditingDocument::stripRequest(ImageEditingStrip strip,
                                                              QPoint sample) const {
    auto edit =
        editRequest(Action::Commit, StripDelta{ImageStripPlan::make(strip, m_image), {}, {}});
    edit.sample = sample;
    return edit;
}

SnowCanvasOrientation ImageEditingDocument::Edit::axes() const {
    const auto* forward = std::get_if<OrientationDelta>(&delta);
    if (!forward)
        return {};
    return action == Action::Undo ? forward->axes.inverted() : forward->axes;
}

ImageEditingDocument::Edit
ImageEditingDocument::projectionRequest(ImageEditingTransform target) const {
    const auto current = transform();
    const auto axes = current.axes().inverted().then(target.axes());
    if (axes.isIdentity() && current.tilt() == target.tilt())
        return {};
    return editRequest(Action::Commit, OrientationDelta{target, axes});
}

ImageEditingDocument::Edit ImageEditingDocument::transformRequest(Transform operation) const {
    return projectionRequest(transform().applied(operation));
}

ImageEditingDocument::Edit ImageEditingDocument::angleRequest(int degrees) const {
    return projectionRequest(transform().withAngle(degrees));
}

ImageEditingDocument::Edit ImageEditingDocument::rasterizeRequest() const {
    if (!canRasterize())
        return {};
    auto previous = std::make_shared<RasterSnapshot>();
    previous->pixels = m_image;
    previous->samplingSources = m_samplingSources;
    previous->smartErase = m_runtime.smartEraseSnapshot();
    previous->toOther = canvasToOutput().inverted();
    return editRequest(Action::Commit, RasterizeDelta{std::move(previous)});
}

ImageEditingDocument::Edit ImageEditingDocument::historyTransition(bool redo) const {
    const auto state = redo ? m_runtime.hostHistoryState(1) : baseState();
    const auto entry = m_imageEdits.constFind(state);
    return editRequest(redo ? Action::Redo : Action::Undo,
                       entry == m_imageEdits.cend() ? Delta{} : entry->delta);
}

qint64 ImageEditingDocument::Edit::workingBytes() const {
    if (!needsWorker())
        return 0;
    qint64 bytes = 0;
    const auto add = [&bytes](qint64 n) {
        bytes += std::min(n, std::numeric_limits<qint64>::max() - bytes);
    };
    if (const auto* change = std::get_if<StripDelta>(&delta)) {
        const auto& plan = change->plan;
        if (plan.sourceSize.isEmpty())
            return 0;
        if (action == Action::Undo) {
            if (!restoresOriginalImage(*change))
                add(snowCanvasImageStorageBytes(plan.sourceSize, plan.sourceFormat));
        } else {
            add(snowCanvasImageStorageBytes(plan.resultSize, plan.resultFormat));
            qint64 mask = 0;
            for (const auto& edge : plan.edges)
                mask = std::max(mask, cropHistory.coverageBytes(edge));
            add(mask);
            if (plan.needsConversion() &&
                !crop::directConversion(plan.sourceFormat, plan.resultFormat))
                add(snowCanvasImageStorageBytes(plan.resultSize, plan.sourceFormat));
            if (action == Action::Commit && !plan.strip.expands() &&
                plan.insertBounds != sourceImage.rect())
                add(snowCanvasImageStorageBytes(plan.insertBounds.size(), plan.sourceFormat));
        }
    } else if (composition) {
        return composition->workingBytes;
    } else if (!axes().isIdentity()) {
        QSet<qint64> seen;
        const auto estimate = [&](const QImage& image) {
            add(snowCanvasImageStorageBytes(axes().mapSize(image.size()), image.format()));
        };
        estimate(sourceImage);
        for (const auto& source : samplingSources) {
            if (!seen.contains(source.image.cacheKey())) {
                seen.insert(source.image.cacheKey());
                estimate(source.image);
            }
        }
    }
    return bytes;
}

ImageEditingDocument::Edit
ImageEditingDocument::prepareEdit(Edit edit, const std::function<bool()>& cancelled) {
    if (!edit.changesImage())
        return edit;
    // A burst of clicks still needs only the source and one output allocation.
    // The worker waits here before reserving memory for the next output.
    if (edit.previousRelease.isValid())
        edit.previousRelease.waitForFinished();
    const QImage image = std::exchange(edit.sourceImage, {});
    if (image.isNull() || image.depth() % 8 != 0 || (cancelled && cancelled()))
        return {};

    if (auto* delta = std::get_if<StripDelta>(&edit.delta)) {
        const auto& plan = delta->plan;
        const auto& strip = plan.strip;
        const bool undo = edit.action == Action::Undo;
        if (image.size() != (undo ? plan.resultSize : plan.sourceSize))
            return {};
        if (edit.action == Action::Commit && strip.expands()) {
            if (!image.rect().contains(edit.sample))
                return {};
            const qsizetype bytes = image.depth() / 8;
            const uchar* pixel = image.constScanLine(edit.sample.y()) + edit.sample.x() * bytes;
            delta->sample = QByteArray(reinterpret_cast<const char*>(pixel), bytes);
        }
        edit.result = strip.expands() != undo
                          ? insertStrip(image, *delta, cancelled)
                          : removeStrip(image, plan, edit.cropHistory, cancelled);
        if (edit.action == Action::Commit && !strip.expands()) {
            if (edit.result.isNull() || (cancelled && cancelled()))
                return {};
            const auto band = plan.insertBounds;
            if (band == image.rect()) {
                delta->removed = image;
            } else {
                delta->removed = retainImageStitchingRaster(
                    band.size(), snowCanvasImageStorageBytes(band.size(), image.format()),
                    [&] { return snowCanvasCopyImage(image, band); });
            }
            if (delta->removed.isNull())
                return {};
        }
    } else if (const auto* replacement = std::get_if<RasterizeDelta>(&edit.delta)) {
        if (edit.composition) {
            edit.result = edit.composition->rasterize(cancelled);
            edit.composition.reset();
            edit.samplingSources.clear();
        } else {
            edit.result = (*replacement)->pixels;
            edit.samplingSources = (*replacement)->samplingSources;
        }
        if (edit.result.isNull() || (cancelled && cancelled()) || !edit.drawing.prepare())
            return {};
    } else {
        const auto axes = edit.axes();
        edit.result = axes.isIdentity() ? image : reorientRaster(image, axes, cancelled);
        if (edit.result.isNull() ||
            (!axes.isIdentity() && !reorientSamplingSources(edit.samplingSources, axes,
                                                            edit.canvasTransform, cancelled)) ||
            (cancelled && cancelled()) || !edit.drawing.prepare())
            return {};
    }
    if (edit.result.isNull() || (cancelled && cancelled()))
        return {};
    if (edit.action == Action::Commit) {
        if (const auto* delta = std::get_if<StripDelta>(&edit.delta))
            edit.cropHistory.append(delta->plan);
        else if (!edit.axes().isIdentity())
            edit.cropHistory.append(edit.axes().anchored(QRectF(image.rect())));
    }
    return edit;
}

SnowCanvasImageEditResult ImageEditingDocument::applyEdit(Edit edit) {
    using Kind = Edit::Kind;
    using Result = SnowCanvasImageEditResult;
    const bool commit = edit.action == Action::Commit;
    const bool redo = edit.action == Action::Redo;
    if (m_publishingImageEdit || edit.generation != m_baseGeneration ||
        edit.sourceKey != m_image.cacheKey() || edit.state != baseState() ||
        edit.revision != m_runtime.documentRevision() ||
        (commit ? edit.nextState == 0 || edit.nextState != m_serial + 1
                : edit.nextState != m_runtime.hostHistoryState(redo ? 1 : -1)))
        return Result::Failed;
    const auto kind = edit.kind();
    if (kind == Kind::DrawingHistory)
        return (redo ? m_runtime.redo() : m_runtime.undo()) ? Result::Applied : Result::Failed;
    if (!edit.prepared())
        return Result::Failed;

    const auto& transform = edit.canvasTransform;
    const auto axes = edit.axes();
    // Capture the pivot before the new raster can swap the image dimensions.
    std::optional<QPointF> rotationCenter;
    if (std::holds_alternative<OrientationDelta>(edit.delta) && !axes.mirrored())
        rotationCenter = bounds().center();
    const auto scale = axes.mapSize(m_unitsPerPixel);
    const auto previous = raster();
    const bool rasterizing = kind == Kind::Rasterize;
    auto replaced = m_baseSources;
    const QRectF nextBounds(m_origin, QSizeF(edit.result.width() * scale.width(),
                                             edit.result.height() * scale.height()));
    // Only viewport edits preserve the sampling context. Rasterization can
    // replace or restore exterior donors while sharing the same pixel buffer.
    const auto sources = kind == Kind::Viewport
                             ? m_baseSources
                             : sourcesForImage(edit.samplingSources, edit.result, nextBounds);
    // Retain the side being left only when the projection has been accepted.
    const auto install = [&] {
        if (commit) {
            discardRedoBranch(edit.state);
            m_serial = edit.nextState;
            const auto* orientation = std::get_if<OrientationDelta>(&edit.delta);
            const Raster next{orientation ? previous.pixels : edit.result.cacheKey(),
                              orientation   ? orientation->target
                              : rasterizing ? ImageEditingTransform{}
                                            : previous.transform};
            m_imageEdits.insert(
                m_serial, ImageEntry{next, std::move(edit.delta), std::move(edit.cropHistory)});
            ++m_rasterReferences[next.key()];
        } else if (rasterizing) {
            auto& entry = m_imageEdits[redo ? edit.nextState : edit.state];
            entry.delta = std::make_shared<const RasterSnapshot>(RasterSnapshot{
                m_image, m_samplingSources, m_runtime.smartEraseSnapshot(), transform.inverted()});
        }
        m_unitsPerPixel = scale;
        m_image = std::move(edit.result);
        m_samplingSources = std::move(edit.samplingSources);
        m_baseSources = sources;
        ++m_baseGeneration;
        m_exportCache = {};
    };
    const QPointer<ImageEditingDocument> lifetime(this);
    m_publishingImageEdit = true;
    Result applied;
    if (kind != Kind::Strip) {
        const auto* restore =
            rasterizing && !commit ? &std::get<RasterizeDelta>(edit.delta)->smartErase : nullptr;
        applied = m_runtime.applyHostProjection(edit.drawing, restore, sources, install);
    } else if (!commit) {
        applied = m_runtime.travelHostStripHistory(redo, edit.nextState, sources, install)
                      ? Result::Applied
                      : Result::Failed;
    } else {
        const auto& strip = std::get<StripDelta>(edit.delta).plan.strip;
        const auto band = stripBounds(strip);
        const qreal distance = strip.rows() ? band.height() : band.width();
        const SnowCanvasImageStripEdit canvasEdit{
            strip.rows() ? SnowCanvasImageStripEdit::Axis::Rows
                         : SnowCanvasImageStripEdit::Axis::Columns,
            strip.rows() ? band.top() : band.left(), strip.expands() ? distance : -distance,
            nextBounds};
        applied = m_runtime.commitHostStripEdit(edit.nextState, canvasEdit, sources, install);
    }
    if (lifetime) {
        m_publishingImageEdit = false;
        if (applied == Result::Applied) {
            if (kind == Kind::Strip || kind == Kind::Reorient)
                m_rasterRelease = releaseReplacedSources(std::move(replaced));
            notifyBaseImageChanged({transform, rotationCenter, kind == Kind::Viewport});
        }
    }
    return applied;
}

bool ImageEditingDocument::crop(CropAxis axis, int first, int last) {
    const int extent = imageStripExtent(axis, m_image.size());
    first = std::clamp(first, 0, extent);
    last = std::clamp(last, 0, extent);
    return applyEdit(
               prepareEdit(stripRequest({axis, std::min(first, last), -std::abs(first - last)}))) ==
           SnowCanvasImageEditResult::Applied;
}

void ImageEditingDocument::discardRedoBranch(quint64 state) {
    // Tokens increase monotonically. A new edit can only discard a suffix.
    QList<RasterizeDelta> retired;
    while (!m_imageEdits.isEmpty() && m_imageEdits.lastKey() > state) {
        auto entry = std::prev(m_imageEdits.end());
        auto count = m_rasterReferences.find(entry->raster.key());
        if (--count.value() == 0)
            m_rasterReferences.erase(count);
        if (auto* snapshot = std::get_if<RasterizeDelta>(&entry->delta))
            retired.append(std::move(*snapshot));
        m_imageEdits.erase(entry);
    }
    if (!retired.isEmpty()) {
        // These snapshots can hold the only reference to a full-size bitmap.
        static_cast<void>(QtConcurrent::run(runtime::trackRuntimeWork(
            [retired = std::move(retired)]() mutable { retired.clear(); })));
    }
}

bool ImageEditingDocument::undo() {
    return applyEdit(prepareEdit(historyTransition(false))) == SnowCanvasImageEditResult::Applied;
}
bool ImageEditingDocument::redo() {
    return applyEdit(prepareEdit(historyTransition(true))) == SnowCanvasImageEditResult::Applied;
}
QList<SnowCanvasBaseImageSource> ImageEditingDocument::baseImageSources() const {
    return m_baseSources;
}
void ImageEditingDocument::notifyBaseImageChanged(const BaseImageChange& change) {
    const QPointer<ImageEditingDocument> lifetime(this);
    emit baseImageChanged(change);
    if (lifetime)
        emit changed();
}
QString ImageEditingDocument::Raster::key() const {
    return QStringLiteral("%1:%2:%3:%4")
        .arg(pixels)
        .arg(transform.axes().turns())
        .arg(transform.axes().mirrored())
        .arg(transform.tilt());
}

ImageEditingDocument::Raster ImageEditingDocument::raster() const {
    const auto entry = m_imageEdits.constFind(baseState());
    return entry == m_imageEdits.cend() ? m_original : entry->raster;
}

QString ImageEditingDocument::rasterKey() const {
    return raster().key();
}

bool ImageEditingDocument::retainsRaster(const QString& key) const {
    return m_rasterReferences.contains(key) || key == m_original.key();
}

bool ImageEditingDocument::isOriginalRaster() const {
    const auto current = raster();
    return current.sameBasePixels(m_original) && current.transform.tilt() == 0;
}

ImageEditingTransform ImageEditingDocument::transform() const {
    return raster().transform;
}

QByteArray ImageEditingDocument::checkpoint() const {
    auto fingerprint = m_runtime.documentFingerprint();
    if (fingerprint.isEmpty())
        fingerprint = QByteArrayLiteral("unserializable:") +
                      QByteArray::number(m_runtime.documentRevision()) + ":";
    // A reset or four turns can restore saved content at a different history position.
    // Strips change pixel content. Orientations only permute those same pixels.
    fingerprint.append(rasterKey().toLatin1());
    return fingerprint;
}
bool ImageEditingDocument::dirty() const {
    return !m_image.isNull() && checkpoint() != m_saved;
}
void ImageEditingDocument::markExported(QByteArray checkpoint) {
    m_saved = std::move(checkpoint);
    emit changed();
}
void ImageEditingDocument::releaseDerivedCaches() {
    // Submitted exports own their snapshots independently.
    m_exportCache = {};
    m_runtime.clearRenderState(SnowCanvasRenderCacheScope::Runtime);
}

ImageEditingSource ImageEditingDocument::renderSource() const {
    return snapshot(m_runtime.hasDocumentContent() ? Layers::All : Layers::Base);
}

ScreenshotExportSource ImageEditingDocument::exportSource(ImageEditingError* error) const {
    if (error)
        *error = {};
    if (m_image.isNull())
        return {};
    if (!m_runtime.hasDocumentContent() && transform().tilt() == 0) {
        m_exportCache = {};
        auto appearance = isOriginalRaster()
                              ? screenshotRasterAppearance(m_image.size(), m_originalAppearance)
                              : std::nullopt;
        return ScreenshotExportSource::fromImage(m_image, {}, std::move(appearance));
    }
    const auto content = checkpoint();
    const auto smartEraseKey = m_runtime.smartEraseSnapshot().cacheKey();
    if (m_exportCache.source.isValid() && m_exportCache.checkpoint == content &&
        m_exportCache.smartEraseKey == smartEraseKey &&
        m_exportCache.canvasFont == m_runtime.renderFont())
        return m_exportCache.source;
    m_exportCache = {};
    const auto source = renderSource();
    auto plan = ImageEditingRenderPlan::make(source, error);
    if (!plan.render)
        return {};
    constexpr qint64 maximumRetainedBytes = 64 * 1024 * 1024;
    const bool cache = plan.outputBytes <= maximumRetainedBytes;
    auto output = std::move(plan).exportSource();
    if (cache)
        m_exportCache = {content, smartEraseKey, source.canvasFont, output};
    return output;
}

ImageEditingSource ImageEditingDocument::snapshot(Layers layers) const {
    const auto current = raster();
    ImageEditingSource result;
    result.image = m_image;
    result.transform = current.transform;
    // The frame belongs to the base pixels. Only the output projection invalidates it.
    if (current.sameBasePixels(m_original))
        result.borderAppearance = m_originalAppearance;
    result.originalFileName = m_originalFileName;
    result.canvasRect = bounds();
    if (layers == Layers::Base) {
        result.canvasFont = m_runtime.renderFont();
        return result;
    }
    auto snapshot = m_runtime.captureRenderSnapshot();
    result.canvasSession = std::move(snapshot.document);
    result.canvasFont = std::move(snapshot.baseFont);
    if (result.canvasSession.isEmpty())
        result.error = ImageEditingError::ExportPreparationFailed;
    result.smartErase = m_runtime.smartEraseSnapshot();
    result.samplingSources = baseImageSources();
    return result;
}
} // namespace snow_shot::presentation
