#include "snow_shot/shortcuts/shortcutresolver.h"
#include "snow_shot/presentation/screenshotsavepreviewcanvas.h"
#include "screenshotexportmemory_p.h"
#include "snow_shot/presentation/canvasstatusreadout.h"
#include "snow_shot/presentation/components/canvasactiontoolbar.h"
#include "snow_shot/presentation/components/canvascheckerboard.h"
#include "snow_shot/presentation/components/icons/snowshoticons.h"
#include "snow_shot/presentation/screenshotwheelinput.h"
#include "theme/theme_manager.h"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPolygonF>
#include <QResizeEvent>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace {
constexpr qreal kPreviewPadding = 20.0;
constexpr qreal kSplitHitHalfWidth = 15.0;
constexpr qreal kSplitTrackWidth = 8.0;
constexpr qreal kSplitThumbRadius = 24.0;
constexpr qreal kSplitThumbOutlineWidth = 1.0;
constexpr qreal kSplitThumbHitRadius = 30.0;
constexpr qreal kSplitArrowHalfHeight = 8.0;
constexpr qreal kSplitArrowWidth = 7.0;
} // namespace

ScreenshotSavePreviewCanvas::ScreenshotSavePreviewCanvas(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("savePreviewCanvas"));
    setMinimumSize(180, 180);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    using snow_shot::presentation::components::CanvasActionToolbar;
    m_toolbar = new CanvasActionToolbar(CanvasActionToolbar::Role::Preview, this);
    m_toolbar->setObjectName(QStringLiteral("savePreviewCanvasToolbar"));
    m_compareButton = m_toolbar->addAction(
        snow_shot::presentation::icons::custom::outlined::ImageComparison(), "savePreviewCompare");
    m_compareButton->setCheckable(true);
    m_compareButton->hide();
    connect(m_compareButton, &QAbstractButton::toggled, this, [this] {
        scheduleDetails();
        update();
    });
    m_fitButton = m_toolbar->addAction(
        snow_shot::presentation::icons::custom::outlined::FitToWindow(), "savePreviewFit");
    m_actualSizeButton = m_toolbar->addAction(
        snow_shot::presentation::icons::custom::outlined::ActualSize(), "savePreviewActualSize");
    m_fitButton->setEnabled(false);
    m_actualSizeButton->setEnabled(false);
    connect(m_fitButton, &QAbstractButton::clicked, this, [this] { fitImage(true); });
    connect(m_actualSizeButton, &QAbstractButton::clicked, this, [this] {
        m_fit = false;
        zoomAt(1.0, previewViewport().center());
    });
    auto* overlay = new QVBoxLayout(this);
    overlay->setContentsMargins(16, 16, 16, 16);
    overlay->addStretch(1);
    overlay->addWidget(m_toolbar, 0, Qt::AlignHCenter);
    connect(&adqt::theme::ThemeManager::instance(), &adqt::theme::ThemeManager::themeChanged, this,
            [this] { update(); });
    m_readout = new CanvasStatusReadout(this);
    m_readout->setObjectName(QStringLiteral("savePreviewZoom"));
    m_readout->dismissalTimer()->setObjectName(QStringLiteral("savePreviewZoomTimer"));
    m_busy = new CanvasStatusReadout(this);
    m_busy->setObjectName(QStringLiteral("savePreviewStatus"));
    m_busy->setMessage(CanvasStatusReadout::Message::RenderingPreview);
    m_detailTimer.setSingleShot(true);
    m_detailTimer.setInterval(60);
    connect(&m_detailTimer, &QTimer::timeout, this, [this] { requestDetails(); });
    retranslate();
    updateReadout();
}
ScreenshotSavePreviewCanvas::~ScreenshotSavePreviewCanvas() {
    m_detailJob.cancel();
}
void ScreenshotSavePreviewCanvas::setSource(QImage image, QSize pixels, DetailRenderer renderer) {
    m_original = std::move(image);
    m_output = {};
    m_sourcePixels = pixels;
    m_sourceRenderer = std::move(renderer);
    m_outputRenderer = {};
    m_sourceDetail = {};
    m_outputDetail = {};
    m_outputPixels = {};
    const bool hasImage = !m_sourcePixels.isEmpty() && !m_original.isNull();
    m_fitButton->setEnabled(hasImage);
    m_actualSizeButton->setEnabled(hasImage);
    m_readout->dismiss();
    fitImage();
    update();
}
void ScreenshotSavePreviewCanvas::setPdfLayout(snow_shot::pdf::PageLayout layout) {
    if (layout.pageMillimeters == m_pdfLayout.pageMillimeters &&
        layout.contentMillimeters == m_pdfLayout.contentMillimeters &&
        layout.imageMillimeters == m_pdfLayout.imageMillimeters)
        return;
    const bool switchMode =
        m_pdfLayout.pageMillimeters.isEmpty() != layout.pageMillimeters.isEmpty();
    m_pdfLayout = layout;
    m_compareButton->setVisible(!layout.pageMillimeters.isEmpty());
    if (switchMode)
        m_compareButton->setChecked(false);
    m_splitDragging = false;
    m_splitHovered = false;
    retranslate();
    if (m_fit || switchMode)
        fitImage();
    else
        scheduleDetails();
    update();
}
void ScreenshotSavePreviewCanvas::setOutput(QImage image, QSize pixels, DetailRenderer renderer) {
    m_outputPixels = pixels.isEmpty() ? image.size() : pixels;
    m_output = std::move(image);
    m_outputRenderer = std::move(renderer);
    m_outputDetail = {};
    if (m_fit && !m_pdfLayout.pageMillimeters.isEmpty())
        fitImage();
    else
        scheduleDetails();
    update();
}

bool ScreenshotSavePreviewCanvas::comparing() const {
    return m_pdfLayout.pageMillimeters.isEmpty() || m_compareButton->isChecked();
}

QRectF ScreenshotSavePreviewCanvas::previewViewport() const {
    // The PDF toolbar occupies fixed screen space. Only user panning scales with zoom.
    const int toolbarHeight =
        m_pdfLayout.pageMillimeters.isEmpty() ? 0 : m_toolbar->sizeHint().height();
    return QRectF(rect()).adjusted(kPreviewPadding, kPreviewPadding, -kPreviewPadding,
                                   -kPreviewPadding - toolbarHeight);
}

// A zoom of 100% maps one output pixel to one logical pixel. The page and its
// image always use the same scale, including when the aspect lock is open.
qreal ScreenshotSavePreviewCanvas::pageScale() const {
    const auto pixels = m_outputPixels.isEmpty() ? m_sourcePixels : m_outputPixels;
    return pixels.width() / m_pdfLayout.imageMillimeters.width();
}

qreal ScreenshotSavePreviewCanvas::fitZoom() const {
    const auto viewport = previewViewport();
    const bool raster = m_pdfLayout.pageMillimeters.isEmpty();
    const auto size = raster ? QSizeF(m_sourcePixels) : m_pdfLayout.pageMillimeters * pageScale();
    const auto scale = qMin(qMax(1.0, viewport.width()) / size.width(),
                            qMax(1.0, viewport.height()) / size.height());
    return raster ? qMin(1.0, scale) : scale;
}

QRectF ScreenshotSavePreviewCanvas::pageBounds() const {
    if (m_pdfLayout.pageMillimeters.isEmpty())
        return {};
    const auto size = m_pdfLayout.pageMillimeters * (pageScale() * m_zoom);
    QRectF page(QPointF{}, size);
    page.moveCenter(previewViewport().center() + m_pan);
    return page;
}

QRectF ScreenshotSavePreviewCanvas::sourceBounds() const {
    const auto bounds = imageBounds();
    return m_pdfLayout.pageMillimeters.isEmpty() ? bounds
                                                 : snow_shot::pdf::fitImage(m_sourcePixels, bounds);
}

QRectF ScreenshotSavePreviewCanvas::imageBounds() const {
    if (!m_pdfLayout.pageMillimeters.isEmpty()) {
        const auto scale = pageScale() * m_zoom;
        return {pageBounds().topLeft() + m_pdfLayout.imageMillimeters.topLeft() * scale,
                m_pdfLayout.imageMillimeters.size() * scale};
    }
    const QSizeF dimensions = QSizeF(m_sourcePixels) * m_zoom;
    const QPointF center = previewViewport().center() + m_pan;
    return {center.x() - dimensions.width() / 2, center.y() - dimensions.height() / 2,
            dimensions.width(), dimensions.height()};
}
QRect ScreenshotSavePreviewCanvas::detailRequest(const QRectF& bounds, const QImage& preview,
                                                 QSize pixels, const DetailRenderer& renderer,
                                                 const Detail& detail) const {
    if (!renderer || pixels.isEmpty() || preview.isNull())
        return {};
    if (bounds.isEmpty() ||
        (preview.width() >= qMin(qreal(pixels.width()), bounds.width() * devicePixelRatioF()) &&
         preview.height() >= qMin(qreal(pixels.height()), bounds.height() * devicePixelRatioF())))
        return {};
    const QRectF visible = bounds.intersected(QRectF(rect()));
    if (visible.isEmpty())
        return {};
    const qreal scaleX = pixels.width() / bounds.width();
    const qreal scaleY = pixels.height() / bounds.height();
    const QRect request =
        QRectF((visible.left() - bounds.left()) * scaleX, (visible.top() - bounds.top()) * scaleY,
               visible.width() * scaleX, visible.height() * scaleY)
            .toAlignedRect()
            .adjusted(-2, -2, 2, 2)
            .intersected(QRect(QPoint{}, pixels));
    if (detail.region.contains(request) && !detail.image.isNull() &&
        detail.image.width() >=
            detail.region.width() * qMin(qreal{1}, devicePixelRatioF() / scaleX) &&
        detail.image.height() >=
            detail.region.height() * qMin(qreal{1}, devicePixelRatioF() / scaleY))
        return {};
    return request;
}
void ScreenshotSavePreviewCanvas::scheduleDetails() {
    ++m_detailSerial;
    m_detailJob.cancel();
    m_detailJob = {};
    if (m_rendering)
        m_detailTimer.stop();
    else
        m_detailTimer.start();
}
void ScreenshotSavePreviewCanvas::requestDetails() {
    const QRect original = comparing() ? detailRequest(sourceBounds(), m_original, m_sourcePixels,
                                                       m_sourceRenderer, m_sourceDetail)
                                       : QRect{};
    const QRect output =
        detailRequest(imageBounds(), m_output, m_outputPixels, m_outputRenderer, m_outputDetail);
    if (original.isEmpty() && output.isEmpty())
        return;
    struct Result {
        QImage original;
        QImage output;
    };
    auto images = std::make_shared<Result>();
    const quint64 serial = m_detailSerial;
    qint64 workingBytes = std::max(
        original.isEmpty() ? 0 : screenshot_export_memory::previewWorkingBytes(m_sourcePixels),
        output.isEmpty() ? 0 : screenshot_export_memory::previewWorkingBytes(m_outputPixels));
    if (!screenshot_pinned_render::addBytes(workingBytes, qint64{16} * 1024 * 1024))
        workingBytes = std::numeric_limits<qint64>::max();
    m_detailJob = ScreenshotExportCoordinator::shared().submit(
        this, ScreenshotExportCoordinator::Priority::Foreground,
        [original, output, sourceRenderer = m_sourceRenderer, outputRenderer = m_outputRenderer,
         images](const ScreenshotExportCancellation& cancellation) {
            ScreenshotExportTaskResult result;
            if (!original.isEmpty())
                images->original = sourceRenderer(original, cancellation, &result.error);
            if (!output.isEmpty() && !cancellation.isCancellationRequested())
                images->output = outputRenderer(output, cancellation, &result.error);
            if ((!original.isEmpty() && images->original.isNull()) ||
                (!output.isEmpty() && images->output.isNull()))
                result.failureStage = ScreenshotExportFailureStage::Render;
            return result;
        },
        [this, serial, original, output, images](ScreenshotExportTaskResult result) {
            if (serial != m_detailSerial)
                return;
            m_detailJob = {};
            if (!result.succeeded()) {
                setProperty("detailError", result.error);
                return;
            }
            if (!original.isEmpty())
                m_sourceDetail = {std::move(images->original), original};
            if (!output.isEmpty())
                m_outputDetail = {std::move(images->output), output};
            setProperty("detailGeneration", QVariant::fromValue(serial));
            update();
        },
        workingBytes);
}
void ScreenshotSavePreviewCanvas::setSplitRatio(double value) {
    m_split = std::clamp(value, 0.0, 1.0);
    setProperty("splitRatio", m_split);
    update();
}
void ScreenshotSavePreviewCanvas::fitImage(bool showZoomReadout) {
    if (m_sourcePixels.isEmpty())
        return;
    m_fit = true;
    m_pan = {};
    m_zoom = fitZoom();
    updateReadout(showZoomReadout);
    scheduleDetails();
    update();
}
void ScreenshotSavePreviewCanvas::updateReadout(bool showOnChange) {
    m_readout->layoutIn(rect());
    m_readout->setScale(m_zoom, showOnChange);
    m_busy->layoutIn(rect(), CanvasStatusReadout::Corner::TopLeft);
    setProperty("zoom", m_zoom);
}
void ScreenshotSavePreviewCanvas::setBusy(bool busy) {
    m_rendering = busy;
    scheduleDetails();
    if (busy)
        m_busy->showPersistent();
    else
        m_busy->dismiss();
}
void ScreenshotSavePreviewCanvas::paintEvent(QPaintEvent*) {
    QPainter painter(this);
    const auto theme = adqt::theme::ThemeManager::instance().resolveTheme(this);
    const auto checkerboard = snow_shot::presentation::components::canvasCheckerboard(theme);
    const auto drawBacking = [&](QRectF area, QRectF paper = {}) {
        painter.save();
        // Preserve the same crisp checker pixels when restoring detail at any device scale.
        painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
        painter.fillRect(area, checkerboard);
        if (!paper.isEmpty())
            painter.fillRect(area.intersected(paper), Qt::white);
        painter.restore();
    };
    drawBacking(rect());
    if (m_sourcePixels.isEmpty() || m_original.isNull())
        return;
    const QRectF bounds = imageBounds();
    const auto drawDetail = [&](const QRectF& area, const Detail& detail, QSize pixels,
                                QRectF paper = {}) {
        if (detail.image.isNull() || pixels.isEmpty())
            return;
        const QRectF detailBounds(area.x() + detail.region.x() * area.width() / pixels.width(),
                                  area.y() + detail.region.y() * area.height() / pixels.height(),
                                  detail.region.width() * area.width() / pixels.width(),
                                  detail.region.height() * area.height() / pixels.height());
        // Detail replaces the preview, so restore its backing before compositing alpha once.
        drawBacking(detailBounds, paper);
        painter.drawImage(detailBounds, detail.image);
    };
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    const double split = comparing() ? m_split * width() : 0;
    if (comparing()) {
        const auto original = sourceBounds();
        painter.save();
        painter.setClipRect(QRectF(0, 0, split, height()));
        painter.drawImage(original, m_original);
        drawDetail(original, m_sourceDetail, m_sourcePixels);
        painter.restore();
    }
    painter.save();
    painter.setClipRect(QRectF(split, 0, width() - split, height()));
    const auto sheet = pageBounds();
    if (!sheet.isEmpty()) {
        painter.setPen(QPen(theme.colorBorder, 0));
        painter.drawRect(sheet.adjusted(-0.5, -0.5, 0.5, 0.5));
        painter.fillRect(sheet, Qt::white);
    }
    painter.drawImage(bounds, m_output.isNull() ? m_original : m_output);
    drawDetail(bounds, m_outputDetail, m_outputPixels, sheet);
    painter.restore();
    if (!comparing())
        return;

    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(7, 9, 12, 158));
    painter.drawRect(QRectF(split - kSplitTrackWidth / 2.0, 0, kSplitTrackWidth, height()));

    const QPointF thumbCenter(split, height() / 2.0);
    painter.setBrush(QColor(246, 248, 251, 66));
    painter.drawEllipse(thumbCenter, kSplitThumbRadius + kSplitThumbOutlineWidth,
                        kSplitThumbRadius + kSplitThumbOutlineWidth);
    QColor thumbColor(Qt::black);
    if (m_splitDragging) {
        thumbColor = theme.scheme == adqt::theme::ThemeScheme::Dark ? QColor(10, 12, 16, 252)
                                                                    : QColor(12, 15, 20, 250);
    } else if (m_splitHovered) {
        thumbColor = theme.scheme == adqt::theme::ThemeScheme::Dark ? QColor(31, 35, 42, 252)
                                                                    : QColor(32, 36, 43, 250);
    }
    painter.setBrush(thumbColor);
    painter.drawEllipse(thumbCenter, kSplitThumbRadius, kSplitThumbRadius);

    painter.setBrush(QColor(246, 248, 251, 242));
    painter.drawPolygon(QPolygonF{
        QPointF(split - kSplitTrackWidth / 2.0, thumbCenter.y() - kSplitArrowHalfHeight),
        QPointF(split - kSplitTrackWidth / 2.0 - kSplitArrowWidth, thumbCenter.y()),
        QPointF(split - kSplitTrackWidth / 2.0, thumbCenter.y() + kSplitArrowHalfHeight),
    });
    painter.setBrush(theme.colorPrimary);
    painter.drawPolygon(QPolygonF{
        QPointF(split + kSplitTrackWidth / 2.0, thumbCenter.y() - kSplitArrowHalfHeight),
        QPointF(split + kSplitTrackWidth / 2.0 + kSplitArrowWidth, thumbCenter.y()),
        QPointF(split + kSplitTrackWidth / 2.0, thumbCenter.y() + kSplitArrowHalfHeight),
    });
}
void ScreenshotSavePreviewCanvas::resizeEvent(QResizeEvent*) {
    if (m_fit)
        fitImage();
    updateReadout();
    scheduleDetails();
}
void ScreenshotSavePreviewCanvas::mousePressEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton)
        return;
    setFocus();
    m_last = event->position();
    m_dragging = true;
    m_splitDragging = splitHandleContains(m_last);
    m_splitHovered = m_splitDragging;
    setCursor(m_splitDragging ? Qt::SplitHCursor : Qt::ClosedHandCursor);
    update();
}
void ScreenshotSavePreviewCanvas::mouseMoveEvent(QMouseEvent* event) {
    if (!m_dragging) {
        const bool hovered = splitHandleContains(event->position());
        if (hovered != m_splitHovered) {
            m_splitHovered = hovered;
            update();
        }
        setCursor(hovered ? Qt::SplitHCursor : Qt::OpenHandCursor);
        return;
    }
    if (m_splitDragging)
        setSplitRatio(event->position().x() / std::max(1, width()));
    else {
        m_fit = false;
        m_pan += event->position() - m_last;
        scheduleDetails();
        update();
    }
    m_last = event->position();
}
void ScreenshotSavePreviewCanvas::mouseReleaseEvent(QMouseEvent* event) {
    m_dragging = false;
    m_splitDragging = false;
    m_splitHovered = splitHandleContains(event->position());
    setCursor(m_splitHovered ? Qt::SplitHCursor : Qt::OpenHandCursor);
    update();
}
void ScreenshotSavePreviewCanvas::leaveEvent(QEvent* event) {
    if (!m_splitDragging && m_splitHovered) {
        m_splitHovered = false;
        update();
    }
    QWidget::leaveEvent(event);
}
void ScreenshotSavePreviewCanvas::mouseDoubleClickEvent(QMouseEvent*) {
    fitImage(true);
}
void ScreenshotSavePreviewCanvas::zoomAt(double value, QPointF position) {
    // Include the whole sheet even for unusually large or tiny output images.
    const auto fit = m_pdfLayout.pageMillimeters.isEmpty() ? 1.0 : fitZoom();
    const double zoom = std::clamp(value, qMin(0.001, fit), qMax(8.0, fit * 2));
    if (m_sourcePixels.isEmpty() || qFuzzyCompare(zoom, m_zoom))
        return;
    const QPointF offset = position - previewViewport().center();
    m_pan = offset - (offset - m_pan) * (zoom / m_zoom);
    m_zoom = zoom;
    m_fit = false;
    updateReadout(true);
    scheduleDetails();
    update();
}
bool ScreenshotSavePreviewCanvas::splitHandleContains(QPointF position) const {
    if (!comparing())
        return false;
    const QPointF delta = position - QPointF(width() * m_split, height() / 2.0);
    return std::abs(delta.x()) <= kSplitHitHalfWidth ||
           delta.x() * delta.x() + delta.y() * delta.y() <=
               kSplitThumbHitRadius * kSplitThumbHitRadius;
}
void ScreenshotSavePreviewCanvas::wheelEvent(QWheelEvent* event) {
    const double steps = snow_shot::presentation::usesPreciseWheelDelta(*event)
                             ? event->pixelDelta().y() / 100.0
                             : event->angleDelta().y() / 120.0;
    if (steps != 0)
        zoomAt(m_zoom * std::pow(1.15, steps), event->position());
    event->accept();
}
void ScreenshotSavePreviewCanvas::keyPressEvent(QKeyEvent* event) {
    const auto key = snow_shot::shortcuts::commandKey(*event);
    if (comparing() && key == Qt::Key_Left)
        setSplitRatio(m_split - 0.02);
    else if (comparing() && key == Qt::Key_Right)
        setSplitRatio(m_split + 0.02);
    else if (key == Qt::Key_Home)
        fitImage(true);
    else if (key == Qt::Key_Plus || key == Qt::Key_Equal)
        zoomAt(m_zoom * 1.15, previewViewport().center());
    else if (key == Qt::Key_Minus)
        zoomAt(m_zoom / 1.15, previewViewport().center());
    else
        QWidget::keyPressEvent(event);
}
void ScreenshotSavePreviewCanvas::changeEvent(QEvent* event) {
    if (event->type() == QEvent::LanguageChange)
        retranslate();
    QWidget::changeEvent(event);
}
void ScreenshotSavePreviewCanvas::retranslate() {
    const bool pdf = !m_pdfLayout.pageMillimeters.isEmpty();
    setAccessibleName(pdf ? tr("PDF page preview") : tr("Export comparison preview"));
    m_compareButton->setToolTip(tr("Compare with original"));
    m_compareButton->setAccessibleName(m_compareButton->toolTip());
    m_fitButton->setToolTip(pdf ? tr("Fit page to window") : tr("Fit image to window"));
    m_fitButton->setAccessibleName(m_fitButton->toolTip());
    m_actualSizeButton->setToolTip(tr("View at actual size (100%)"));
    m_actualSizeButton->setAccessibleName(m_actualSizeButton->toolTip());
}
