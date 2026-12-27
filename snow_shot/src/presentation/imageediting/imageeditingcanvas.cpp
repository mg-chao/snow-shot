// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/imageeditingcanvas.h"
#include "snow_shot/presentation/imageeditingwindow.h"
#include "snow_shot/presentation/canvasstatusreadout.h"
#include "snow_shot/shortcuts/shortcutresolver.h"
#include "snow_shot/presentation/canvastexteditingpreferences.h"
#include "snow_shot/presentation/screenshotcanvasrenderer.h"
#include "snow_draw_qt/snow_canvas_overlay_style.h"
#include <QPainter>
#include <QFontMetricsF>
#include <QMouseEvent>
#include <QEnterEvent>
#include <QWheelEvent>
#include <QPointer>
#include <QRandomGenerator>
#include <QKeyEvent>
#include <QResizeEvent>
#include <algorithm>
#include <cmath>
#include <utility>

namespace snow_shot::presentation {
namespace {
QString stripDistance(int pixels) {
    return ImageEditingWindow::tr("%1 px").arg(pixels);
}

// Matches the drawing engine's Auto Filter success fill.
constexpr QColor kExpansionFill(0x52, 0xc4, 0x1a, 0x33);
} // namespace

ImageEditingCanvas::ImageEditingCanvas(ImageEditingDocument& document, QWidget* parent)
    : SnowCanvasWidget(document.runtime(), parent), m_document(document),
      m_zoomReadout(new CanvasStatusReadout(this)) {
    bindCanvasTextEditingPreferences(*this);
    setObjectName(QStringLiteral("imageEditingCanvas"));
    setCustomRenderer(this);
    setClearBackgroundEnabled(false);
    setAttribute(Qt::WA_OpaquePaintEvent, false);
    setAutoFillBackground(false);
    setMouseTracking(true);
    setMode(Mode::Pan);
    m_zoomReadout->setObjectName(QStringLiteral("imageEditingZoom"));
    m_zoomReadout->layoutIn(rect());
    connect(&document, &ImageEditingDocument::baseImageChanged, this,
            &ImageEditingCanvas::syncImage);
}
ImageEditingCanvas::~ImageEditingCanvas() {
    setCustomRenderer(nullptr);
}
void ImageEditingCanvas::setMode(Mode mode) {
    m_stripDrag.reset();
    refreshCropPreview();
    m_panning = false;
    m_mode = mode;
    setInteractionEnabled(mode == Mode::Draw);
    restoreModeCursor();
    update();
}
void ImageEditingCanvas::restoreModeCursor() {
    // Host gestures take precedence over tool cursors, including during engine refreshes.
    constexpr auto host = SnowCanvasCursorLayer::Host;
    if (m_panning)
        setCursorForLayer(host, Qt::ClosedHandCursor);
    else if (m_mode == Mode::Draw)
        clearCursorForLayer(host);
    else
        setCursorForLayer(host, m_mode == Mode::Pan ? Qt::OpenHandCursor : Qt::CrossCursor);
}
void ImageEditingCanvas::syncImage(const QTransform& transform) {
    cancelDrag();
    m_zoomReadout->dismiss();
    setContentClip(m_document.bounds());
    setDecorationRenderAreas({m_document.bounds(), m_document.bounds()});
    if (m_viewMode == ViewMode::Initial ||
        (m_viewMode == ViewMode::Fit && !transform.isIdentity())) {
        fit();
    } else {
        m_center = transform.map(m_center);
        if (m_viewMode == ViewMode::ActualSize)
            m_zoom = actualSizeZoom();
        syncCamera();
    }
    update();
}
void ImageEditingCanvas::fit(bool showZoomReadout) {
    const auto bounds = m_document.bounds();
    if (bounds.isEmpty() || width() <= 0 || height() <= 0)
        return;
    m_center = bounds.center();
    m_zoom = std::min(std::max(1, width() - 48) / bounds.width(),
                      std::max(1, height() - 48) / bounds.height());
    m_viewMode = ViewMode::Fit;
    syncCamera(showZoomReadout);
}
void ImageEditingCanvas::actualSize() {
    if (m_document.bounds().isEmpty())
        return;
    m_zoom = actualSizeZoom();
    m_viewMode = ViewMode::ActualSize;
    syncCamera(true);
}
double ImageEditingCanvas::actualSizeZoom() const {
    return m_document.image().width() / m_document.bounds().width() / devicePixelRatioF();
}
void ImageEditingCanvas::syncCamera(bool showZoomReadout) {
    setViewportCamera(m_center.x(), m_center.y(), m_zoom);
    if (!m_document.bounds().isEmpty())
        m_zoomReadout->setScale(m_zoom / actualSizeZoom(), showZoomReadout && m_showImage);
    if (viewportChanged)
        viewportChanged();
}
void ImageEditingCanvas::setRecognitionDisplay(bool active, bool showImage, bool showFiltered) {
    if (m_recognitionActive == active && m_showImage == showImage && m_showFiltered == showFiltered)
        return;
    m_recognitionActive = active;
    m_showImage = showImage;
    m_showFiltered = showFiltered;
    if (!showImage)
        m_zoomReadout->dismiss();
    setCanvasContentVisible(!active);
    update();
}
void ImageEditingCanvas::setRecognitionBackground(QImage image, const QRectF& canvasRect) {
    if (m_recognitionBackground.isNull() && image.isNull())
        return;
    const QRect previous = viewRectForCanvasRect(m_recognitionBackgroundRect, 1);
    m_recognitionBackground = std::move(image);
    m_recognitionBackgroundRect = m_recognitionBackground.isNull() ? QRectF() : canvasRect;
    update(QRegion(previous) | viewRectForCanvasRect(m_recognitionBackgroundRect, 1));
}
QPointF ImageEditingCanvas::pixelAt(QPointF view) const {
    return m_document.imagePixelAt(canvasToViewTransform().inverted().map(view));
}
bool ImageEditingCanvas::event(QEvent* event) {
    switch (event->type()) {
    case QEvent::FocusOut:
    case QEvent::UngrabMouse:
    case QEvent::Hide:
        cancelDrag();
        break;
    case QEvent::LanguageChange:
    case QEvent::FontChange:
        if (m_stripDrag)
            update();
        break;
    default:
        break;
    }
    return SnowCanvasWidget::event(event);
}
void ImageEditingCanvas::mousePressEvent(QMouseEvent* event) {
    const auto previous = stripPreviewDamage();
    m_pointerView = event->position();
    if (event->button() == Qt::MiddleButton ||
        (m_mode == Mode::Pan && event->button() == Qt::LeftButton)) {
        m_stripDrag.reset();
        refreshCropPreview();
        m_panning = true;
        m_last = event->position();
        restoreModeCursor();
        update(previous);
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton && isStripMode(m_mode)) {
        const auto pixel = pixelAt(event->position());
        const auto size = m_document.image().size();
        if (size.isEmpty() || !QRectF(QPointF(), QSizeF(size)).contains(pixel)) {
            update(previous);
            event->accept();
            return;
        }
        const QPoint sample(std::min(qFloor(pixel.x()), size.width() - 1),
                            std::min(qFloor(pixel.y()), size.height() - 1));
        m_stripDrag = StripDrag{pixel, pixel, size, sample};
        if (isCropMode(m_mode)) {
            m_stripDrag->effect = m_cropEffect;
            if (m_cropEffect.style == ImageCropEffect::Style::TornPaper)
                m_stripDrag->seed = QRandomGenerator::global()->generate();
        }
        refreshCropPreview();
        event->accept();
        update(QRegion(previous) | stripPreviewDamage());
        return;
    }
    SnowCanvasWidget::mousePressEvent(event);
}
void ImageEditingCanvas::mouseMoveEvent(QMouseEvent* event) {
    const auto previous = stripPreviewDamage();
    m_pointerView = event->position();
    if (m_panning) {
        if (m_viewMode == ViewMode::Fit)
            m_viewMode = ViewMode::Manual;
        m_center -= (event->position() - m_last) / m_zoom;
        m_last = event->position();
        syncCamera();
        event->accept();
        return;
    }
    if (m_stripDrag) {
        m_stripDrag->last = pixelAt(event->position());
        refreshCropPreview();
        update(QRegion(previous) | stripPreviewDamage());
        event->accept();
        return;
    }
    if (isStripMode(m_mode)) {
        update(QRegion(previous) | stripPreviewDamage());
        event->accept();
        return;
    }
    SnowCanvasWidget::mouseMoveEvent(event);
}
void ImageEditingCanvas::mouseReleaseEvent(QMouseEvent* event) {
    const auto previous = stripPreviewDamage();
    m_pointerView = event->position();
    if (m_panning) {
        cancelDrag();
        event->accept();
        return;
    }
    if (m_stripDrag && event->button() == Qt::LeftButton) {
        auto drag = *m_stripDrag;
        m_stripDrag.reset();
        refreshCropPreview();
        drag.last = pixelAt(event->position());
        const auto strip = dragEdit(drag);
        update(QRegion(previous) | stripPreviewDamage());
        event->accept();
        if (strip.canApply(drag.imageSize) && stripRequested)
            stripRequested(strip, drag.sample);
        return;
    }
    SnowCanvasWidget::mouseReleaseEvent(event);
}
void ImageEditingCanvas::enterEvent(QEnterEvent* event) {
    const auto previous = stripPreviewDamage();
    m_pointerView = event->position();
    SnowCanvasWidget::enterEvent(event);
    update(QRegion(previous) | stripPreviewDamage());
}
void ImageEditingCanvas::leaveEvent(QEvent* event) {
    const auto previous = stripPreviewDamage();
    m_pointerView.reset();
    SnowCanvasWidget::leaveEvent(event);
    update(QRegion(previous) | stripPreviewDamage());
}
void ImageEditingCanvas::wheelEvent(QWheelEvent* event) {
    if (hasActiveTextEditing()) {
        SnowCanvasWidget::wheelEvent(event);
        return;
    }
    if (m_mode == Mode::Draw && !m_recognitionActive) {
        const QPointer<ImageEditingCanvas> lifetime(this);
        const bool styleHandled = styleWheel && styleWheel(*event);
        if (styleHandled || (lifetime && handleFontSizeWheel(*event))) {
            event->accept();
            return;
        }
        if (!lifetime)
            return;
    }
    const auto anchor = canvasToViewTransform().inverted().map(event->position());
    const double steps = event->pixelDelta().isNull() ? event->angleDelta().y() / 120.0
                                                      : event->pixelDelta().y() / 50.0;
    m_viewMode = ViewMode::Manual;
    m_zoom = std::clamp(m_zoom * std::pow(1.15, steps), 1e-9, 1e6);
    m_center = anchor - (event->position() - QPointF(width() / 2.0, height() / 2.0)) / m_zoom;
    syncCamera(true);
    event->accept();
}
void ImageEditingCanvas::keyPressEvent(QKeyEvent* event) {
    if (snow_shot::shortcuts::commandKey(*event) == Qt::Key_Escape && cancelDrag()) {
        event->accept();
        return;
    }
    SnowCanvasWidget::keyPressEvent(event);
}
bool ImageEditingCanvas::cancelDrag() {
    if (!m_panning && !m_stripDrag)
        return false;
    const auto previous = stripPreviewDamage();
    m_stripDrag.reset();
    refreshCropPreview();
    if (m_panning) {
        m_panning = false;
        restoreModeCursor();
    }
    update(QRegion(previous) | stripPreviewDamage());
    return true;
}
bool ImageEditingCanvas::undo() {
    cancelDrag();
    return historyRequested ? historyRequested(false) : m_document.undo();
}
bool ImageEditingCanvas::redo() {
    cancelDrag();
    return historyRequested ? historyRequested(true) : m_document.redo();
}
void ImageEditingCanvas::resizeEvent(QResizeEvent* event) {
    SnowCanvasWidget::resizeEvent(event);
    m_zoomReadout->layoutIn(rect());
    if (m_viewMode == ViewMode::Initial)
        fit();
    else
        syncCamera();
}
std::uint64_t ImageEditingCanvas::contentRevision() const {
    return static_cast<std::uint64_t>(m_document.image().cacheKey());
}
QList<SnowCanvasBaseImageSource> ImageEditingCanvas::baseImageSources() const {
    return m_document.baseImageSources();
}
std::optional<SnowCanvasFilterRenderReference> ImageEditingCanvas::filterRenderReference() const {
    if (m_document.bounds().isEmpty())
        return {};
    return SnowCanvasFilterRenderReference{
        m_document.bounds(), m_document.image().width() / m_document.bounds().width(),
        SnowCanvasFilterRenderReference::Presentation::Composite};
}
void ImageEditingCanvas::renderBeforeCanvas(QPainter& painter,
                                            const SnowCanvasRenderContext& context) {
    const bool recognition =
        m_recognitionActive && context.purpose == SnowCanvasRenderContext::Purpose::Widget;
    if (recognition && !m_showImage)
        return;
    painter.save();
    if (!recognition && context.purpose == SnowCanvasRenderContext::Purpose::Widget &&
        !m_previewBands.isEmpty())
        drawCropPreview(painter, context);
    else
        renderOriginalBackground(painter, context);
    painter.restore();
    if (recognition && m_showFiltered) {
        painter.save();
        painter.setClipRect(context.canvasToViewTransform.mapRect(m_document.bounds()),
                            Qt::IntersectClip);
        paintScreenshotOcrFilteredImage(
            painter, m_recognitionBackground,
            context.canvasToViewTransform.mapRect(m_recognitionBackgroundRect),
            context.exposedRegion, true);
        painter.restore();
    }
}
void ImageEditingCanvas::renderOriginalBackground(QPainter& painter,
                                                  const SnowCanvasRenderContext& context) {
    // Filter replay and eraser restoration translate their painter into a bounded tile.
    // Compose the image projection with that view-to-tile transform to sample the same pixels.
    painter.setTransform(context.canvasToViewTransform, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    painter.drawImage(m_document.bounds(), m_document.image());
}
ImageEditingStripSelection ImageEditingCanvas::dragSelection(const StripDrag& drag) const {
    const bool rows = stripAxis(m_mode) == ImageStripAxis::Rows;
    return ImageEditingStripSelection::fromDrag(m_mode, drag.imageSize,
                                                rows ? drag.first.y() : drag.first.x(),
                                                rows ? drag.last.y() : drag.last.x());
}

ImageEditingStrip ImageEditingCanvas::dragEdit(const StripDrag& drag) const {
    auto strip = dragSelection(drag).edit();
    strip.effect = drag.effect;
    strip.seed = drag.seed;
    return strip;
}

QTransform ImageEditingCanvas::imageToCanvas() const {
    const auto bounds = m_document.bounds();
    const auto size = m_document.image().size();
    return QTransform::fromTranslate(bounds.x(), bounds.y())
        .scale(bounds.width() / size.width(), bounds.height() / size.height());
}

void ImageEditingCanvas::refreshCropPreview() {
    if (m_previewBands.isEmpty() && (!m_stripDrag || !isCropMode(m_mode)))
        return;
    auto previous = std::exchange(m_previewBands, {});
    if (m_document.image().isNull())
        return;
    const auto transform = imageToCanvas();
    const auto invalidate = [&](const ImageCropEdge& edge) {
        updateBackdrop(transform.mapRect(QRectF(edge.bounds)));
    };
    if (m_stripDrag) {
        // Usually one edge stays fixed. Keep its pixels and the filtered tiles that
        // depend on them until the geometry changes (including thin-strip adaptation).
        const auto edges = cropEdges(dragEdit(*m_stripDrag), m_stripDrag->imageSize);
        for (const auto& edge : edges) {
            const auto found = std::ranges::find(previous, edge, &PreviewBand::edge);
            if (found != previous.end()) {
                m_previewBands.append(std::move(*found));
                previous.erase(found);
            } else {
                m_previewBands.append(PreviewBand{edge, {}, {}});
                invalidate(edge);
            }
        }
    }
    for (const auto& band : std::as_const(previous))
        invalidate(band.edge);
}

void ImageEditingCanvas::drawCropPreview(QPainter& painter,
                                         const SnowCanvasRenderContext& context) {
    const auto& image = m_document.image();
    const auto toView = imageToCanvas() * context.canvasToViewTransform;
    const auto visible = toView.inverted()
                             .mapRect(QRectF(context.exposedRegion.boundingRect()))
                             .adjusted(-1, -1, 1, 1)
                             .intersected(QRectF(image.rect()))
                             .toAlignedRect();
    const auto existing = m_document.activeCropEdges();
    painter.setTransform(toView, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    // Replace these bands in the base pass. Drawing transparent paint over the original
    // image would leave it visible. One extra texel keeps interpolation continuous at zoom.
    QRegion untouched(image.rect());
    for (auto& band : m_previewBands) {
        const auto area = band.edge.bounds.intersected(visible);
        if (area.isEmpty())
            continue;
        const auto tile = area.adjusted(-1, -1, 1, 1).intersected(image.rect());
        if (!band.tile.contains(tile)) {
            auto pixels = image.copy(tile).convertToFormat(cropImageFormat(image.format()));
            if (pixels.isNull() || !paintCropEdge(pixels, tile.topLeft(), band.edge, existing))
                continue;
            band.tile = tile;
            band.pixels = std::move(pixels);
        }
        painter.save();
        painter.setClipRect(area, Qt::IntersectClip);
        painter.drawImage(band.tile.topLeft(), band.pixels);
        painter.restore();
        untouched -= area;
    }
    painter.setClipRegion(untouched, Qt::IntersectClip);
    painter.drawImage(QPoint(), image);
}

std::optional<ImageEditingStrip> ImageEditingCanvas::previewStrip() const {
    if (!isStripMode(m_mode) || m_panning || m_document.image().isNull())
        return {};
    if (m_stripDrag)
        return dragSelection(*m_stripDrag).selectedStrip();
    if (!m_pointerView || !QRectF(rect()).contains(*m_pointerView))
        return {};
    const auto pixel = pixelAt(*m_pointerView);
    const auto size = m_document.image().size();
    if (!QRectF(QPointF(), QSizeF(size)).contains(pixel))
        return {};
    return dragSelection({pixel, pixel, size, {}}).selectedStrip();
}

QRectF ImageEditingCanvas::expansionLabelRect(const QRectF& view, const QString& text) const {
    const QRectF available = QRectF(rect()).adjusted(2, 2, -2, -2);
    if (available.isEmpty())
        return {};
    const QFontMetricsF metrics(font(), this);
    const qreal width = std::min(metrics.horizontalAdvance(text) + 12, available.width());
    const qreal height = std::min(metrics.height() + 6, available.height());
    const QPointF center = view.center();
    return {std::clamp(center.x() - width / 2, available.left(), available.right() - width),
            std::clamp(center.y() - height / 2, available.top(), available.bottom() - height),
            width, height};
}

QRegion ImageEditingCanvas::stripPreviewDamage() const {
    const auto strip = previewStrip();
    if (!strip)
        return {};
    const auto view = canvasToViewTransform().mapRect(m_document.stripBounds(*strip));
    // Widen a zero-width/height guide before clipping it to the view.
    QRegion damage(view.adjusted(-2, -2, 2, 2).intersected(rect()).toAlignedRect());
    if (strip->expands() && strip->length() > 0)
        damage |= expansionLabelRect(view, stripDistance(strip->length())).toAlignedRect();
    return damage;
}

void ImageEditingCanvas::renderAfterCanvas(QPainter& painter,
                                           const SnowCanvasRenderContext& context) {
    if (context.purpose != SnowCanvasRenderContext::Purpose::Widget)
        return;
    const auto strip = previewStrip();
    if (!strip)
        return;
    const int pixels = strip->length();
    const bool expansion = strip->expands();
    const QRectF view = context.canvasToViewTransform.mapRect(m_document.stripBounds(*strip));
    const QRectF imageView = context.canvasToViewTransform.mapRect(m_document.bounds());
    painter.save();
    painter.setClipRect(imageView, Qt::IntersectClip);
    if (pixels > 0) {
        painter.fillRect(view, expansion ? kExpansionFill : QColor(240, 65, 65, 95));
        if (!expansion) {
            painter.setPen(Qt::white);
            painter.drawText(view, Qt::AlignCenter, stripDistance(pixels));
        }
    }
    const bool rows = strip->rows();
    const qreal minimum = rows ? imageView.top() : imageView.left();
    const qreal maximum = rows ? imageView.bottom() : imageView.right();
    // Keep the guide stroke visible even at the edge of the image.
    const qreal inset =
        std::min((maximum - minimum) / 2, 0.5 / painter.device()->devicePixelRatioF());
    const auto guideAt = [&](qreal position) {
        position = std::clamp(position, minimum + inset, maximum - inset);
        return rows ? QLineF(imageView.left(), position, imageView.right(), position)
                    : QLineF(position, imageView.top(), position, imageView.bottom());
    };
    const QLineF guides[] = {guideAt(rows ? view.top() : view.left()),
                             guideAt(rows ? view.bottom() : view.right())};
    painter.setRenderHint(QPainter::Antialiasing, true);
    QPen pen(QColor(0x40, 0x96, 0xff), 1.0);
    snowCanvasApplySelectionDashStyle(pen);
    painter.setPen(pen);
    painter.drawLines(guides, pixels > 0 ? 2 : 1);
    painter.restore();

    if (expansion && pixels > 0) {
        const auto text = stripDistance(pixels);
        painter.setPen(Qt::white);
        painter.drawText(expansionLabelRect(view, text), Qt::AlignCenter, text);
    }
}
} // namespace snow_shot::presentation
