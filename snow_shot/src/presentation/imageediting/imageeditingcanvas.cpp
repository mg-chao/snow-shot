// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/imageeditingcanvas.h"
#include "snow_shot/presentation/imageeditingwindow.h"
#include "snow_shot/presentation/canvasstatusreadout.h"
#include "snow_shot/shortcuts/shortcutresolver.h"
#include "snow_shot/presentation/canvaspreferences.h"
#include "snow_shot/presentation/screenshotcanvasrenderer.h"
#include "snow_draw_qt/snow_canvas_overlay_style.h"
#include <QPainter>
#include <QPaintEvent>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QMouseEvent>
#include <QEnterEvent>
#include <QWheelEvent>
#include <QPointer>
#include <QRandomGenerator>
#include <QKeyEvent>
#include <QResizeEvent>
#include <QElapsedTimer>
#include <algorithm>
#include <cmath>
#include <utility>

namespace snow_shot::presentation {
namespace {
QString stripDistance(int pixels) {
    return ImageEditingWindow::tr("%1 px").arg(pixels);
}

QRect stripDamage(const QRectF& view, const QRect& viewport) {
    // Widen zero-width/height guides before clipping to the view.
    return view.adjusted(-2, -2, 2, 2).intersected(viewport).toAlignedRect();
}

// Matches the drawing engine's Auto Filter success fill.
constexpr QColor kExpansionFill(0x52, 0xc4, 0x1a, 0x33);
} // namespace

ImageEditingCanvas::ImageEditingCanvas(ImageEditingDocument& document, QWidget* parent)
    : SnowCanvasWidget(document.runtime(), parent), m_document(document),
      m_zoomReadout(new CanvasStatusReadout(this)) {
    bindCanvasPreferences(*this);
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
    // Keep the host cursor in place while the tool layer is disabled or restored.
    if (mode == Mode::Draw) {
        const QPointer<ImageEditingCanvas> lifetime(this);
        setInteractionEnabled(true);
        if (lifetime && m_pointerView)
            updatePointerHover(*m_pointerView, QGuiApplication::keyboardModifiers());
        if (!lifetime)
            return;
    }
    restoreModeCursor();
    if (mode != Mode::Draw)
        setInteractionEnabled(false);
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
void ImageEditingCanvas::syncImage(const ImageEditingDocument::BaseImageChange& change) {
    m_rotationPreview.reset();
    cancelDrag();
    m_zoomReadout->dismiss();
    setContentClip(m_document.bounds());
    setDecorationRenderAreas({m_document.bounds(), m_document.bounds()});
    syncView(m_document.transform().tilt(), change.canvasTransform, change.rotationCenter);
    update();
}
void ImageEditingCanvas::syncView(qreal tilt, const QTransform& transform,
                                  std::optional<QPointF> rotationCenter) {
    const auto oldTilt = std::exchange(m_tilt, tilt);
    setViewportRotation(m_tilt);
    if (m_viewMode == ViewMode::Initial ||
        (m_viewMode == ViewMode::Fit && (!transform.isIdentity() || oldTilt != m_tilt))) {
        fit();
        return;
    }
    const auto oldZoom = m_zoom;
    if (m_viewMode == ViewMode::ActualSize)
        m_zoom = actualSizeZoom();
    if (rotationCenter) {
        // Preserve the image midpoint's screen offset from the viewport center.
        // A committed quarter turn is already present in the new raster bounds.
        const auto offset = QTransform().rotate(oldTilt - m_tilt).map(m_center - *rotationCenter);
        m_center = m_document.bounds().center() + offset * (oldZoom / m_zoom);
    } else {
        m_center = transform.map(m_center);
    }
    syncCamera();
}
void ImageEditingCanvas::previewAngle(std::optional<int> degrees) {
    if (!degrees) {
        m_rotationPreview.reset();
        update();
    } else if (!m_rotationPreview && m_viewMode == ViewMode::Fit &&
               m_document.runtime().hasDocumentContent()) {
        m_rotationPreview.emplace();
    }
    const auto current = m_document.transform();
    const auto next = current.tilt() + degrees.value_or(current.angle()) - current.angle();
    if (next != m_tilt)
        syncView(next, {}, m_document.bounds().center());
}

QPointF ImageEditingCanvas::outputPixelAt(QPointF view) const {
    // The color picker samples the exported raster while the editable canvas is visible.
    return m_document.projection().pixelsToOutput.map(pixelAt(view));
}

QTransform ImageEditingCanvas::recognitionToView() const {
    // OCR is already in output coordinates. Remove the shared image projection
    // from the view, leaving just the camera and the raster's aligned origin.
    return m_document.canvasToOutput().inverted() * canvasToViewTransform();
}

QRectF ImageEditingCanvas::outputBounds() const {
    return m_document.pixelsToCanvas().mapRect(QRectF(QPointF(), m_document.projection().size));
}

void ImageEditingCanvas::fit(bool showZoomReadout) {
    const auto bounds = m_document.bounds();
    if (bounds.isEmpty() || width() <= 0 || height() <= 0)
        return;
    m_center = bounds.center();
    const auto tilted = QTransform().rotate(m_tilt).mapRect(bounds);
    m_zoom = std::min(std::max(1, width() - 48) / tilted.width(),
                      std::max(1, height() - 48) / tilted.height());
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
void ImageEditingCanvas::setRecognitionDisplay(QImage raster, bool showImage, bool showFiltered) {
    if (m_recognitionRaster.cacheKey() == raster.cacheKey() && m_showImage == showImage &&
        m_showFiltered == showFiltered)
        return;
    m_recognitionRaster = std::move(raster);
    m_showImage = showImage;
    m_showFiltered = showFiltered;
    if (!showImage)
        m_zoomReadout->dismiss();
    setCanvasContentVisible(m_recognitionRaster.isNull());
    update();
}
void ImageEditingCanvas::paintRecognition(const QRegion& exposed) {
    if (!m_showImage)
        return;
    QPainter painter(this);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    const auto view = recognitionToView();
    painter.drawImage(view.mapRect(outputBounds()), m_recognitionRaster);
    if (!m_showFiltered || m_recognitionBackground.isNull())
        return;
    // A filtered patch can extend into the transparent corners of the projected image.
    painter.setTransform(m_document.canvasToOutput() * view);
    painter.setClipRect(m_document.bounds());
    painter.resetTransform();
    paintScreenshotOcrFilteredImage(painter, m_recognitionBackground,
                                    view.mapRect(m_recognitionBackgroundRect), exposed, true);
}
void ImageEditingCanvas::setRecognitionBackground(QImage image, const QRectF& outputRect) {
    if (m_recognitionBackground.isNull() && image.isNull())
        return;
    const auto damage = [this] {
        if (m_recognitionBackgroundRect.isEmpty())
            return QRect{};
        return recognitionToView()
            .mapRect(m_recognitionBackgroundRect)
            .adjusted(-1, -1, 1, 1)
            .intersected(rect())
            .toAlignedRect();
    };
    const QRect previous = damage();
    m_recognitionBackground = std::move(image);
    m_recognitionBackgroundRect = m_recognitionBackground.isNull() ? QRectF() : outputRect;
    update(QRegion(previous) | damage());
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
void ImageEditingCanvas::paintEvent(QPaintEvent* event) {
    if (!m_recognitionRaster.isNull()) {
        paintRecognition(event->region());
        return;
    }
    // In Fit the complete scene is visible at every angle. If drawing it takes
    // more than half a 60 Hz frame, reuse one viewport snapshot for the rest of
    // this gesture. A zoomed or panned viewport can reveal previously hidden
    // pixels, so it always paints the live scene.
    if (!m_rotationPreview || m_viewMode != ViewMode::Fit) {
        SnowCanvasWidget::paintEvent(event);
        return;
    }
    auto& preview = *m_rotationPreview;
    const auto revision = m_document.runtime().documentRevision();
    if (preview.revision != revision)
        preview.frame = {};
    if (preview.cacheNextFrame && preview.frame.isNull()) {
        preview.cacheNextFrame = false;
        const QSize pixels = size() * devicePixelRatioF();
        constexpr qint64 maxPreviewPixels = 8 * 1024 * 1024;
        if (!pixels.isEmpty() && qint64(pixels.width()) * pixels.height() <= maxPreviewPixels) {
            preview.frame = renderContentToImage(pixels);
            preview.pixelsToCanvas = QTransform::fromScale(qreal(width()) / pixels.width(),
                                                           qreal(height()) / pixels.height()) *
                                     canvasToViewTransform().inverted();
            preview.revision = revision;
        }
    }
    if (!preview.frame.isNull()) {
        QPainter painter(this);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.setTransform(preview.pixelsToCanvas * canvasToViewTransform());
        painter.drawImage(QPointF(), preview.frame);
        return;
    }
    QElapsedTimer timer;
    timer.start();
    SnowCanvasWidget::paintEvent(event);
    if (m_rotationPreview)
        m_rotationPreview->cacheNextFrame = timer.elapsed() >= 8;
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
    const auto previous = m_stripDrag ? std::nullopt : previewStrip();
    m_pointerView = event->position();
    if (m_panning) {
        if (m_viewMode == ViewMode::Fit)
            m_viewMode = ViewMode::Manual;
        const auto toCanvas = canvasToViewTransform().inverted();
        m_center += toCanvas.map(m_last) - toCanvas.map(event->position());
        m_last = event->position();
        syncCamera();
        event->accept();
        return;
    }
    if (m_stripDrag) {
        const auto before = dragSelection(*m_stripDrag);
        m_stripDrag->last = pixelAt(event->position());
        const auto after = dragSelection(*m_stripDrag);
        if (before.last != after.last) {
            refreshCropPreview();
            update(stripMotionDamage(before, after));
        }
        event->accept();
        return;
    }
    if (isStripMode(m_mode)) {
        const auto current = previewStrip();
        if (!previous || !current || previous->start != current->start) {
            QRegion damage;
            for (const auto& strip : {previous, current})
                if (strip)
                    damage += stripDamage(
                        canvasToViewTransform().mapRect(m_document.stripBounds(*strip)), rect());
            update(damage);
        }
        event->accept();
        return;
    }
    SnowCanvasWidget::mouseMoveEvent(event);
}
void ImageEditingCanvas::mouseReleaseEvent(QMouseEvent* event) {
    const auto previous = stripPreviewDamage();
    m_pointerView = event->position();
    if (m_panning) {
        event->accept();
        const QPointer<ImageEditingCanvas> lifetime(this);
        if (m_mode == Mode::Draw && event->buttons() == Qt::NoButton)
            updatePointerHover(event->position(), event->modifiers());
        if (lifetime)
            cancelDrag();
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
    m_pointerView = event->position();
    if (hasActiveTextEditing()) {
        SnowCanvasWidget::wheelEvent(event);
        return;
    }
    const QPointer<ImageEditingCanvas> lifetime(this);
    if (m_mode == Mode::Draw && m_recognitionRaster.isNull()) {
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
    const auto previousZoom = m_zoom;
    m_zoom = std::clamp(m_zoom * std::pow(1.15, steps), 1e-9, 1e6);
    m_center = anchor + (m_center - anchor) * (previousZoom / m_zoom);
    syncCamera(true);
    if (lifetime && m_mode == Mode::Draw && !m_panning && event->buttons() == Qt::NoButton)
        updatePointerHover(event->position(), event->modifiers());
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
    if (m_viewMode == ViewMode::Initial || (m_tilt != 0 && m_viewMode == ViewMode::Fit))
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
    const auto& image = m_document.image();
    const auto scale = image.width() / m_document.bounds().width();
    SnowCanvasFilterRenderReference reference{
        m_document.bounds(), scale, SnowCanvasFilterRenderReference::Presentation::Composite};
    // An unscaled preview partitions the damage into disjoint blits of the
    // original and the cropped bands. Each pixel is replaced exactly once.
    reference.replacesReferenceBackground =
        m_recognitionRaster.isNull() &&
        (m_cropPreview.isEmpty() || m_document.pixelsToCanvas().isIdentity()) &&
        image.format() == QImage::Format_ARGB32_Premultiplied &&
        QSizeF(image.size()) == m_document.bounds().size() * scale;
    return reference;
}
void ImageEditingCanvas::renderBeforeCanvas(QPainter& painter,
                                            const SnowCanvasRenderContext& context) {
    renderOriginalBackground(painter, context);
}
bool ImageEditingCanvas::showsCropPreview(SnowCanvasRenderContext::Purpose purpose) const {
    return purpose == SnowCanvasRenderContext::Purpose::Widget && m_recognitionRaster.isNull() &&
           !m_cropPreview.isEmpty();
}

bool ImageEditingCanvas::canCacheOriginalBackground(
    SnowCanvasRenderContext::Purpose purpose) const {
    return !showsCropPreview(purpose);
}

void ImageEditingCanvas::renderOriginalBackground(QPainter& painter,
                                                  const SnowCanvasRenderContext& context) {
    if (showsCropPreview(context.purpose)) {
        m_cropPreview.draw(painter, m_document.pixelsToCanvas() * context.canvasToViewTransform,
                           context.exposedRegion);
        return;
    }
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

void ImageEditingCanvas::refreshCropPreview() {
    const bool dragging = m_stripDrag && isCropMode(m_mode);
    if (!dragging && m_cropPreview.isEmpty())
        return;
    const auto strip = dragging ? dragEdit(*m_stripDrag) : ImageEditingStrip{};
    const auto damage = m_cropPreview.update(m_document.image(), strip, m_document.cropHistory());
    if (!damage.isEmpty() && !m_document.image().isNull()) {
        const auto transform = m_document.pixelsToCanvas();
        for (const auto& rect : damage)
            updateBackdrop(transform.mapRect(QRectF(rect)));
    }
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
    QRegion damage(stripDamage(view, rect()));
    if (strip->expands() && strip->length() > 0)
        damage |= expansionLabelRect(view, stripDistance(strip->length())).toAlignedRect();
    return damage;
}

QRegion ImageEditingCanvas::stripMotionDamage(const ImageEditingStripSelection& before,
                                              const ImageEditingStripSelection& after) const {
    // The fill changes only between the two moving guides, even across the anchor.
    // Edge pixels and their filter dependencies are invalidated by refreshCropPreview.
    const auto transform = canvasToViewTransform();
    const ImageEditingStripSelection changed{before.mode, before.last, after.last};
    const auto span = transform.mapRect(m_document.stripBounds(changed.selectedStrip()));
    QRegion damage(stripDamage(span, rect()));
    const QFontMetricsF metrics(font(), this);
    for (const auto& strip : {before.selectedStrip(), after.selectedStrip()}) {
        if (!strip.length())
            continue;
        const auto view = transform.mapRect(m_document.stripBounds(strip));
        const auto text = stripDistance(strip.length());
        const auto label = strip.expands() ? expansionLabelRect(view, text)
                                           : metrics.boundingRect(view, Qt::AlignCenter, text);
        damage += stripDamage(label, rect());
    }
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

    if (pixels > 0) {
        painter.save();
        const auto text = stripDistance(pixels);
        const auto viewToSurface = viewToSurfaceTransform();
        painter.setTransform(viewToSurface, true);
        const auto labelView = canvasToViewTransform().mapRect(m_document.stripBounds(*strip));
        painter.setPen(Qt::white);
        painter.drawText(expansion ? expansionLabelRect(labelView, text) : labelView,
                         Qt::AlignCenter, text);
        painter.restore();
    }
}
} // namespace snow_shot::presentation
