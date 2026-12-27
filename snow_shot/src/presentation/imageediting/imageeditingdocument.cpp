// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/imageeditingdocument.h"
#include "snow_shot/presentation/screenshotcanvastoolstyles.h"
#include "snow_draw_qt/snow_canvas_image.h"
#include "snow_shot/presentation/collagedocument.h"
#include "snow_shot/runtime/runtimeactivitytracker.h"
#include <snow/memory/pixel_buffer.h>
#include <QtConcurrentRun>
#include <QPointer>
#include <QScopeGuard>
#include <QSemaphore>
#include <QThread>
#include <QThreadPool>
#include <QSet>
#include <atomic>
#include <cstring>
#include <algorithm>
#include <iterator>
#include <limits>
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

// Copy disjoint output rows. Never queue work behind a caller that may itself
// be a pool worker. Only the caller polls cancellation and all writers finish
// before the result (or its budget reservation) can be released.
template <typename Copy>
bool copyStripRows(QImage& result, const std::function<bool()>& cancelled, Copy copy) {
    const int height = result.height();
    const auto stride = result.bytesPerLine();
    auto* pixels = result.bits();
    if (!pixels)
        return false;
    constexpr qsizetype chunkBytes = 1024 * 1024;
    const int rows = static_cast<int>(std::clamp<qsizetype>(chunkBytes / stride, 1, 64));
    const int chunks = 1 + (height - 1) / rows;
    const int workers = result.sizeInBytes() < 2 * chunkBytes
                            ? 1
                            : std::clamp(QThread::idealThreadCount() / 2, 1, std::min(8, chunks));
    std::atomic<int> next = 0;
    const auto consume = [&](bool caller) {
        for (;;) {
            if (caller && cancelled && cancelled()) {
                next.store(chunks, std::memory_order_relaxed);
                return false;
            }
            const int chunk = next.fetch_add(1, std::memory_order_relaxed);
            if (chunk >= chunks)
                return true;
            const int first = chunk * rows;
            copy(pixels + first * stride, stride, first, first + std::min(rows, height - first));
        }
    };
    QSemaphore finished;
    int pending = 0;
    const auto join = qScopeGuard([&] { finished.acquire(pending); });
    for (int i = 1; i < workers; ++i) {
        if (!QThreadPool::globalInstance()->tryStart([&] {
                consume(false);
                finished.release();
            }))
            break;
        ++pending;
    }
    return consume(true);
}

// Opaque byte channels map exactly to premultiplied ARGB32. Keep palette,
// higher precision and other layout conversions in snowCanvasConvertImage.
using ConvertSpan = void (*)(QRgb*, const uchar*, int);
ConvertSpan directCropConversion(const ImageStripPlan& plan) {
    if (plan.resultFormat != QImage::Format_ARGB32_Premultiplied)
        return nullptr;
    switch (plan.sourceFormat) {
    case QImage::Format_RGB888:
        return [](QRgb* out, const uchar* in, int count) {
            for (int i = 0; i < count; ++i, in += 3)
                out[i] = qRgb(in[0], in[1], in[2]);
        };
    case QImage::Format_BGR888:
        return [](QRgb* out, const uchar* in, int count) {
            for (int i = 0; i < count; ++i, in += 3)
                out[i] = qRgb(in[2], in[1], in[0]);
        };
    case QImage::Format_Grayscale8:
        return [](QRgb* out, const uchar* in, int count) {
            for (int i = 0; i < count; ++i)
                out[i] = qRgb(in[i], in[i], in[i]);
        };
    default:
        return nullptr;
    }
}

QImage copyRetainedPixels(const QImage& image, const ImageStripPlan& plan, QSize size,
                          const std::function<bool()>& cancelled) {
    const auto convert = directCropConversion(plan);
    // Let Qt propagate the converted format's metadata on a single pixel.
    const auto model = convert ? image.copy(0, 0, 1, 1).convertToFormat(plan.resultFormat) : image;
    QImage result = snowCanvasAllocateImageLike(model, size);
    if (result.isNull())
        return {};
    const auto& strip = plan.strip;
    const bool rows = strip.rows();
    const int start = strip.start;
    const int length = strip.length();
    const qsizetype pixelBytes = image.depth() / 8;
    const qsizetype outputBytes = result.depth() / 8;
    const auto sourceStride = image.bytesPerLine();
    const auto* source = image.constBits();
    const auto copySpan = [&](uchar* out, const uchar* in, int count) {
        if (convert)
            convert(reinterpret_cast<QRgb*>(out), in, count);
        else
            std::memcpy(out, in, static_cast<std::size_t>(count * pixelBytes));
    };
    const auto copy = [&](uchar* destination, qsizetype stride, int first, int last) {
        // With tightly packed rows each side of the cut is a contiguous block.
        if (rows && !convert && sourceStride == stride && stride == size.width() * pixelBytes) {
            const int split = std::clamp(start, first, last);
            if (split > first)
                std::memcpy(destination, source + first * stride,
                            static_cast<std::size_t>((split - first) * stride));
            if (last > split)
                std::memcpy(destination + (split - first) * stride,
                            source + (split + length) * stride,
                            static_cast<std::size_t>((last - split) * stride));
            return;
        }
        for (int y = first; y < last; ++y) {
            const auto* line = source + (rows && y >= start ? y + length : y) * sourceStride;
            copySpan(destination, line, rows ? size.width() : start);
            if (!rows)
                copySpan(destination + start * outputBytes, line + (start + length) * pixelBytes,
                         size.width() - start);
            destination += stride;
        }
    };
    if (!copyStripRows(result, cancelled, copy))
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
                if (!plan.needsConversion()) {
                    if (!result.reinterpretAsFormat(format))
                        return {};
                } else {
                    result = snowCanvasConvertImage(result, format);
                    if (result.isNull())
                        return {};
                }
            }
            for (const auto& edge : plan.edges) {
                const auto origin = edge.reverse ? QPoint{} : -plan.suffixOffset();
                if (!paintCropEdge(result, origin, edge, history, cancelled))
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
            if (!copyStripRows(result, cancelled, copy))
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

bool ImageEditingDocument::load(const ImageEditingSource& source) {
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
    m_unitsPerPixel = QSizeF(source.canvasRect.width() / m_image.width(),
                             source.canvasRect.height() / m_image.height());
    m_samplingSources = exteriorSamplingSources(source.samplingSources, source.canvasRect);
    m_imageEdits.clear();
    m_serial = 0;
    ++m_baseGeneration;
    m_original = {m_image.cacheKey(), {}};
    m_rasterReferences.clear();
    m_exportCache = {};
    m_baseSources = sourcesForImage(m_samplingSources, m_image, bounds());
    m_runtime.setBaseImageSources(m_baseSources);
    m_runtime.seedSmartEraseSnapshot(source.smartErase);
    m_saved = checkpoint();
    notifyBaseImageChanged();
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
    if (!edit.requiresRaster())
        return edit;

    edit.previousRelease = m_rasterRelease;
    edit.sourceImage = m_image;
    if (action != Action::Undo)
        edit.cropHistory = cropHistory();
    edit.samplingSources = m_samplingSources;
    edit.delta = std::move(delta);
    if (const auto axes = edit.axes(); !axes.isIdentity()) {
        edit.canvasTransform = axes.anchored(bounds());
        edit.drawing =
            action == Action::Commit
                ? m_runtime.requestHostOrientation(edit.nextState, axes, bounds())
                : m_runtime.requestOrientationHistory(action == Action::Redo, edit.nextState);
    }
    return edit;
}

ImageCropHistory ImageEditingDocument::cropHistory() const {
    const auto entry = m_imageEdits.constFind(baseState());
    return entry == m_imageEdits.cend() ? ImageCropHistory{} : entry->cropHistory;
}

ImageEditingDocument::Edit ImageEditingDocument::stripRequest(ImageEditingStrip strip,
                                                              QPoint sample) const {
    auto edit =
        editRequest(Action::Commit, StripDelta{ImageStripPlan::make(strip, m_image), {}, {}});
    edit.sample = sample;
    return edit;
}

SnowCanvasOrientation ImageEditingDocument::Edit::axes() const {
    const auto* forward = std::get_if<SnowCanvasOrientation>(&delta);
    if (!forward)
        return {};
    return action == Action::Undo ? forward->inverted() : *forward;
}

SnowCanvasOrientation ImageEditingDocument::transformAxes(Transform transform,
                                                          SnowCanvasOrientation orientation) {
    switch (transform) {
    case Transform::RotateClockwise:
        return SnowCanvasOrientation(1);
    case Transform::RotateCounterclockwise:
        return SnowCanvasOrientation(-1);
    case Transform::FlipHorizontal:
        return SnowCanvasOrientation(0, true);
    case Transform::FlipVertical:
        return SnowCanvasOrientation(2, true);
    case Transform::Reset:
        return orientation.inverted();
    }
    Q_UNREACHABLE();
}

ImageEditingDocument::Edit ImageEditingDocument::transformRequest(Transform transform) const {
    const auto axes = transformAxes(transform, orientation());
    if (axes.isIdentity())
        return {};
    return editRequest(Action::Commit, axes);
}

ImageEditingDocument::Edit ImageEditingDocument::historyTransition(bool redo) const {
    const auto state = redo ? m_runtime.hostHistoryState(1) : baseState();
    const auto entry = m_imageEdits.constFind(state);
    return editRequest(redo ? Action::Redo : Action::Undo,
                       entry == m_imageEdits.cend() ? Delta{StripDelta{}} : entry->delta);
}

qint64 ImageEditingDocument::Edit::workingBytes() const {
    if (!requiresRaster())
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
            if (plan.needsConversion() && !directCropConversion(plan))
                add(snowCanvasImageStorageBytes(plan.resultSize, plan.sourceFormat));
            if (action == Action::Commit && !plan.strip.expands() &&
                plan.insertBounds != sourceImage.rect())
                add(snowCanvasImageStorageBytes(plan.insertBounds.size(), plan.sourceFormat));
        }
    } else {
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
    if (!edit.requiresRaster())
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
    } else {
        const auto axes = edit.axes();
        edit.result = reorientRaster(image, axes, cancelled);
        if (edit.result.isNull() ||
            !reorientSamplingSources(edit.samplingSources, axes, edit.canvasTransform, cancelled) ||
            (cancelled && cancelled()) || !edit.drawing.prepare())
            return {};
    }
    if (edit.result.isNull() || (cancelled && cancelled()))
        return {};
    if (edit.action == Action::Commit) {
        if (const auto* delta = std::get_if<StripDelta>(&edit.delta))
            edit.cropHistory.append(delta->plan);
        else
            edit.cropHistory.append(edit.axes().anchored(QRectF(image.rect())));
    }
    return edit;
}

SnowCanvasImageEditResult ImageEditingDocument::applyEdit(Edit edit) {
    using Result = SnowCanvasImageEditResult;
    const bool commit = edit.action == Action::Commit;
    const bool redo = edit.action == Action::Redo;
    if (m_publishingImageEdit || edit.generation != m_baseGeneration ||
        edit.sourceKey != m_image.cacheKey() || edit.state != baseState() ||
        edit.revision != m_runtime.documentRevision() ||
        (commit ? edit.nextState == 0 || edit.nextState != m_serial + 1
                : edit.nextState != m_runtime.hostHistoryState(redo ? 1 : -1)))
        return Result::Failed;
    if (!edit.requiresRaster())
        return (redo ? m_runtime.redo() : m_runtime.undo()) ? Result::Applied : Result::Failed;
    if (!edit.prepared())
        return Result::Failed;

    const auto& transform = edit.canvasTransform;
    const auto axes = edit.axes();
    const auto scale = axes.mapSize(m_unitsPerPixel);
    const auto previous = raster();
    auto replaced = m_baseSources;
    const QRectF nextBounds(m_origin, QSizeF(edit.result.width() * scale.width(),
                                             edit.result.height() * scale.height()));
    const auto sources = sourcesForImage(edit.samplingSources, edit.result, nextBounds);
    const auto install = [&] {
        if (commit) {
            discardRedoBranch(edit.state);
            m_serial = edit.nextState;
            const Raster next{axes.isIdentity() ? edit.result.cacheKey() : previous.pixels,
                              previous.orientation.then(axes)};
            m_imageEdits.insert(
                m_serial, ImageEntry{next, std::move(edit.delta), std::move(edit.cropHistory)});
            ++m_rasterReferences[next.key()];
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
    if (!axes.isIdentity()) {
        applied = m_runtime.applyHostOrientation(edit.drawing, sources, install);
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
            m_rasterRelease = releaseReplacedSources(std::move(replaced));
            notifyBaseImageChanged(transform);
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
    while (!m_imageEdits.isEmpty() && m_imageEdits.lastKey() > state) {
        auto entry = std::prev(m_imageEdits.end());
        auto count = m_rasterReferences.find(entry->raster.key());
        if (--count.value() == 0)
            m_rasterReferences.erase(count);
        m_imageEdits.erase(entry);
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
void ImageEditingDocument::notifyBaseImageChanged(const QTransform& canvasTransform) {
    const QPointer<ImageEditingDocument> lifetime(this);
    emit baseImageChanged(canvasTransform);
    if (lifetime)
        emit changed();
}
QString ImageEditingDocument::Raster::key() const {
    return QStringLiteral("%1:%2:%3")
        .arg(pixels)
        .arg(orientation.turns())
        .arg(orientation.mirrored());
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
    return current.pixels == m_original.pixels && current.orientation.isIdentity();
}

SnowCanvasOrientation ImageEditingDocument::orientation() const {
    return raster().orientation;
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

ScreenshotExportSource ImageEditingDocument::exportSource(ImageEditingError* error) const {
    if (error)
        *error = {};
    if (m_image.isNull())
        return {};
    if (!m_runtime.hasDocumentContent()) {
        m_exportCache = {};
        return ScreenshotExportSource::fromImage(m_image);
    }
    const auto content = checkpoint();
    const auto smartEraseKey = m_runtime.smartEraseSnapshot().cacheKey();
    if (m_exportCache.source.isValid() && m_exportCache.checkpoint == content &&
        m_exportCache.smartEraseKey == smartEraseKey &&
        m_exportCache.canvasFont == m_runtime.renderFont())
        return m_exportCache.source;
    m_exportCache = {};
    const auto source = snapshot();
    if (!source.error.isEmpty()) {
        if (error)
            *error = source.error;
        return {};
    }
    auto output = imageEditingExportSource(source);
    // Copies share immutable rendered pixels, while each export owns its own cancellation.
    // Retain one result only, and avoid keeping an additional tall-image raster between actions.
    constexpr qint64 maximumRetainedBytes = 64 * 1024 * 1024;
    if (qint64(m_image.width()) * m_image.height() <= maximumRetainedBytes / 4)
        m_exportCache = {content, smartEraseKey, source.canvasFont, output};
    return output;
}

ImageEditingSource ImageEditingDocument::snapshot() const {
    ImageEditingSource result;
    result.image = m_image;
    result.originalFileName = m_originalFileName;
    result.canvasRect = bounds();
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
