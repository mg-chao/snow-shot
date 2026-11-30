// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/imageeditingdocument.h"
#include "snow_shot/presentation/screenshotcanvastoolstyles.h"
#include "snow_draw_engine_qt/snow_canvas_image.h"
#include "snow_shot/presentation/collagedocument.h"
#include <QCryptographicHash>
#include <QCoreApplication>
#include <QPointer>
#include <QSet>
#include <cstring>
#include <algorithm>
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

QImage removeStrip(const QImage& image, const ImageEditingStrip& strip,
                   const std::function<bool()>& cancelled) {
    if (image.isNull() || image.depth() % 8 != 0 || (cancelled && cancelled()))
        return {};
    const bool rows = strip.rows();
    const int extent = imageStripExtent(strip.axis, image.size());
    if (strip.start < 0 || strip.length() <= 0 || strip.length() >= extent ||
        strip.start > extent - strip.length())
        return {};
    const QSize size(image.width() - (rows ? 0 : strip.length()),
                     image.height() - (rows ? strip.length() : 0));
    return retainImageStitchingRaster(
        size, snowCanvasImageStorageBytes(size, image.format()), [&]() -> QImage {
            QImage result = snowCanvasAllocateImageLike(image, size);
            if (result.isNull())
                return {};
            const qsizetype pixelBytes = image.depth() / 8;
            const auto prefix = static_cast<std::size_t>(strip.start * pixelBytes);
            const auto removed = static_cast<std::size_t>(strip.length() * pixelBytes);
            const auto rowBytes = static_cast<std::size_t>(result.width() * pixelBytes);
            for (int y = 0; y < result.height(); ++y) {
                if ((y & 63) == 0 && cancelled && cancelled())
                    return {};
                uchar* destination = result.scanLine(y);
                if (rows) {
                    std::memcpy(destination,
                                image.constScanLine(y < strip.start ? y : y + strip.length()),
                                rowBytes);
                } else {
                    const uchar* source = image.constScanLine(y);
                    std::memcpy(destination, source, prefix);
                    std::memcpy(destination + prefix, source + prefix + removed, rowBytes - prefix);
                }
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

QImage insertStrip(const QImage& image, const ImageEditingDocument::StripDelta& delta,
                   const std::function<bool()>& cancelled) {
    if (image.isNull() || image.depth() % 8 != 0 || (cancelled && cancelled()))
        return {};
    const auto& strip = delta.strip;
    const bool rows = strip.rows();
    const int extent = imageStripExtent(strip.axis, image.size());
    if (strip.start < 0 || strip.start > extent || strip.length() <= 0 ||
        strip.length() > std::numeric_limits<int>::max() - extent)
        return {};
    const qsizetype pixelBytes = image.depth() / 8;
    const QSize bandSize =
        rows ? QSize(image.width(), strip.length()) : QSize(strip.length(), image.height());
    if (strip.expands()
            ? delta.sample.size() != pixelBytes
            : (delta.removed.size() != bandSize || delta.removed.format() != image.format()))
        return {};
    const QSize size(image.width() + (rows ? 0 : strip.length()),
                     image.height() + (rows ? strip.length() : 0));
    return retainImageStitchingRaster(
        size, snowCanvasImageStorageBytes(size, image.format()), [&]() -> QImage {
            QImage result = snowCanvasAllocateImageLike(image, size);
            if (result.isNull())
                return {};

            const auto prefix = rows ? 0 : static_cast<std::size_t>(strip.start * pixelBytes);
            const auto bandBytes = static_cast<std::size_t>(bandSize.width() * pixelBytes);
            const auto rowBytes = static_cast<std::size_t>(image.width() * pixelBytes);
            const uchar* filled = nullptr;
            if (strip.expands()) {
                // Build one run in the destination and reuse it for all subsequent scanlines.
                uchar* first = result.scanLine(rows ? strip.start : 0) + prefix;
                repeatPixel(first, bandBytes, delta.sample);
                filled = first;
            }
            for (int y = 0; y < result.height(); ++y) {
                if ((y & 63) == 0 && cancelled && cancelled())
                    return {};
                uchar* destination = result.scanLine(y);
                if (rows) {
                    const uchar* source = nullptr;
                    if (y >= strip.start && y < strip.start + strip.length())
                        source = filled ? filled : delta.removed.constScanLine(y - strip.start);
                    else
                        source = image.constScanLine(y < strip.start ? y : y - strip.length());
                    if (destination != source)
                        std::memcpy(destination, source, rowBytes);
                } else {
                    const uchar* source = image.constScanLine(y);
                    const uchar* band = filled ? filled : delta.removed.constScanLine(y);
                    std::memcpy(destination, source, prefix);
                    if (destination + prefix != band)
                        std::memcpy(destination + prefix, band, bandBytes);
                    std::memcpy(destination + prefix + bandBytes, source + prefix,
                                rowBytes - prefix);
                }
            }
            return result;
        });
}
} // namespace

ImageEditingDocument::ImageEditingDocument(QObject* parent)
    : QObject(parent), m_runtime(SnowCanvasRuntimeConfig{screenshotCanvasToolStyleDefaults()}) {
    m_runtime.setDocumentChangedHandler([this] {
        m_exportCache = {};
        if (!m_publishingStrip) {
            pruneStripEdits();
            emit changed();
        }
    });
}

bool ImageEditingDocument::load(const ImageEditingSource& source) {
    if (m_publishingStrip || source.image.isNull() || !source.canvasRect.isValid() ||
        source.resultStyle)
        return false;
    QImage image = source.image.depth() < 8 ? source.image.convertToFormat(QImage::Format_ARGB32)
                                            : source.image;
    if (image.isNull())
        return false;
    // Restore builds and validates a replacement runtime before publishing it. A second
    // runtime and deep clone would duplicate the complete document and undo history.
    const bool restored =
        !source.canvasSession.isEmpty()   ? m_runtime.restoreDocumentSession(source.canvasSession)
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
    m_stripEdits.clear();
    m_serial = 0;
    ++m_baseGeneration;
    updateSources();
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

ImageEditingDocument::StripRequest ImageEditingDocument::stripRequest(ImageEditingStrip strip,
                                                                      QPoint sample) const {
    return {m_image, strip, sample, m_baseGeneration};
}

ImageEditingDocument::PreparedStrip
ImageEditingDocument::prepareStrip(const StripRequest& request,
                                   const std::function<bool()>& cancelled) {
    const auto& image = request.image;
    const auto& strip = request.strip;
    if (image.isNull() || image.depth() % 8 != 0 || !strip.canApply(image.size()) ||
        (cancelled && cancelled()))
        return {};

    StripDelta delta{strip, {}, {}};
    QImage result;
    if (strip.expands()) {
        if (!image.rect().contains(request.sample))
            return {};
        const qsizetype bytes = image.depth() / 8;
        const uchar* pixel = image.constScanLine(request.sample.y()) + request.sample.x() * bytes;
        delta.sample = QByteArray(reinterpret_cast<const char*>(pixel), bytes);
        result = insertStrip(image, delta, cancelled);
    } else {
        result = removeStrip(image, strip, cancelled);
        if (result.isNull() || (cancelled && cancelled()))
            return {};
        const QRect band = strip.rows() ? QRect(0, strip.start, image.width(), strip.length())
                                        : QRect(strip.start, 0, strip.length(), image.height());
        delta.removed = retainImageStitchingRaster(
            band.size(), snowCanvasImageStorageBytes(band.size(), image.format()),
            [&] { return snowCanvasCopyImage(image, band); });
        if (delta.removed.isNull())
            return {};
    }
    if (result.isNull() || (cancelled && cancelled()))
        return {};
    return {std::move(delta), std::move(result), request.generation, image.cacheKey()};
}

SnowCanvasStripResult ImageEditingDocument::applyStrip(PreparedStrip edit) {
    const auto& strip = edit.delta.strip;
    if (m_publishingStrip || edit.result.isNull() || edit.generation != m_baseGeneration ||
        edit.sourceKey != m_image.cacheKey() || !strip.canApply(m_image.size()) ||
        m_serial == std::numeric_limits<quint64>::max())
        return SnowCanvasStripResult::Failed;
    const auto before = baseState();
    const auto token = m_serial + 1;
    const bool rows = strip.rows();
    const auto band = stripBounds(strip);
    const qreal distance = rows ? band.height() : band.width();
    const SnowCanvasImageStripEdit canvasEdit{
        rows ? SnowCanvasImageStripEdit::Axis::Rows : SnowCanvasImageStripEdit::Axis::Columns,
        rows ? band.top() : band.left(), strip.expands() ? distance : -distance,
        boundsForPixelSize(edit.result.size())};
    const auto sources = baseImageSources(edit.result);
    const QPointer<ImageEditingDocument> lifetime(this);
    m_publishingStrip = true;
    const auto applied = m_runtime.commitHostStripEdit(token, canvasEdit, sources, [&] {
        m_serial = token;
        m_stripEdits.insert(token, StripEntry{before, std::move(edit.delta)});
        m_image = std::move(edit.result);
        m_baseSources = sources;
        ++m_baseGeneration;
        m_exportCache = {};
    });
    if (lifetime) {
        m_publishingStrip = false;
        if (applied == SnowCanvasStripResult::Applied) {
            pruneStripEdits();
            notifyBaseImageChanged();
        }
    }
    return applied;
}

bool ImageEditingDocument::crop(CropAxis axis, int first, int last) {
    const int extent = imageStripExtent(axis, m_image.size());
    first = std::clamp(first, 0, extent);
    last = std::clamp(last, 0, extent);
    return applyStrip(prepareStrip(
               stripRequest({axis, std::min(first, last), -std::abs(first - last)}))) ==
           SnowCanvasStripResult::Applied;
}
ImageEditingDocument::HistoryTransition ImageEditingDocument::historyTransition(bool redo) const {
    HistoryTransition transition;
    transition.redo = redo;
    transition.state = baseState();
    transition.nextState = m_runtime.hostHistoryState(redo ? 1 : -1);
    transition.revision = m_runtime.documentRevision();
    transition.generation = m_baseGeneration;
    transition.sourceKey = m_image.cacheKey();
    if (transition.nextState != transition.state) {
        const auto entry = m_stripEdits.constFind(redo ? transition.nextState : transition.state);
        if (entry != m_stripEdits.cend()) {
            transition.sourceImage = m_image;
            transition.delta = entry->delta;
        }
    }
    return transition;
}
void ImageEditingDocument::prepareHistoryTransition(HistoryTransition& transition,
                                                    const std::function<bool()>& cancelled) {
    if (transition.sourceImage.isNull())
        return;
    const QImage source = std::exchange(transition.sourceImage, {});
    const bool insert = transition.redo == transition.delta.strip.expands();
    transition.result = insert ? insertStrip(source, transition.delta, cancelled)
                               : removeStrip(source, transition.delta.strip, cancelled);
    if (cancelled && cancelled())
        transition.result = {};
}
bool ImageEditingDocument::applyHistoryTransition(HistoryTransition transition) {
    if (m_publishingStrip || m_baseGeneration != transition.generation ||
        baseState() != transition.state || m_image.cacheKey() != transition.sourceKey ||
        m_runtime.documentRevision() != transition.revision ||
        m_runtime.hostHistoryState(transition.redo ? 1 : -1) != transition.nextState)
        return false;
    if (transition.state == transition.nextState)
        return transition.redo ? m_runtime.redo() : m_runtime.undo();
    if (transition.result.isNull())
        return false;

    const auto sources = baseImageSources(transition.result);
    const QPointer<ImageEditingDocument> lifetime(this);
    m_publishingStrip = true;
    const bool applied =
        m_runtime.travelHostStripHistory(transition.redo, transition.nextState, sources, [&] {
            m_image = std::move(transition.result);
            m_baseSources = sources;
            ++m_baseGeneration;
            m_exportCache = {};
        });
    if (lifetime) {
        m_publishingStrip = false;
        if (applied)
            notifyBaseImageChanged();
    }
    return applied;
}
bool ImageEditingDocument::travel(bool redo) {
    auto transition = historyTransition(redo);
    prepareHistoryTransition(transition);
    return applyHistoryTransition(std::move(transition));
}
void ImageEditingDocument::pruneStripEdits() {
    if (m_runtime.canRedo())
        return;
    QSet<quint64> retained;
    auto entry = m_stripEdits.constFind(baseState());
    while (entry != m_stripEdits.cend()) {
        retained.insert(entry.key());
        entry = m_stripEdits.constFind(entry->before);
    }
    for (auto it = m_stripEdits.begin(); it != m_stripEdits.end();)
        if (!retained.contains(it.key()))
            it = m_stripEdits.erase(it);
        else
            ++it;
}
bool ImageEditingDocument::undo() {
    return travel(false);
}
bool ImageEditingDocument::redo() {
    return travel(true);
}
void ImageEditingDocument::updateSources() {
    m_exportCache = {};
    m_baseSources = baseImageSources(m_image);
    m_runtime.setBaseImageSources(m_baseSources);
}
QList<SnowCanvasBaseImageSource> ImageEditingDocument::baseImageSources() const {
    return m_baseSources;
}
QList<SnowCanvasBaseImageSource> ImageEditingDocument::baseImageSources(const QImage& image) const {
    const auto bounds = boundsForPixelSize(image.size());
    auto sources = exteriorSamplingSources(m_samplingSources, bounds);
    sources.append({image, bounds, {}});
    return sources;
}
void ImageEditingDocument::notifyBaseImageChanged() {
    const QPointer<ImageEditingDocument> lifetime(this);
    emit baseImageChanged();
    if (lifetime)
        emit changed();
}
QByteArray ImageEditingDocument::checkpoint() const {
    const QByteArray bytes = m_runtime.documentCheckpoint();
    if (bytes.isEmpty())
        return QByteArrayLiteral("unserializable:") +
               QByteArray::number(m_runtime.documentRevision()) + ":" +
               QByteArray::number(baseState());
    const auto state = baseState();
    if (!m_checkpointContent.isEmpty() && bytes.constData() == m_checkpointContent.constData() &&
        state == m_checkpointBaseState)
        return m_checkpoint;
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(bytes);
    hash.addData(QByteArray::number(state));
    m_checkpoint = hash.result();
    // Share the runtime's bounded cache; retaining the bytes also makes identity comparisons
    // safe when a different runtime happens to have the same document revision.
    m_checkpointContent = bytes.size() <= 16 * 1024 * 1024 ? bytes : QByteArray{};
    m_checkpointBaseState = state;
    return m_checkpoint;
}
bool ImageEditingDocument::dirty() const {
    return !m_image.isNull() && checkpoint() != m_saved;
}
void ImageEditingDocument::markExported(QByteArray checkpoint) {
    m_saved = std::move(checkpoint);
    emit changed();
}
ScreenshotExportSource ImageEditingDocument::exportSource(QString* error) const {
    if (error)
        error->clear();
    if (m_image.isNull())
        return {};
    if (!m_runtime.hasDocumentContent()) {
        m_exportCache = {};
        return ScreenshotExportSource::fromImage(m_image);
    }
    const auto content = checkpoint();
    const auto smartEraseKey = m_runtime.smartEraseSnapshot().cacheKey();
    if (m_exportCache.source.isValid() && m_exportCache.checkpoint == content &&
        m_exportCache.smartEraseKey == smartEraseKey)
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
        m_exportCache = {content, smartEraseKey, output};
    return output;
}

ImageEditingSource ImageEditingDocument::snapshot() const {
    ImageEditingSource result;
    result.image = m_image;
    result.originalFileName = m_originalFileName;
    result.canvasRect = bounds();
    result.canvasSession = m_runtime.serializeDocumentSnapshot();
    if (result.canvasSession.isEmpty())
        result.error = QCoreApplication::translate(
            "ImageEditingWindow", "The editing content could not be prepared for export");
    result.smartErase = m_runtime.smartEraseSnapshot();
    result.samplingSources = baseImageSources();
    return result;
}
} // namespace snow_shot::presentation
