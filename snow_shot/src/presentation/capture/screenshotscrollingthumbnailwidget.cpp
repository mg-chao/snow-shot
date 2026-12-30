#include "snow_draw_qt/snow_canvas_image.h"
#include "snow_shot/presentation/screenshotscrollingthumbnailwidget.h"
#include "screenshotscrollingperfinstrumentation.h"

#include "widgets/scroll_area.h"
#include "snow_shot/platform/windowcaptureexclusion.h"

#include <QEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPaintEvent>
#include <QResizeEvent>
#include <QScrollBar>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QWheelEvent>
#include <QtMath>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace {
constexpr int kThumbnailExtent = 128;
constexpr int kPreviewTileSpan = 256;
constexpr int kHandleHitRadius = 9;
constexpr int kHandleThickness = 4;
constexpr int kHandleStrokeWidth = 2;
constexpr int kHandleTabExtent = 30;
constexpr int kAutoScrollMargin = 18;
constexpr int kAutoScrollStep = 20;

bool horizontal(ScreenshotScrollingRecognitionMode mode) {
    return mode == ScreenshotScrollingRecognitionMode::Horizontal;
}

int axisExtent(QSize size, ScreenshotScrollingRecognitionMode mode) {
    return horizontal(mode) ? size.width() : size.height();
}

int crossExtent(QSize size, ScreenshotScrollingRecognitionMode mode) {
    return horizontal(mode) ? size.height() : size.width();
}

qreal thumbnailScale(ScreenshotScrollingRecognitionMode mode, QSize source, QSize viewport,
                     int maximumExtent) {
    if (source.isEmpty())
        return 1.0;
    const qreal crossScale = qreal(kThumbnailExtent) / crossExtent(source, mode);
    const int captureExtent = axisExtent(viewport, mode);
    return captureExtent > 0 ? std::min(crossScale, qreal(maximumExtent) / captureExtent)
                             : crossScale;
}

QSize thumbnailSize(ScreenshotScrollingRecognitionMode mode, QSize source, qreal scale,
                    int maximumExtent) {
    const int extent = std::clamp(qCeil(axisExtent(source, mode) * scale), 1, maximumExtent);
    const int cross =
        source.isEmpty() ? kThumbnailExtent : std::max(1, qCeil(crossExtent(source, mode) * scale));
    return horizontal(mode) ? QSize(extent, cross) : QSize(cross, extent);
}

int imageExtent(const QImage& image, ScreenshotScrollingRecognitionMode mode) {
    return horizontal(mode) ? image.width() : image.height();
}

int imageCrossExtent(const QImage& image, ScreenshotScrollingRecognitionMode mode) {
    return horizontal(mode) ? image.height() : image.width();
}

void copyPreviewSpan(const QImage& source, int sourceStart, QImage& destination,
                     int destinationStart, int span, ScreenshotScrollingRecognitionMode mode) {
    if (!horizontal(mode)) {
        constexpr size_t rowBytes = static_cast<size_t>(kThumbnailExtent) * 4;
        for (int row = 0; row < span; ++row) {
            std::memcpy(destination.scanLine(destinationStart + row),
                        source.constScanLine(sourceStart + row), rowBytes);
        }
        return;
    }

    const size_t bytes = static_cast<size_t>(span) * 4;
    for (int row = 0; row < kThumbnailExtent; ++row) {
        std::memcpy(destination.scanLine(row) + destinationStart * 4,
                    source.constScanLine(row) + sourceStart * 4, bytes);
    }
}
} // namespace

QSize ScreenshotScrollingThumbnailWidget::initialSize(ScreenshotScrollingRecognitionMode mode,
                                                      QSize viewportSize, int maximumExtent) {
    return thumbnailSize(mode, viewportSize,
                         thumbnailScale(mode, viewportSize, viewportSize, maximumExtent),
                         maximumExtent);
}

ScreenshotScrollingThumbnailWidget::ScreenshotScrollingThumbnailWidget(QWidget& parent)
    : QWidget(&parent) {
    setObjectName(QStringLiteral("screenshot-scrolling-thumbnail"));
    snow_shot::platform::prepareWindowForCaptureExclusion(this);
    setAttribute(Qt::WA_OpaquePaintEvent, false);
    setMouseTracking(true);
    setFocusPolicy(Qt::NoFocus);

    createScrollBar();
    updateWidgetMetrics();
}

void ScreenshotScrollingThumbnailWidget::createScrollBar() {
    delete m_scrollBar;
    // AdScrollBar fixes the cross-axis size in its constructor; changing the base orientation
    // leaves those constraints attached to the old axis.
    m_scrollBar =
        new adqt::widgets::AdScrollBar(horizontal(m_mode) ? Qt::Horizontal : Qt::Vertical, this);
    m_scrollBar->setFocusPolicy(Qt::NoFocus);
    m_scrollBar->hide();
    m_scrollBar->installEventFilter(this);
    connect(m_scrollBar, &QScrollBar::valueChanged, this, [this]() {
        m_scrollRemainder = 0;
        updateHover();
        update();
    });
}

void ScreenshotScrollingThumbnailWidget::releaseNativeSurface() {
    hide();
    destroy(true, true);
}

void ScreenshotScrollingThumbnailWidget::reset(ScreenshotScrollingCropMapper cropMapper) {
    clearHover();
    cancelDrag();
    m_cropMapper = std::move(cropMapper);
    m_previewTiles.clear();
    m_previewExtent = 0;
    m_tileDirection = TileDirection::None;
    m_sourceSize = {};
    if (!m_captureViewportSizeConfigured) {
        m_captureViewportSize = {};
    }
    m_viewportStart = 0;
    m_trim = {};
    if (m_scrollBar != nullptr) {
        m_scrollBar->setRange(0, 0);
        m_scrollBar->setValue(0);
        m_scrollBar->hide();
    }
    updateWidgetMetrics();
    update();
}

void ScreenshotScrollingThumbnailWidget::cancelDrag() {
    if (m_drag) {
        m_drag.reset();
        if (QWidget::mouseGrabber() == this) {
            releaseMouse();
        }
    }
    unsetCursor();
}

bool ScreenshotScrollingThumbnailWidget::event(QEvent* event) {
    if (event->type() == QEvent::Hide || event->type() == QEvent::WindowDeactivate ||
        event->type() == QEvent::UngrabMouse) {
        cancelDrag();
        clearHover();
    } else if (event->type() == QEvent::Move && !m_drag) {
        // A layout change invalidates ordinary hover, but a drag follows the source edge.
        clearHover();
    }
    return QWidget::event(event);
}

bool ScreenshotScrollingThumbnailWidget::eventFilter(QObject* watched, QEvent* event) {
    if (watched == m_scrollBar && event->type() == QEvent::Enter && !m_drag) {
        clearHover();
    }
    return QWidget::eventFilter(watched, event);
}

void ScreenshotScrollingThumbnailWidget::setRecognitionMode(
    ScreenshotScrollingRecognitionMode mode) {
    if (m_mode == mode) {
        return;
    }
    reset();
    m_mode = mode;
    createScrollBar();
    updateWidgetMetrics();
}

void ScreenshotScrollingThumbnailWidget::setMaximumPreviewHeight(int height) {
    setMaximumPreviewExtent(height);
}

void ScreenshotScrollingThumbnailWidget::setMaximumPreviewExtent(int extent) {
    const int clamped = std::max(1, extent);
    if (m_maximumPreviewExtent == clamped) {
        return;
    }
    m_maximumPreviewExtent = clamped;
    updateWidgetMetrics();
}

void ScreenshotScrollingThumbnailWidget::setCaptureViewportSize(const QSize& size) {
    const QSize viewport = size.isEmpty() ? QSize() : size;
    m_captureViewportSizeConfigured = !viewport.isEmpty();
    if (m_captureViewportSize == viewport) {
        return;
    }
    clearHover();
    m_captureViewportSize = viewport;
    updateWidgetMetrics();
}

void ScreenshotScrollingThumbnailWidget::applyPreview(
    const ScreenshotScrollingPreviewUpdate& preview, ScreenshotScrollingTrimRange trim) {
    if (!preview.patch) {
        if (preview.sourceSize == m_sourceSize)
            setViewportStart(preview.viewportStart);
        return;
    }

    const auto& patch = *preview.patch;
    if (preview.sourceSize.isEmpty() || patch.image.isNull())
        return;

    const int prepended = preview.prependedExtent(m_mode, m_sourceSize);
    switch (patch.change) {
    case ScreenshotScrollingStitchChange::Replace:
        if (m_drag) {
            cancelDrag();
            clearHover();
        }
        replacePreview(patch.image);
        break;
    case ScreenshotScrollingStitchChange::Append:
        discardPreviewBack(patch.replacedExtent);
        appendPreview(patch.image);
        break;
    case ScreenshotScrollingStitchChange::Prepend:
        if (m_drag)
            m_drag->startBoundary += prepended;
        discardPreviewFront(patch.replacedExtent);
        prependPreview(patch.image);
        break;
    }
    m_sourceSize = preview.sourceSize;
    m_viewportStart = preview.viewportStart;
    m_trim = trim;
    if (m_captureViewportSize.isEmpty())
        m_captureViewportSize = m_sourceSize;
    updateWidgetMetrics(prepended);
}

void ScreenshotScrollingThumbnailWidget::setViewportStart(int viewportStart) {
    if (!hasPreview()) {
        return;
    }
    const int start = std::clamp(viewportStart, 0, sourceExtent() - captureExtent());
    if (start == m_viewportStart) {
        return;
    }

    const QRectF previous = highlightedPreviewRect();
    const int previousOffset = m_scrollBar->value();
    m_viewportStart = start;
    ensureViewportVisible();
    if (m_scrollBar->value() != previousOffset) {
        m_scrollRemainder = 0;
        updateHover();
        update();
    } else {
        update(previous.united(highlightedPreviewRect()).toAlignedRect());
    }
}

bool ScreenshotScrollingThumbnailWidget::hasPreview() const {
    return m_previewExtent > 0 && !m_previewTiles.empty();
}

void ScreenshotScrollingThumbnailWidget::replacePreview(const QImage& image) {
    SNOW_SCROLL_DETAIL_SCOPE(ThumbnailTiles);
    m_previewTiles.clear();
    m_previewExtent = 0;
    m_tileDirection = TileDirection::None;
    if (image.isNull() || imageCrossExtent(image, m_mode) != kThumbnailExtent) {
        return;
    }
    const QImage normalized = image.format() == QImage::Format_RGBA8888
                                  ? image
                                  : snowCanvasConvertImage(image, QImage::Format_RGBA8888);
    if (normalized.isNull()) {
        return;
    }
    const int extent = imageExtent(normalized, m_mode);
    for (int start = 0; start < extent; start += kPreviewTileSpan) {
        const int span = std::min(kPreviewTileSpan, extent - start);
        QImage tile =
            horizontal(m_mode)
                ? snowCanvasCopyImage(normalized, QRect(start, 0, span, kThumbnailExtent))
                : snowCanvasCopyImage(normalized, QRect(0, start, kThumbnailExtent, span));
        if (tile.isNull()) {
            m_previewTiles.clear();
            m_previewExtent = 0;
            return;
        }
        m_previewTiles.push_back({std::move(tile), 0, span, start});
        m_previewExtent += span;
    }
}

void ScreenshotScrollingThumbnailWidget::discardPreviewBack(int span) {
    int remaining = std::clamp(span, 0, m_previewExtent);
    m_previewExtent -= remaining;
    while (remaining > 0 && !m_previewTiles.empty()) {
        PreviewTile& tile = m_previewTiles.back();
        if (remaining >= tile.spanCount) {
            remaining -= tile.spanCount;
            m_previewTiles.pop_back();
        } else {
            tile.spanCount -= remaining;
            remaining = 0;
        }
    }
}

void ScreenshotScrollingThumbnailWidget::discardPreviewFront(int span) {
    int remaining = std::clamp(span, 0, m_previewExtent);
    m_previewExtent -= remaining;
    while (remaining > 0 && !m_previewTiles.empty()) {
        PreviewTile& tile = m_previewTiles.front();
        if (remaining >= tile.spanCount) {
            remaining -= tile.spanCount;
            m_previewTiles.pop_front();
        } else {
            tile.firstSpan += remaining;
            tile.firstPosition += remaining;
            tile.spanCount -= remaining;
            remaining = 0;
        }
    }
}

void ScreenshotScrollingThumbnailWidget::prepareTileDirection(TileDirection direction) {
    if (m_tileDirection == direction) {
        return;
    }
    compactActiveTile();
    m_tileDirection = direction;
}

void ScreenshotScrollingThumbnailWidget::compactActiveTile() {
    if (m_previewTiles.empty() || m_tileDirection == TileDirection::None) {
        return;
    }
    PreviewTile& tile =
        m_tileDirection == TileDirection::Append ? m_previewTiles.back() : m_previewTiles.front();
    if (tile.firstSpan == 0 && tile.spanCount == imageExtent(tile.image, m_mode)) {
        return;
    }
    QImage compacted =
        horizontal(m_mode)
            ? snowCanvasCopyImage(tile.image,
                                  QRect(tile.firstSpan, 0, tile.spanCount, kThumbnailExtent))
            : snowCanvasCopyImage(tile.image,
                                  QRect(0, tile.firstSpan, kThumbnailExtent, tile.spanCount));
    if (!compacted.isNull()) {
        tile.image = std::move(compacted);
        tile.firstSpan = 0;
    }
}

void ScreenshotScrollingThumbnailWidget::appendPreview(const QImage& image) {
    SNOW_SCROLL_DETAIL_SCOPE(ThumbnailTiles);
    if (image.isNull() || imageCrossExtent(image, m_mode) != kThumbnailExtent) {
        return;
    }
    const QImage normalized = image.format() == QImage::Format_RGBA8888
                                  ? image
                                  : snowCanvasConvertImage(image, QImage::Format_RGBA8888);
    if (normalized.isNull()) {
        return;
    }
    prepareTileDirection(TileDirection::Append);
    int sourceStart = 0;
    const int sourceExtentValue = imageExtent(normalized, m_mode);
    while (sourceStart < sourceExtentValue) {
        if (m_previewTiles.empty() ||
            imageExtent(m_previewTiles.back().image, m_mode) != kPreviewTileSpan ||
            m_previewTiles.back().firstSpan + m_previewTiles.back().spanCount >= kPreviewTileSpan) {
            QImage tile(horizontal(m_mode) ? QSize(kPreviewTileSpan, kThumbnailExtent)
                                           : QSize(kThumbnailExtent, kPreviewTileSpan),
                        QImage::Format_RGBA8888);
            if (tile.isNull()) {
                return;
            }
            const qint64 firstPosition =
                m_previewTiles.empty()
                    ? 0
                    : m_previewTiles.back().firstPosition + m_previewTiles.back().spanCount;
            m_previewTiles.push_back({std::move(tile), 0, 0, firstPosition});
        }
        PreviewTile& tile = m_previewTiles.back();
        const int destinationStart = tile.firstSpan + tile.spanCount;
        const int span =
            std::min(kPreviewTileSpan - destinationStart, sourceExtentValue - sourceStart);
        copyPreviewSpan(normalized, sourceStart, tile.image, destinationStart, span, m_mode);
        tile.spanCount += span;
        sourceStart += span;
        m_previewExtent += span;
    }
}

void ScreenshotScrollingThumbnailWidget::prependPreview(const QImage& image) {
    SNOW_SCROLL_DETAIL_SCOPE(ThumbnailTiles);
    if (image.isNull() || imageCrossExtent(image, m_mode) != kThumbnailExtent) {
        return;
    }
    const QImage normalized = image.format() == QImage::Format_RGBA8888
                                  ? image
                                  : snowCanvasConvertImage(image, QImage::Format_RGBA8888);
    if (normalized.isNull()) {
        return;
    }
    prepareTileDirection(TileDirection::Prepend);
    int remaining = imageExtent(normalized, m_mode);
    while (remaining > 0) {
        if (m_previewTiles.empty() ||
            imageExtent(m_previewTiles.front().image, m_mode) != kPreviewTileSpan ||
            m_previewTiles.front().firstSpan == 0) {
            QImage tile(horizontal(m_mode) ? QSize(kPreviewTileSpan, kThumbnailExtent)
                                           : QSize(kThumbnailExtent, kPreviewTileSpan),
                        QImage::Format_RGBA8888);
            if (tile.isNull()) {
                return;
            }
            const qint64 firstPosition =
                m_previewTiles.empty() ? 0 : m_previewTiles.front().firstPosition;
            m_previewTiles.push_front({std::move(tile), kPreviewTileSpan, 0, firstPosition});
        }
        PreviewTile& tile = m_previewTiles.front();
        const int span = std::min(tile.firstSpan, remaining);
        const int sourceStart = remaining - span;
        const int destinationStart = tile.firstSpan - span;
        copyPreviewSpan(normalized, sourceStart, tile.image, destinationStart, span, m_mode);
        tile.firstSpan = destinationStart;
        tile.spanCount += span;
        tile.firstPosition -= span;
        remaining -= span;
        m_previewExtent += span;
    }
}

void ScreenshotScrollingThumbnailWidget::drawPreviewTiles(QPainter& painter,
                                                          const QRectF& imageTarget,
                                                          const QRectF& visibleRect) const {
    SNOW_SCROLL_DETAIL_SCOPE(ThumbnailTilePaint);
    if (visibleRect.isEmpty()) {
        return;
    }
    const qreal tileScale = (horizontal(m_mode) ? imageTarget.width() : imageTarget.height()) /
                            static_cast<qreal>(m_previewExtent);
    const qint64 firstPosition = m_previewTiles.front().firstPosition;
    const qreal targetStart = horizontal(m_mode) ? imageTarget.left() : imageTarget.top();
    const qreal visibleStart = horizontal(m_mode) ? visibleRect.left() : visibleRect.top();
    const qreal visibleEnd = horizontal(m_mode) ? visibleRect.right() : visibleRect.bottom();
    const qreal firstVisibleSpan =
        static_cast<qreal>(firstPosition) + (visibleStart - targetStart) / tileScale;
    const qreal lastVisibleSpan =
        static_cast<qreal>(firstPosition) + (visibleEnd - targetStart) / tileScale;
    auto iterator = std::lower_bound(m_previewTiles.begin(), m_previewTiles.end(), firstVisibleSpan,
                                     [](const PreviewTile& tile, qreal position) {
                                         return static_cast<qreal>(tile.firstPosition +
                                                                   tile.spanCount) <= position;
                                     });
    for (; iterator != m_previewTiles.end() &&
           static_cast<qreal>(iterator->firstPosition) < lastVisibleSpan;
         ++iterator) {
        const PreviewTile& tile = *iterator;
        const qreal previewStart = static_cast<qreal>(tile.firstPosition - firstPosition);
        const QRectF target =
            horizontal(m_mode)
                ? QRectF(imageTarget.left() + previewStart * tileScale, imageTarget.top(),
                         tile.spanCount * tileScale, imageTarget.height())
                : QRectF(imageTarget.left(), imageTarget.top() + previewStart * tileScale,
                         imageTarget.width(), tile.spanCount * tileScale);
        if (target.intersects(visibleRect)) {
            const QRectF source = horizontal(m_mode)
                                      ? QRectF(tile.firstSpan, 0, tile.spanCount, kThumbnailExtent)
                                      : QRectF(0, tile.firstSpan, kThumbnailExtent, tile.spanCount);
            painter.drawImage(target, tile.image, source);
        }
    }
}

#if defined(SNOW_SHOT_BENCH_INTERNALS)
QImage ScreenshotScrollingThumbnailWidget::previewImageForTesting() const {
    if (!hasPreview()) {
        return {};
    }
    QImage output(horizontal(m_mode) ? QSize(m_previewExtent, kThumbnailExtent)
                                     : QSize(kThumbnailExtent, m_previewExtent),
                  QImage::Format_RGBA8888);
    if (output.isNull()) {
        return {};
    }
    int targetStart = 0;
    for (const PreviewTile& tile : m_previewTiles) {
        copyPreviewSpan(tile.image, tile.firstSpan, output, targetStart, tile.spanCount, m_mode);
        targetStart += tile.spanCount;
    }
    return output;
}

qsizetype ScreenshotScrollingThumbnailWidget::previewLogicalBytesForTesting() const {
    return static_cast<qsizetype>(m_previewExtent) * kThumbnailExtent * 4;
}

qsizetype ScreenshotScrollingThumbnailWidget::previewAllocatedBytesForTesting() const {
    qsizetype bytes = 0;
    for (const PreviewTile& tile : m_previewTiles) {
        bytes += tile.image.sizeInBytes();
    }
    return bytes;
}

QRect ScreenshotScrollingThumbnailWidget::highlightedRowsForTesting() const {
    return highlightedSourceRect();
}

QRectF ScreenshotScrollingThumbnailWidget::hoverPreviewRectForTesting() const {
    return m_hoverPreviewRect;
}

QRect ScreenshotScrollingThumbnailWidget::hoverSourceRectForTesting() const {
    return m_hoverSourceRect;
}
#endif

int ScreenshotScrollingThumbnailWidget::trimTop() const {
    return m_trim.top;
}

int ScreenshotScrollingThumbnailWidget::trimBottom() const {
    return m_trim.bottom;
}

QRect ScreenshotScrollingThumbnailWidget::previewRect() const {
    return rect();
}

qreal ScreenshotScrollingThumbnailWidget::imageScale() const {
    return hasPreview()
               ? thumbnailScale(m_mode, m_sourceSize, m_captureViewportSize, m_maximumPreviewExtent)
               : 1.0;
}

QRectF ScreenshotScrollingThumbnailWidget::imageTargetRect() const {
    const qreal scale = imageScale();
    const qreal viewportExtent = horizontal(m_mode) ? width() : height();
    const qreal maximumOffset = std::max(0.0, sourceExtent() * scale - viewportExtent);
    // The scrollbar is in source pixels. Clamp the final partial pixel at the raster edge.
    const qreal offset = std::min(m_scrollBar->value() * scale, maximumOffset);
    const QPointF origin = horizontal(m_mode) ? QPointF(-offset, 0) : QPointF(0, -offset);
    return QRectF(origin, QSizeF(m_sourceSize) * scale);
}

int ScreenshotScrollingThumbnailWidget::sourceExtent() const {
    return axisExtent(m_sourceSize, m_mode);
}

int ScreenshotScrollingThumbnailWidget::captureExtent() const {
    return std::max(0, std::min(axisExtent(m_captureViewportSize, m_mode), sourceExtent()));
}

QRect ScreenshotScrollingThumbnailWidget::highlightedSourceRect() const {
    const int extent = captureExtent();
    if (extent == 0) {
        return {};
    }
    return horizontal(m_mode) ? QRect(m_viewportStart, 0, extent, m_sourceSize.height())
                              : QRect(0, m_viewportStart, m_sourceSize.width(), extent);
}

QRectF ScreenshotScrollingThumbnailWidget::highlightedPreviewRect() const {
    const QRect source = highlightedSourceRect();
    const qreal scale = imageScale();
    return {imageTargetRect().topLeft() + QPointF(source.topLeft()) * scale,
            QSizeF(source.size()) * scale};
}

void ScreenshotScrollingThumbnailWidget::ensureViewportVisible() {
    if (!hasPreview() || m_drag || m_scrollBar->isSliderDown()) {
        return;
    }
    const int first = m_viewportStart + captureExtent() - m_scrollBar->pageStep();
    const QSignalBlocker blocker(m_scrollBar);
    m_scrollBar->setValue(std::clamp(m_scrollBar->value(), first, m_viewportStart));
}

void ScreenshotScrollingThumbnailWidget::scrollByPreviewPixels(qreal delta) {
    // Keep fractional source pixels across events, but discard overscroll at either edge.
    const qreal target = std::clamp(m_scrollBar->value() + m_scrollRemainder + delta / imageScale(),
                                    0.0, qreal(m_scrollBar->maximum()));
    const int value = qRound(target);
    m_scrollBar->setValue(value);
    m_scrollRemainder = target - value;
}

int ScreenshotScrollingThumbnailWidget::previewPosition(const QPointF& position) const {
    return qRound(horizontal(m_mode) ? position.x() : position.y());
}

int ScreenshotScrollingThumbnailWidget::handlePosition(int sourcePosition) const {
    const QRectF target = imageTargetRect();
    const qreal origin = horizontal(m_mode) ? target.left() : target.top();
    const qreal position = origin + static_cast<qreal>(sourcePosition) * imageScale();
    if (hasPreview() && sourcePosition == sourceExtent()) {
        // Match the rounded-up widget extent before selecting the last pixel of the image.
        return qCeil(position) - 1;
    }
    return qRound(position);
}

int ScreenshotScrollingThumbnailWidget::sourcePositionForPreviewPosition(int position) const {
    if (!hasPreview()) {
        return 0;
    }
    const qreal scale = imageScale();
    if (scale <= 0.0) {
        return 0;
    }
    const QRectF target = imageTargetRect();
    const qreal start = horizontal(m_mode) ? target.left() : target.top();
    return std::clamp(qRound((position - start) / scale), 0, sourceExtent());
}

bool ScreenshotScrollingThumbnailWidget::isTrimHandleAtPosition(int position) const {
    return hasPreview() && (std::abs(position - handlePosition(m_trim.top)) <= kHandleHitRadius ||
                            std::abs(position - handlePosition(m_trim.bottom)) <= kHandleHitRadius);
}

void ScreenshotScrollingThumbnailWidget::updateWidgetMetrics(int prependedExtent) {
    SNOW_SCROLL_DETAIL_SCOPE(ThumbnailMetrics);
    const QScopedValueRollback<bool> metricsGuard(m_updatingMetrics, true);
    m_scrollRemainder = 0;
    const QSize size = thumbnailSize(m_mode, hasPreview() ? m_sourceSize : QSize(), imageScale(),
                                     m_maximumPreviewExtent);
    setFixedSize(size);
    const int extent = axisExtent(size, m_mode);
    const qreal scale = imageScale();
    // Invert the cross-axis scale with integer arithmetic so exact fits stay exact.
    // When the length limit sets the scale instead, one page fits the capture.
    const qint64 pageAtCrossScale =
        qint64(extent) * crossExtent(m_sourceSize, m_mode) / kThumbnailExtent;
    const int page = hasPreview() ? static_cast<int>(std::clamp<qint64>(
                                        pageAtCrossScale, captureExtent(), sourceExtent()))
                                  : 0;
    const int maximum = std::max(0, sourceExtent() - page);
    {
        const QSignalBlocker blocker(m_scrollBar);
        m_scrollBar->setRange(0, maximum);
        m_scrollBar->setPageStep(page);
        m_scrollBar->setSingleStep(std::max(1, qRound(24 / scale)));
        // A frame queued before a drag can shift the source origin. Keep the
        // content under the pointer fixed, excluding any repainted overlap.
        if (m_drag && prependedExtent > 0)
            m_scrollBar->setValue(m_scrollBar->value() + prependedExtent);
        m_scrollBar->setVisible(maximum > 0);
    }
    updateScrollBarGeometry();
    m_viewportStart = std::clamp(m_viewportStart, 0, std::max(0, sourceExtent() - captureExtent()));
    ensureViewportVisible();
    updateHover();
    update();
}

void ScreenshotScrollingThumbnailWidget::updateScrollBarGeometry() {
    if (m_scrollBar != nullptr) {
        m_scrollBar->setOverlayBounds(rect());
    }
}

void ScreenshotScrollingThumbnailWidget::paintEvent(QPaintEvent* event) {
    QPainter painter(this);
    painter.fillRect(rect(), Qt::black);
    if (!hasPreview()) {
        return;
    }

    const QRect viewport = previewRect();
    const qreal scale = imageScale();
    const QRectF imageTarget = imageTargetRect();
    painter.save();
    painter.setClipRect(viewport);
    drawPreviewTiles(painter, imageTarget, viewport.intersected(event->rect()));

    // Draw the tiles once. The capture and trim masks independently shade their outer bands.
    const auto maskOutside = [&](int start, int end, int opacity) {
        const QColor mask(0, 0, 0, opacity);
        if (start > 0) {
            QRectF leading = imageTarget;
            if (horizontal(m_mode))
                leading.setWidth(start * scale);
            else
                leading.setHeight(start * scale);
            painter.fillRect(leading, mask);
        }
        if (end < sourceExtent()) {
            QRectF trailing = imageTarget;
            if (horizontal(m_mode))
                trailing.setLeft(imageTarget.left() + end * scale);
            else
                trailing.setTop(imageTarget.top() + end * scale);
            painter.fillRect(trailing, mask);
        }
    };
    maskOutside(m_viewportStart, m_viewportStart + captureExtent(), 132);
    maskOutside(m_trim.top, m_trim.bottom, 178);
    if (!m_hoverPreviewRect.isEmpty()) {
        painter.fillRect(m_hoverPreviewRect, QColor(22, 119, 255, 64));
    }
    drawTrimHandle(painter, handlePosition(m_trim.top), true);
    drawTrimHandle(painter, handlePosition(m_trim.bottom), false);
    painter.restore();
}

void ScreenshotScrollingThumbnailWidget::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    updateScrollBarGeometry();
    if (!m_updatingMetrics) {
        updateHover();
    }
}

void ScreenshotScrollingThumbnailWidget::leaveEvent(QEvent* event) {
    if (!m_drag) {
        clearHover();
        unsetCursor();
    }
    QWidget::leaveEvent(event);
}

void ScreenshotScrollingThumbnailWidget::mousePressEvent(QMouseEvent* event) {
    if (event == nullptr || event->button() != Qt::LeftButton || !hasPreview()) {
        QWidget::mousePressEvent(event);
        return;
    }
    const int position = previewPosition(event->position());
    const int headDistance = std::abs(position - handlePosition(m_trim.top));
    const int tailDistance = std::abs(position - handlePosition(m_trim.bottom));
    if (isTrimHandleAtPosition(position)) {
        const bool head = headDistance <= tailDistance;
        m_drag =
            TrimDrag{head ? ScreenshotScrollingTrimEdge::Head : ScreenshotScrollingTrimEdge::Tail,
                     head ? m_trim.top : m_trim.bottom, position, event->globalPosition()};
        m_hoverPosition = event->position();
        setCursor(horizontal(m_mode) ? Qt::SizeHorCursor : Qt::SizeVerCursor);
        grabMouse();
        updateHover();
        event->accept();
        return;
    }
    QWidget::mousePressEvent(event);
}

void ScreenshotScrollingThumbnailWidget::mouseMoveEvent(QMouseEvent* event) {
    if (event == nullptr) {
        QWidget::mouseMoveEvent(event);
        return;
    }
    const int position = previewPosition(event->position());
    if (m_drag && !event->buttons().testFlag(Qt::LeftButton)) {
        cancelDrag();
    }
    updateCursorForPosition(position);
    if (!m_drag) {
        if (event->buttons() == Qt::NoButton) {
            m_hoverPosition = event->position();
            updateHover();
        } else {
            clearHover();
        }
        QWidget::mouseMoveEvent(event);
        return;
    }
    m_hoverPosition = event->position();
    updateTrim(*event);
    event->accept();
}

void ScreenshotScrollingThumbnailWidget::mouseReleaseEvent(QMouseEvent* event) {
    if (event != nullptr && event->button() == Qt::LeftButton && m_drag) {
        const int position = previewPosition(event->position());
        updateTrim(*event);
        m_drag.reset();
        releaseMouse();
        updateCursorForPosition(position);
        m_hoverPosition = event->position();
        updateHover();
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void ScreenshotScrollingThumbnailWidget::wheelEvent(QWheelEvent* event) {
    if (event != nullptr && m_scrollBar != nullptr && m_scrollBar->isVisible()) {
        qreal delta = horizontal(m_mode) ? event->pixelDelta().x() : event->pixelDelta().y();
        if (delta == 0) {
            delta = event->pixelDelta().y();
        }
        if (delta == 0) {
            delta = (horizontal(m_mode) && event->angleDelta().x() != 0)
                        ? event->angleDelta().x() / 2.0
                        : event->angleDelta().y() / 2.0;
        }
        if (delta != 0) {
            scrollByPreviewPixels(-delta);
            event->accept();
            return;
        }
    }
    QWidget::wheelEvent(event);
}

void ScreenshotScrollingThumbnailWidget::updateCursorForPosition(int position) {
    if (m_drag || isTrimHandleAtPosition(position)) {
        setCursor(horizontal(m_mode) ? Qt::SizeHorCursor : Qt::SizeVerCursor);
    } else {
        unsetCursor();
    }
}

void ScreenshotScrollingThumbnailWidget::clearHover() {
    m_hoverPosition.reset();
    setHoverRect({}, {});
}

void ScreenshotScrollingThumbnailWidget::setHoverRect(const QRectF& preview, const QRect& source,
                                                      std::optional<int> draggedBoundary) {
    if (m_hoverPreviewRect != preview) {
        const QRectF dirty = m_hoverPreviewRect.united(preview).adjusted(-1.0, -1.0, 1.0, 1.0);
        m_hoverPreviewRect = preview;
        update(dirty.toAlignedRect());
    }
    if (m_hoverSourceRect != source || m_hoverDraggedBoundary != draggedBoundary) {
        m_hoverSourceRect = source;
        m_hoverDraggedBoundary = draggedBoundary;
        emit hoverSourceRectChanged(source, draggedBoundary);
    }
}

void ScreenshotScrollingThumbnailWidget::updateHover() {
    if ((!m_hoverPosition && !m_drag) || !hasPreview() || m_captureViewportSize.isEmpty() ||
        m_sourceSize.isEmpty()) {
        setHoverRect({}, {});
        return;
    }
    const QRectF imageTarget = imageTargetRect();
    const qreal scale = imageScale();
    if (m_drag) {
        const int boundary =
            m_drag->edge == ScreenshotScrollingTrimEdge::Head ? m_trim.top : m_trim.bottom;
        const int captureExtent =
            horizontal(m_mode) ? m_captureViewportSize.width() : m_captureViewportSize.height();
        const int start = boundary - captureExtent / 2;
        const QPoint sourceOrigin = horizontal(m_mode) ? QPoint(start, 0) : QPoint(0, start);
        const QRect source(sourceOrigin, m_captureViewportSize);
        setHoverRect(QRectF(imageTarget.topLeft() + QPointF(sourceOrigin) * scale,
                            QSizeF(m_captureViewportSize) * scale),
                     source, boundary);
        return;
    }
    const QPointF position = *m_hoverPosition;
    const QRectF visible = imageTarget.intersected(QRectF(previewRect()));
    if (!visible.contains(position) || (m_scrollBar != nullptr && m_scrollBar->isVisible() &&
                                        QRectF(m_scrollBar->geometry()).contains(position))) {
        setHoverRect({}, {});
        return;
    }

    const QSize sourceSize(std::min(m_captureViewportSize.width(), m_sourceSize.width()),
                           std::min(m_captureViewportSize.height(), m_sourceSize.height()));
    const QSizeF previewSize = QSizeF(sourceSize) * scale;
    // Clamp in the visible viewport first: a scrolled thumbnail must not select hidden rows.
    const qreal left = std::clamp(position.x() - previewSize.width() / 2.0, visible.left(),
                                  std::max(visible.left(), visible.right() - previewSize.width()));
    const qreal top = std::clamp(position.y() - previewSize.height() / 2.0, visible.top(),
                                 std::max(visible.top(), visible.bottom() - previewSize.height()));
    const QPoint sourceOrigin(std::clamp(qRound((left - imageTarget.left()) / scale), 0,
                                         m_sourceSize.width() - sourceSize.width()),
                              std::clamp(qRound((top - imageTarget.top()) / scale), 0,
                                         m_sourceSize.height() - sourceSize.height()));
    setHoverRect(QRectF(QPointF(left, top), previewSize), QRect(sourceOrigin, sourceSize));
}

void ScreenshotScrollingThumbnailWidget::updateTrim(const QMouseEvent& event) {
    if (!hasPreview() || !m_drag) {
        return;
    }
    if (m_cropMapper) {
        // Keep fractional travel from the press, even when the accepted edge is clamped.
        // A purely lateral move can change the display for the next segment.
        const QPointF step = m_cropMapper(m_drag->lastGlobalPosition, event.globalPosition());
        m_drag->lastGlobalPosition = event.globalPosition();
        const qint64 previous = qRound64(m_drag->physicalTravel);
        m_drag->physicalTravel += horizontal(m_mode) ? step.x() : step.y();
        const qint64 delta = qRound64(m_drag->physicalTravel);
        if (delta == previous)
            return;
        const auto boundary = std::clamp<qint64>(m_drag->startBoundary + delta, 0, sourceExtent());
        emit trimBoundaryMoved(m_drag->edge, static_cast<int>(boundary));
        return;
    }
    const int position = previewPosition(event.position());
    // A stationary release must not auto-scroll again or quantize a rebased boundary.
    if (event.type() == QEvent::MouseButtonRelease && position == m_drag->lastPreviewPosition)
        return;
    m_drag->lastPreviewPosition = position;
    const QRect viewport = previewRect();
    const int start = horizontal(m_mode) ? viewport.left() : viewport.top();
    const int end = horizontal(m_mode) ? viewport.right() : viewport.bottom();
    if (m_scrollBar != nullptr && m_scrollBar->isVisible()) {
        if (position < start + kAutoScrollMargin) {
            scrollByPreviewPixels(-kAutoScrollStep);
        } else if (position > end - kAutoScrollMargin) {
            scrollByPreviewPixels(kAutoScrollStep);
        }
    }
    emit trimBoundaryMoved(m_drag->edge, sourcePositionForPreviewPosition(position));
}

void ScreenshotScrollingThumbnailWidget::drawTrimHandle(QPainter& painter, int position,
                                                        bool head) const {
    const QRect viewport = previewRect();
    const int viewportStart = horizontal(m_mode) ? viewport.left() : viewport.top();
    const int viewportEnd = horizontal(m_mode) ? viewport.right() : viewport.bottom();
    if (position < viewportStart - kHandleHitRadius || position > viewportEnd + kHandleHitRadius) {
        return;
    }
    const int visual = std::clamp(position, viewportStart, viewportEnd);
    const QColor color(QStringLiteral("#faad14"));
    painter.setPen(Qt::NoPen);
    painter.setBrush(color);
    if (horizontal(m_mode)) {
        const int lineWidth = std::min(kHandleStrokeWidth, viewport.width());
        const int lineLeft =
            std::clamp(visual - lineWidth / 2, viewport.left(), viewport.right() - lineWidth + 1);
        painter.fillRect(QRect(lineLeft, viewport.top(), lineWidth, viewport.height()), color);
        const int tabWidth = std::min(kHandleThickness, viewport.width());
        const int tabLeft = std::clamp(head ? visual : visual - tabWidth + 1, viewport.left(),
                                       viewport.right() - tabWidth + 1);
        painter.drawRoundedRect(QRectF(tabLeft, viewport.center().y() - kHandleTabExtent / 2,
                                       tabWidth, kHandleTabExtent),
                                2.0, 2.0);
        return;
    }

    const int lineHeight = std::min(kHandleStrokeWidth, viewport.height());
    const int lineTop =
        std::clamp(visual - lineHeight / 2, viewport.top(), viewport.bottom() - lineHeight + 1);
    painter.fillRect(QRect(viewport.left(), lineTop, viewport.width(), lineHeight), color);
    const int tabHeight = std::min(kHandleThickness, viewport.height());
    const int tabTop = std::clamp(head ? visual : visual - tabHeight + 1, viewport.top(),
                                  viewport.bottom() - tabHeight + 1);
    painter.drawRoundedRect(
        QRectF(viewport.center().x() - kHandleTabExtent / 2, tabTop, kHandleTabExtent, tabHeight),
        2.0, 2.0);
}

void ScreenshotScrollingThumbnailWidget::setTrimRange(ScreenshotScrollingTrimRange trim) {
    if (m_trim == trim) {
        return;
    }
    m_trim = trim;
    if (m_drag && m_cropMapper) {
        // Scroll only as far as needed to keep the accepted edge visible.
        const int edge = m_drag->edge == ScreenshotScrollingTrimEdge::Head ? trim.top : trim.bottom;
        m_scrollBar->setValue(
            std::clamp(m_scrollBar->value(), edge - m_scrollBar->pageStep(), edge));
    }
    updateHover();
    update();
}
