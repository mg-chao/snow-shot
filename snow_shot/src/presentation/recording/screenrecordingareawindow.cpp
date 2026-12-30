#include "snow_shot/platform/windowcaptureexclusion.h"
#include "snow_shot/shortcuts/shortcutresolver.h"
#include "snow_shot/presentation/screenrecordingareawindow.h"
#include "snow_shot/presentation/canvaspreferences.h"
#include "snow_shot/presentation/canvasdrawingpreferences.h"
#include "snow_shot/presentation/screenshotstylebinding.h"

#include <numbers>
#include <cmath>
#include <limits>

#include "snow_shot/presentation/screenshotgeometry.h"
#include "snow_shot/presentation/screenshotcanvastoolstyles.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/settingsadapters.h"
#include "recordingcountdownoverlay.h"
#include "screenrecordinggeometry.h"
#include "../resizegeometry.h"
#include "recordingregiondraghandle.h"
#include "recordingwebcamcontrol.h"
#include "recordingregioninputrouter.h"
#include <QApplication>
#ifdef Q_OS_MACOS
#include "snow_shot/platform/screenshotnative.h"
#import <AppKit/AppKit.h>
#endif
#include "screenrecordingperfinstrumentation.h"

#include "snow_draw_qt/snow_canvas_runtime.h"
#include "snow_draw_qt/snow_canvas_widget.h"
#include "snow_shot/presentation/crosshaircursor.h"

#include <QEvent>
#include <QEnterEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPaintEvent>
#include <QScreen>
#include <QShowEvent>
#include <QWheelEvent>
#include <QWindow>
#include <QMoveEvent>
#include <QResizeEvent>
#include <QCloseEvent>
#include <QScopedValueRollback>
#include <QRegion>
#include <QtMath>

#if defined(Q_OS_WIN) || defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {
constexpr QColor kIdleColor(0x40, 0x96, 0xff);
constexpr QColor kRecordingColor(0xf5, 0x22, 0x2d);
constexpr QColor kPausedColor(0xfa, 0xad, 0x14);
using snow_shot::presentation::recording::kRecordingResizeHitWidth;
constexpr int kMoveButtonGap = 8;
} // namespace

namespace {
QRect resizeExterior(const QRectF& selection) {
    return selection
        .adjusted(-kRecordingResizeHitWidth, -kRecordingResizeHitWidth, kRecordingResizeHitWidth,
                  kRecordingResizeHitWidth)
        .toAlignedRect();
}

QPoint logicalPixel(const QPointF& position) {
    return QPoint(qFloor(position.x()), qFloor(position.y()));
}

QRectF resizeInterior(const QRectF& selection) {
    // Preserve a usable interior when either dimension of the selection is small.
    const qreal horizontal = qMin<qreal>(kRecordingResizeHitWidth, selection.width() / 4.0);
    const qreal vertical = qMin<qreal>(kRecordingResizeHitWidth, selection.height() / 4.0);
    return selection.adjusted(horizontal, vertical, -horizontal, -vertical);
}

QPoint regionPointer(const QPointF& logicalPosition) {
#if defined(Q_OS_WIN)
    if (QGuiApplication::platformName() == QStringLiteral("windows")) {
        POINT point{};
        if (GetCursorPos(&point))
            return QPoint(point.x, point.y);
    }
#endif
#ifdef Q_OS_MACOS
    return logicalPosition.toPoint();
#else
    QScreen* screen = QGuiApplication::screenAt(logicalPosition.toPoint());
    if (!screen)
        screen = QGuiApplication::primaryScreen();
    return screen
               ? ScreenshotGeometryMapper::physicalRectForScreen(*screen).topLeft() +
                     ((logicalPosition - screen->geometry().topLeft()) * screen->devicePixelRatio())
                         .toPoint()
               : logicalPosition.toPoint();
#endif
}

QRect nativeClientGeometry(const QWidget& window) {
#if defined(Q_OS_WIN) || defined(_WIN32)
    if (QGuiApplication::platformName() == QStringLiteral("windows") &&
        window.internalWinId() != 0) {
        const HWND handle = reinterpret_cast<HWND>(window.internalWinId());
        RECT client{};
        POINT origin{};
        if (GetClientRect(handle, &client) && ClientToScreen(handle, &origin)) {
            return QRect(origin.x, origin.y, client.right - client.left,
                         client.bottom - client.top);
        }
    }
#else
    Q_UNUSED(window);
#endif
    return {};
}

QRegion borderPaintRegion(const QRectF& frame, const QRectF& selection, qreal padding,
                          qreal scale) {
    const auto border = snow_shot::presentation::recording::screenRecordingAreaBorderGeometry(
        frame, selection, padding, scale);
    QRegion region;
    for (const QRectF& strip : {border.top, border.bottom, border.left, border.right}) {
        if (!strip.isEmpty())
            region += strip.toAlignedRect();
    }
    return region;
}
} // namespace

ScreenRecordingAreaWindow::ScreenRecordingAreaWindow(QWidget* parent)
    : QWidget(parent, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint |
                          Qt::NoDropShadowWindowHint),
      m_canvasRuntime(std::make_unique<SnowCanvasRuntime>(
          SnowCanvasRuntimeConfig{snow_shot::presentation::screenshotCanvasToolStyleDefaults()})),
      m_canvas(new SnowCanvasWidget(*m_canvasRuntime, this)) {
    snow_shot::presentation::bindCanvasPreferences(*m_canvas);
    snow_shot::presentation::configureCanvasCrosshairCursor(*m_canvas);
    setAttribute(Qt::WA_TranslucentBackground, true);
    setAttribute(Qt::WA_NoSystemBackground, true);
    snow_shot::platform::prepareWindowForCaptureExclusion(this, [this]() -> std::optional<QRegion> {
        // Only follow mode guarantees a transparent interior. Children such as
        // countdowns and warnings need the actual alpha of the composed frame.
        if (!m_followCaptureActive || m_trimming || !childrenRegion().isEmpty() ||
            !qFuzzyCompare(m_viewportScale, devicePixelRatioF()))
            return std::nullopt;
        const auto border = snow_shot::presentation::recording::screenRecordingAreaBorderGeometry(
            m_frameRect, m_selectionRect, m_paddingWidth, m_viewportScale);
        return border.physicalRegion(m_viewportScale) & QRect(QPoint(), size() * m_viewportScale);
    });
    setMouseTracking(true);
    m_canvas->setMouseTracking(true);
    m_canvas->setObjectName(QStringLiteral("screenRecordingCanvas"));
    m_canvas->setAttribute(Qt::WA_TranslucentBackground, true);
    m_canvas->setAttribute(Qt::WA_NoSystemBackground, true);
    m_canvas->setAttribute(Qt::WA_OpaquePaintEvent, false);
    m_canvas->setClearBackgroundEnabled(false);
    m_canvas->setCanvasContentVisible(true);
    static_cast<void>(m_canvas->setCanvasTool(SnowCanvasTool::Select));
    m_canvas->installEventFilter(this);
    connect(m_canvas, &SnowCanvasWidget::angleAdjustmentTargetChanged, this,
            [this]() { m_angleWheelSteps.reset(); });
    connect(m_canvas, &SnowCanvasWidget::activeToolChanged, this,
            [this]() { m_angleWheelSteps.reset(); });
    snow_shot::presentation::applyScreenshotCanvasToolStyles(
        *m_canvas, snow_shot::presentation::screenshotCanvasToolStyleDefaults());
    snow_shot::presentation::bindCanvasDrawingPreferences(*m_canvasRuntime, *this);
    applyInputMode();
}

ScreenRecordingAreaWindow::~ScreenRecordingAreaWindow() {
    if (m_webcamControl) {
        disconnect(m_webcamControl, nullptr, this, nullptr);
        m_webcamControl->cancelInteraction();
    }
    m_regionDragActive = false;
    m_regionInputRouter.reset();
    m_canvas->removeEventFilter(this);
    if (m_regionDragHandle) {
        disconnect(m_regionDragHandle, nullptr, this, nullptr);
        m_regionDragHandle->stopDragging();
    }
    if (QWidget::mouseGrabber() == this)
        releaseMouse();
}

void ScreenRecordingAreaWindow::setAudioOnly(bool audioOnly) {
    if (m_audioOnly == audioOnly)
        return;
    cancelRegionInteraction();
    cancelWebcamInteraction();
    m_audioOnly = audioOnly;
    m_previewFrame = {};
    m_canvas->setVisible(!m_audioOnly && !m_trimming && !m_followCaptureActive);
    if (m_audioOnly && m_inputMode == InputMode::Drawing)
        m_inputMode = InputMode::RegionEditing;
    applyInputMode();
}

bool ScreenRecordingAreaWindow::audioOnly() const {
    return m_audioOnly;
}

void ScreenRecordingAreaWindow::setTrimming(bool enabled) {
    if (m_trimming == enabled)
        return;
    cancelRegionInteraction();
    cancelWebcamInteraction();
    m_trimming = enabled;
    if (!enabled) {
        setMinimumSize(0, 0);
        setMaximumSize(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);
    }
    if (enabled) {
        setFixedSize(size());
    }
    m_canvas->setVisible(!m_audioOnly && !enabled && !m_followCaptureActive);
    if (!enabled)
        m_previewFrame = {};
    applyInputMode();
}

void ScreenRecordingAreaWindow::setPreviewFrame(const QImage& frame) {
    if (!m_trimming)
        return;
    if (m_previewFrame.constBits() == frame.constBits() && m_previewFrame.size() == frame.size())
        return;
    m_previewFrame = frame;
    update(m_selectionRect.toAlignedRect());
}

QRect ScreenRecordingAreaWindow::recordingRegion() const {
    return m_recordingRegion;
}

void ScreenRecordingAreaWindow::setFollowCaptureActive(bool active, InputActivation activation) {
    if (m_followCaptureActive == active)
        return;
    cancelRegionInteraction();
    cancelWebcamInteraction();
    const bool restoreScreen = !active && m_captureScreen;
    m_followCaptureActive = active;
    m_captureScreen.clear();
    m_captureViewport = active ? QRectF(m_recordingRegion) : QRectF();
    if (active) {
#ifdef Q_OS_MACOS
        auto* screen = QGuiApplication::screenAt(m_recordingRegion.center());
        const QRect bounds = screen ? screen->geometry() : QRect();
        const qreal scale = 1.0;
#else
        auto* screen = ScreenshotGeometryMapper::screenForPhysicalRect(m_recordingRegion);
        const QRect bounds =
            screen ? ScreenshotGeometryMapper::physicalRectForScreen(*screen) : QRect();
        const qreal scale = screen ? screen->devicePixelRatio() : 1.0;
#endif
        if (bounds.isValid()) {
            snow_shot::presentation::recording::ScreenRecordingFollowGuideMotion guide(
                m_captureViewport.topLeft(), false);
            guide.setCrop(m_captureViewport, bounds, scale);
            if (guide.viewport().isValid()) {
                m_captureViewport = guide.viewport();
                m_captureScreen = screen;
            }
        }
        m_canvas->hide();
        layoutCaptureViewport();
    } else {
        placeRecordingRegion(m_recordingRegion, restoreScreen);
        m_canvas->setVisible(!m_audioOnly && !m_trimming);
    }
    applyInputMode(activation);
}

void ScreenRecordingAreaWindow::setCaptureViewport(const QRectF& viewport, QScreen* screen) {
    if (!m_followCaptureActive || !viewport.isValid() || viewport.isEmpty())
        return;
    for (qreal value : {viewport.x(), viewport.y(), viewport.width(), viewport.height(),
                        viewport.right(), viewport.bottom()}) {
        if (!std::isfinite(value) || std::abs(value) > std::numeric_limits<int>::max() / 2.0)
            return;
    }
    if (m_captureViewport == viewport && m_captureScreen == screen)
        return;
    m_captureViewport = viewport;
    m_captureScreen = screen;
    layoutCaptureViewport();
}

QRectF ScreenRecordingAreaWindow::captureViewport() const {
    return m_followCaptureActive ? m_captureViewport : QRectF(m_recordingRegion);
}

void ScreenRecordingAreaWindow::layoutCaptureViewport() {
    if (m_settingRegion || !m_captureViewport.isValid())
        return;
    SNOW_SHOT_RECORDING_PERF_COUNTER("area.follow_layouts", 1);
    const QScopedValueRollback<bool> settingRegion(m_settingRegion, true);
    const qreal previousScale = m_viewportScale;
    placeViewport(m_captureViewport, m_captureScreen.data(), !m_captureScreen.isNull());
    synchronizeCaptureViewport();
    if (previousScale != m_viewportScale)
        update();
    // The hidden canvas keeps its original geometry and viewport throughout follow.
}

void ScreenRecordingAreaWindow::placeViewport(const QRectF& viewport, QScreen* target,
                                              bool selectScreen) {
#ifdef Q_OS_MACOS
    Q_UNUSED(target);
    Q_UNUSED(selectScreen);
    m_logicalViewport = viewport;
    m_viewportScale = 1.0;
#else
    if (!target)
        target = ScreenshotGeometryMapper::screenForPhysicalRect(viewport.toAlignedRect());
    m_viewportScale = target ? target->devicePixelRatio() : 1.0;
    const QPointF physicalOrigin =
        target ? ScreenshotGeometryMapper::physicalRectForScreen(*target).topLeft() : QPoint();
    const QPointF logicalOrigin = target ? target->geometry().topLeft() : QPoint();
    m_logicalViewport =
        QRectF(logicalOrigin + (viewport.topLeft() - physicalOrigin) / m_viewportScale,
               viewport.size() / m_viewportScale);
#endif
    m_viewportWindowGeometry =
        snow_shot::presentation::recording::screenRecordingAreaWindowGeometry(m_logicalViewport,
                                                                              m_viewportScale)
            .windowGeometry;
    if (m_trimming)
        setFixedSize(m_viewportWindowGeometry.size());
#ifndef Q_OS_MACOS
    const bool screenChanged =
        selectScreen && target && windowHandle() && windowHandle()->screen() != target;
    if (screenChanged)
        windowHandle()->setScreen(target);
#endif
    if (geometry() != m_viewportWindowGeometry)
        setGeometry(m_viewportWindowGeometry);
#ifndef Q_OS_MACOS
    if (screenChanged && m_followCaptureActive)
        applyNativePassThrough(true);
#endif
}

QRect ScreenRecordingAreaWindow::viewportClientGeometry() const {
#ifdef Q_OS_MACOS
    // The crop and the requested window frame are both in desktop points. A hidden
    // Cocoa window can still report its old origin after QWidget::setGeometry().
    return m_viewportWindowGeometry;
#else
    return isVisible() ? nativeClientGeometry(*this) : QRect();
#endif
}

QRectF ScreenRecordingAreaWindow::localViewport(const QRectF& viewport,
                                                const QRect& nativeClient) const {
    if (nativeClient.isValid())
        return QRectF((viewport.topLeft() - nativeClient.topLeft()) / m_viewportScale,
                      viewport.size() / m_viewportScale);
    return m_logicalViewport.translated(-QPointF(mapToGlobal(QPoint())));
}

void ScreenRecordingAreaWindow::synchronizeCaptureViewport() {
    if (!m_logicalViewport.isValid())
        return;
    // Native move/paint notifications only reconcile the committed origin. Reuse
    // the mapping from the last viewport/DPI change instead of placing it again.
    const qreal scale = m_viewportScale;
    const QRectF selection = localViewport(m_captureViewport, viewportClientGeometry());
    const auto metrics = snow_shot::presentation::recording::screenRecordingAreaFrameMetrics(scale);
    const QRectF frame = metrics.expandedRect(selection);
    const qreal padding = metrics.paddingWidth;
    if (m_selectionRect != selection || m_frameRect != frame || m_paddingWidth != padding) {
        // Follow has no painted interior. Clear the old border as well as painting
        // the new one; mode changes and backing-store resizes still repaint fully.
        const QRegion damage =
            borderPaintRegion(m_frameRect, m_selectionRect, m_paddingWidth, scale) |
            borderPaintRegion(frame, selection, padding, scale);
        m_selectionRect = selection;
        m_frameRect = frame;
        m_paddingWidth = padding;
        emit selectionLayoutChanged();
        update(damage);
    }
}

bool ScreenRecordingAreaWindow::canRestoreRecordingRegion() const {
    return regionEditingEnabled() && !m_trimming && !m_regionDragActive &&
           !(m_webcamControl && m_webcamControl->interacting()) &&
           m_gestureButton == Qt::NoButton && QApplication::mouseButtons() == Qt::NoButton;
}

bool ScreenRecordingAreaWindow::restoreRecordingRegion(const QRect& requestedRegion) {
    if (!canRestoreRecordingRegion())
        return false;
    const QRect region =
        snow_shot::presentation::recording::screenRecordingNormalizedRegion(requestedRegion);
    if (!region.isValid() || region.isEmpty())
        return false;
    cancelWebcamInteraction();
    applyRegionDragGeometry(region);
    return true;
}

void ScreenRecordingAreaWindow::setRecordingRegion(const QRect& requestedRegion) {
    cancelRegionInteraction();
    cancelWebcamInteraction();
    const QRect region =
        snow_shot::presentation::recording::screenRecordingNormalizedRegion(requestedRegion);
    if (!region.isValid() || region.isEmpty()) {
        return;
    }
    const bool opensNewRegion = m_recordingRegion.isValid() && m_recordingRegion != region;
    placeRecordingRegion(region);
    if (opensNewRegion && m_canvasRuntime != nullptr)
        static_cast<void>(m_canvasRuntime->clearDocumentPreservingViewports());
}

void ScreenRecordingAreaWindow::placeRecordingRegion(const QRect& region, bool restoreFromFollow) {
    const QScopedValueRollback<bool> settingRegion(m_settingRegion, true);
    m_recordingRegion = region;
    QScreen* target = nullptr;
#ifndef Q_OS_MACOS
    target = ScreenshotGeometryMapper::screenForPhysicalRect(region);
#endif
    placeViewport(QRectF(region), target, restoreFromFollow);
    const qreal scale = m_viewportScale;
    QRect client = viewportClientGeometry();
#ifdef Q_OS_WIN
    if (!client.isValid() && target &&
        QGuiApplication::platformName() == QStringLiteral("windows")) {
        // Model Qt's native placement until the HWND becomes visible.
        const QPoint physicalOrigin =
            ScreenshotGeometryMapper::physicalRectForScreen(*target).topLeft();
        const QPoint windowOrigin =
            physicalOrigin + (QPointF(pos() - target->geometry().topLeft()) * scale).toPoint();
        client = QRect(windowOrigin, (QSizeF(size()) * scale).toSize());
    }
#endif
    m_selectionRect = localViewport(QRectF(region), client);
    const auto metrics = snow_shot::presentation::recording::screenRecordingAreaFrameMetrics(scale);
    m_frameRect = metrics.expandedRect(m_selectionRect);
    m_paddingWidth = metrics.paddingWidth;
    const QSizeF clientSize = client.isValid() ? QSizeF(client.size()) : QSizeF(size()) * scale;
    m_physicalInsets = QMarginsF(m_selectionRect.left() * scale, m_selectionRect.top() * scale,
                                 clientSize.width() - m_selectionRect.right() * scale,
                                 clientSize.height() - m_selectionRect.bottom() * scale);
    if (m_canvas != nullptr) {
        m_canvas->setGeometry(m_selectionRect.toAlignedRect());
        updateCanvasTextBounds();
        m_canvas->raise();
    }
    layoutCountdownOverlay();
    layoutRegionDragHandle();
    emit selectionLayoutChanged();
    update();
}

void ScreenRecordingAreaWindow::setRecordingState(ScreenshotToolPalette::RecordingState state) {
    if (m_state == state) {
        return;
    }
    cancelWebcamInteraction();
    m_state = state;
    cancelRegionInteraction();
    applyInputMode();
}

void ScreenRecordingAreaWindow::setInputMode(InputMode mode) {
    if (m_inputMode == mode) {
        applyInputMode();
        return;
    }
    cancelWebcamInteraction();
    m_inputMode = mode;
    m_angleWheelSteps.reset();
    cancelRegionInteraction();
    m_gestureButton = Qt::NoButton;
    applyInputMode();
}

ScreenRecordingAreaWindow::InputMode ScreenRecordingAreaWindow::inputMode() const {
    return m_inputMode;
}

void ScreenRecordingAreaWindow::setDrawingBlocked(bool blocked) {
    if (m_drawingBlocked == blocked) {
        return;
    }
    cancelWebcamInteraction();
    m_drawingBlocked = blocked;
    cancelRegionInteraction();
    m_gestureButton = Qt::NoButton;
    applyInputMode();
}

bool ScreenRecordingAreaWindow::drawingBlocked() const {
    return m_drawingBlocked || m_followCaptureActive || m_audioOnly;
}

void ScreenRecordingAreaWindow::startCountdown(int seconds) {
    cancelWebcamInteraction();
    if (m_countdownOverlay == nullptr) {
        m_countdownOverlay =
            new snow_shot::presentation::recording::RecordingCountdownOverlay(this);
    }
    m_countdownOverlay->start(seconds);
    layoutWebcamControl();
    layoutCountdownOverlay();
    // The indicator must stay above the annotation canvas.
    m_countdownOverlay->raise();
    update();
}

void ScreenRecordingAreaWindow::updateCountdown(qint64 remainingMilliseconds) {
    if (m_countdownOverlay == nullptr) {
        return;
    }
    m_countdownOverlay->setRemainingMilliseconds(remainingMilliseconds);
}

void ScreenRecordingAreaWindow::clearCountdown() {
    if (m_countdownOverlay == nullptr) {
        return;
    }
    m_countdownOverlay->clear();
    layoutWebcamControl();
    update();
}

bool ScreenRecordingAreaWindow::countdownActive() const {
    return m_countdownOverlay != nullptr && m_countdownOverlay->active();
}

void ScreenRecordingAreaWindow::layoutCountdownOverlay() {
    if (m_countdownOverlay == nullptr) {
        return;
    }
    const QPointF center = m_selectionRect.center();
    const int side = snow_shot::presentation::recording::screenRecordingCountdownIndicatorSize;
    m_countdownOverlay->setGeometry(qRound(center.x()) - side / 2, qRound(center.y()) - side / 2,
                                    side, side);
}

void ScreenRecordingAreaWindow::setWebcamOverlay(const QRectF& bounds, const QSize& region,
                                                 int size, const QPoint& offset,
                                                 const QPoint& fittedOffset, bool circle) {
    m_webcamVisible = !bounds.isEmpty() && region.isValid();
    if (m_webcamVisible) {
        if (!m_webcamControl) {
            m_webcamControl = new RecordingWebcamControl(this);
            connect(m_webcamControl, &RecordingWebcamControl::layoutPreviewed, this,
                    &ScreenRecordingAreaWindow::webcamLayoutPreviewed);
            connect(m_webcamControl, &RecordingWebcamControl::layoutCommitted, this,
                    &ScreenRecordingAreaWindow::webcamLayoutCommitted);
            connect(m_webcamControl, &RecordingWebcamControl::orientationRequested, this,
                    [this](int action) {
                        if (m_webcamVisible && regionEditingEnabled() && !m_trimming &&
                            !countdownActive() && isVisible() && !m_webcamControl->interacting())
                            emit webcamOrientationRequested(action);
                    });
            connect(m_webcamControl, &RecordingWebcamControl::interactionChanged, this,
                    [this] { updateNativeMouseRouting(regionPointer(QCursor::pos())); });
        }
        m_webcamControl->present(bounds, region, size, offset, fittedOffset, circle);
    }
    layoutWebcamControl();
    updateNativeMouseRouting(regionPointer(QCursor::pos()));
}

void ScreenRecordingAreaWindow::cancelWebcamInteraction() {
    if (m_webcamControl)
        m_webcamControl->cancelInteraction();
}

void ScreenRecordingAreaWindow::layoutWebcamControl() {
    if (!m_webcamControl)
        return;
    const bool visible = m_webcamVisible && regionEditingEnabled() && !m_trimming &&
                         !countdownActive() && isVisible();
    if (!visible)
        cancelWebcamInteraction();
    m_webcamControl->setVisible(visible);
    if (visible)
        m_webcamControl->raise();
}

void ScreenRecordingAreaWindow::layoutRegionDragHandle() {
    layoutWebcamControl();
    const QPoint corner(qCeil(m_selectionRect.left()), qCeil(m_selectionRect.top()));
    const QRect bounds = QRect(corner, QSize(qFloor(m_selectionRect.right()) - corner.x(),
                                             qFloor(m_selectionRect.bottom()) - corner.y()))
                             .intersected(rect());
    const bool editable =
        regionEditingEnabled() && isVisible() && m_recordingRegion.isValid() && !bounds.isEmpty();
    if (!editable) {
        if (m_regionDragHandle)
            m_regionDragHandle->hide();
        m_regionInputRouter.reset();
        return;
    }
    if (!m_regionDragHandle) {
        m_regionDragHandle = new RecordingRegionDragHandle(this);
        connect(m_regionDragHandle, &RecordingRegionDragHandle::dragStarted, this,
                [this](const QPointF& point) { beginRegionDrag(regionPointer(point), {}); });
        connect(m_regionDragHandle, &RecordingRegionDragHandle::dragMoved, this,
                [this](const QPointF& point) { updateRegionDrag(regionPointer(point)); });
        connect(m_regionDragHandle, &RecordingRegionDragHandle::dragFinished, this,
                [this](const QPointF& point) {
                    updateRegionDrag(regionPointer(point));
                    finishRegionInteraction();
                });
        connect(m_regionDragHandle, &RecordingRegionDragHandle::dragCancelled, this,
                &ScreenRecordingAreaWindow::cancelRegionInteraction);
    }
    const int side =
        qMin(RecordingRegionDragHandle::controlSize, qMin(bounds.width(), bounds.height()));
    const int rightInset = qMin(kMoveButtonGap, (bounds.width() - side) / 2);
    const int bottomInset = qMin(kMoveButtonGap, (bounds.height() - side) / 2);
    m_regionDragHandle->setFixedSize(side, side);
    m_regionDragHandle->move(bounds.right() + 1 - side - rightInset,
                             bounds.bottom() + 1 - side - bottomInset);
    m_regionDragHandle->show();
    m_regionDragHandle->raise();
    // Webcam controls take priority where the two controls overlap in a small region.
    layoutWebcamControl();
    // Trim previews already accept input across the whole window.
    if (m_trimming) {
        m_regionInputRouter.reset();
        return;
    }
    if (!m_regionInputRouter) {
        m_regionInputRouter = std::make_unique<RecordingRegionInputRouter>(
            [this](const QPoint& point) { updateNativeMouseRouting(point); });
    }
    updateNativeMouseRouting(regionPointer(QCursor::pos()));
}

QRegion ScreenRecordingAreaWindow::regionInteractionRegion() const {
    if (!regionEditingEnabled())
        return {};
    if (m_trimming)
        return QRegion(rect());
    const QRectF inner = resizeInterior(m_selectionRect);
    const QRect interior(QPoint(qFloor(inner.left()) + 1, qFloor(inner.top()) + 1),
                         QPoint(qCeil(inner.right()) - 1, qCeil(inner.bottom()) - 1));
    QRegion input =
        QRegion(resizeExterior(m_selectionRect).intersected(rect())) - QRegion(interior);
    if (m_regionDragHandle && m_regionDragHandle->isVisible() && m_regionDragHandle->isEnabled())
        input |= m_regionDragHandle->geometry();
    if (m_webcamControl && m_webcamControl->isVisible())
        input |= m_webcamControl->mask().translated(m_webcamControl->pos());
    return input;
}

void ScreenRecordingAreaWindow::updateNativeMouseRouting(const QPoint& desktopPosition) {
    if (!regionEditingEnabled() || !isVisible())
        return;
#ifdef Q_OS_WIN
    const QRect client = nativeClientGeometry(*this);
    const QPointF local = QPointF(desktopPosition - client.topLeft()) / devicePixelRatioF();
#else
    const QPointF local = mapFromGlobal(desktopPosition);
#endif
    // Keep annotations visible without letting their nonzero alpha intercept
    // interior clicks. The observer queues routing work onto the UI thread; the
    // system mouse hook never waits for these native window operations.
    applyNativePassThrough(!m_regionDragActive &&
                           !(m_webcamControl && m_webcamControl->interacting()) &&
                           !regionInteractionRegion().contains(logicalPixel(local)));
}

QColor ScreenRecordingAreaWindow::inputSurfaceColor() const {
    const bool interactive = drawingEnabled();
    // Windows passes mouse input through zero-alpha pixels in layered windows.
    return interactive ? QColor(0, 0, 0, 2) : QColor(Qt::transparent);
}

SnowCanvasWidget* ScreenRecordingAreaWindow::canvas() const {
    return m_canvas;
}

QRect ScreenRecordingAreaWindow::canvasGeometry() const {
    return m_canvas != nullptr ? m_canvas->geometry() : QRect();
}

bool ScreenRecordingAreaWindow::eventFilter(QObject* watched, QEvent* event) {
    if (!event || !watched || !watched->isWidgetType())
        return QWidget::eventFilter(watched, event);
    // A hidden canvas receives its pending resize just before it is shown.
    if (watched == m_canvas && event->type() == QEvent::Show)
        updateCanvasTextBounds();
    if (watched == m_canvas && regionEditingEnabled()) {
        if (event->type() == QEvent::Enter) {
            updateRegionCursor(mapFromGlobal(static_cast<QEnterEvent*>(event)->globalPosition()));
        } else if (event->type() == QEvent::MouseMove) {
            updateRegionCursor(mapFromGlobal(static_cast<QMouseEvent*>(event)->globalPosition()));
        } else if (event->type() == QEvent::MouseButtonPress ||
                   event->type() == QEvent::MouseButtonDblClick) {
            auto* mouse = static_cast<QMouseEvent*>(event);
            const auto edges = resizeEdgesAt(mapFromGlobal(mouse->globalPosition()));
            if (mouse->button() == Qt::LeftButton && edges) {
                beginRegionDrag(regionPointer(mouse->globalPosition()), edges);
                return true;
            }
        }
    }
    if (watched != m_canvas || !drawingEnabled()) {
        return QWidget::eventFilter(watched, event);
    }

    switch (event->type()) {
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonDblClick: {
        const auto* mouse = static_cast<QMouseEvent*>(event);
        if (m_gestureButton == Qt::NoButton &&
            (mouse->button() == Qt::LeftButton ||
             (mouse->button() == Qt::RightButton &&
              m_canvas->hasQuickSelectionTargetAt(mouse->position(), Qt::RightButton)))) {
            m_gestureButton = mouse->button();
        }
        break;
    }
    case QEvent::MouseButtonRelease: {
        const auto* mouse = static_cast<QMouseEvent*>(event);
        if (mouse->button() == m_gestureButton) {
            m_gestureButton = Qt::NoButton;
        }
        break;
    }
    case QEvent::Wheel: {
        if (m_canvas->hasActiveTextEditing() || m_canvas->canvasTool() == SnowCanvasTool::Text ||
            m_canvas->canvasTool() == SnowCanvasTool::SerialNumber)
            return false;
        auto* wheel = static_cast<QWheelEvent*>(event);
        if (snow_shot::presentation::angleWheelTarget(*m_canvas)) {
            if ((wheel->modifiers() & ~Qt::ShiftModifier) != Qt::NoModifier) {
                m_angleWheelSteps.reset();
                return false;
            }
            const int steps = m_angleWheelSteps.consume(*wheel);
            if (steps != 0)
                static_cast<void>(m_canvas->adjustAngleValue(
                    steps * (wheel->modifiers().testFlag(Qt::ShiftModifier) ? 0.1 : 1.0) *
                    std::numbers::pi / 180.0));
            wheel->accept();
            return true;
        }
        m_angleWheelSteps.reset();
        if (wheel->modifiers() != Qt::NoModifier)
            return false;
        const int delta =
            !wheel->pixelDelta().isNull() ? wheel->pixelDelta().y() : wheel->angleDelta().y();
        if (delta != 0) {
            emit drawingWheelRequested(delta > 0 ? 1 : -1);
        }
        wheel->accept();
        return true;
    }
    case QEvent::KeyPress: {
        m_angleWheelSteps.reset();
        auto* key = static_cast<QKeyEvent*>(event);
        if (snow_shot::shortcuts::commandKey(*key) != Qt::Key_Escape || key->isAutoRepeat()) {
            break;
        }
        if (m_canvas->hasActiveTextEditing()) {
            return false;
        }
        if (m_gestureButton != Qt::NoButton) {
            m_gestureButton = Qt::NoButton;
            return false;
        }
        emit drawingDeactivationRequested();
        key->accept();
        return true;
    }
    default:
        break;
    }
    return QWidget::eventFilter(watched, event);
}

void ScreenRecordingAreaWindow::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    SNOW_SHOT_RECORDING_PERF_MILESTONE("area.show_event");
    applyInputMode();
    scheduleGeometrySynchronization();
}

void ScreenRecordingAreaWindow::applyInputMode(InputActivation activation) {
    m_canvas->clearCursorForLayer(SnowCanvasCursorLayer::Host);
    unsetCursor();
    if (windowHandle() != nullptr) {
        windowHandle()->unsetCursor();
    }
    const bool drawing = drawingEnabled();
    const bool interactive = drawing || regionEditingEnabled();
    setAttribute(Qt::WA_TransparentForMouseEvents, !interactive);
    setAttribute(Qt::WA_ShowWithoutActivating, !interactive);
    setFocusPolicy(interactive ? Qt::StrongFocus : Qt::NoFocus);
    if (m_canvas != nullptr) {
        m_canvas->setInteractionEnabled(drawing);
        m_canvas->setFocusPolicy(drawing ? Qt::StrongFocus : Qt::NoFocus);
        m_canvas->update();
    }
    applyNativePassThrough(!interactive);
    layoutRegionDragHandle();
    update();
    if (!drawing && m_canvas != nullptr) {
        m_canvas->clearFocus();
    }
    if (activation == InputActivation::Activate)
        activateInput();
}

bool ScreenRecordingAreaWindow::activateInput() {
    const bool drawing = drawingEnabled();
    if (!isVisible() || (!drawing && !regionEditingEnabled())) {
        return false;
    }
    activateWindow();
    if (drawing && m_canvas != nullptr) {
        m_canvas->setFocus(Qt::OtherFocusReason);
    } else {
        setFocus(Qt::OtherFocusReason);
    }
    return true;
}

void ScreenRecordingAreaWindow::updateRegionCursor(const QPointF& position) {
    const Qt::Edges edges = resizeEdgesAt(position);
    if (edges) {
        setRegionCursor(edges);
    } else {
        m_canvas->clearCursorForLayer(SnowCanvasCursorLayer::Host);
        unsetCursor();
        if (windowHandle())
            windowHandle()->unsetCursor();
    }
}

void ScreenRecordingAreaWindow::setRegionCursor(Qt::Edges edges) {
    const QCursor cursor(
        (edges == (Qt::LeftEdge | Qt::TopEdge) || edges == (Qt::RightEdge | Qt::BottomEdge))
            ? Qt::SizeFDiagCursor
        : (edges == (Qt::RightEdge | Qt::TopEdge) || edges == (Qt::LeftEdge | Qt::BottomEdge))
            ? Qt::SizeBDiagCursor
        : edges.testFlag(Qt::LeftEdge) || edges.testFlag(Qt::RightEdge) ? Qt::SizeHorCursor
        : edges.testFlag(Qt::TopEdge) || edges.testFlag(Qt::BottomEdge) ? Qt::SizeVerCursor
                                                                        : Qt::SizeAllCursor);
    // The canvas retains its tool cursor even with drawing disabled. Match pinned
    // windows by owning the host layer and the native surface during region editing.
    m_canvas->setCursorForLayer(SnowCanvasCursorLayer::Host, cursor);
    setCursor(cursor);
    if (windowHandle() != nullptr) {
        windowHandle()->setCursor(cursor);
    }
}

bool ScreenRecordingAreaWindow::regionEditingEnabled() const {
    return !m_followCaptureActive && !m_windowBlocked &&
           ((m_trimming && !m_audioOnly) ||
            (!m_trimming && m_inputMode == InputMode::RegionEditing &&
             m_state == ScreenshotToolPalette::RecordingState::Idle && !m_drawingBlocked));
}

bool ScreenRecordingAreaWindow::drawingEnabled() const {
    return m_inputMode == InputMode::Drawing && !drawingBlocked() && !m_windowBlocked;
}

Qt::Edges ScreenRecordingAreaWindow::resizeEdgesAt(const QPointF& position) const {
    if (m_trimming || !regionEditingEnabled() ||
        !resizeExterior(m_selectionRect).intersected(rect()).contains(logicalPixel(position))) {
        return {};
    }
    Qt::Edges edges;
    const QRectF interior = resizeInterior(m_selectionRect);
    if (position.x() <= interior.left()) {
        edges |= Qt::LeftEdge;
    } else if (position.x() >= interior.right()) {
        edges |= Qt::RightEdge;
    }
    if (position.y() <= interior.top()) {
        edges |= Qt::TopEdge;
    } else if (position.y() >= interior.bottom()) {
        edges |= Qt::BottomEdge;
    }
    return edges;
}

int ScreenRecordingAreaWindow::minimumRegionExtent() const {
#ifdef Q_OS_MACOS
    return snow_shot::presentation::recording::screenRecordingMinimumExtent(devicePixelRatioF());
#else
    return snow_shot::presentation::recording::screenRecordingMinimumExtent();
#endif
}

void ScreenRecordingAreaWindow::beginRegionDrag(const QPoint& pointer, Qt::Edges edges) {
    if (!regionEditingEnabled() || m_regionDragActive)
        return;
    if (!m_trimming && !edges && (!m_regionDragHandle || !m_regionDragHandle->isDragging()))
        return;
    activateInput();
    m_regionDragOrigin = pointer;
    m_regionDragRect = m_recordingRegion;
    m_regionDragEdges = edges;
    m_regionEffectiveEdges = edges;
    m_regionDragActive = true;
    m_regionDragSource =
        (edges || (m_trimming && (!m_regionDragHandle || !m_regionDragHandle->isDragging())))
            ? static_cast<QWidget*>(this)
            : m_regionDragHandle;
    applyNativePassThrough(false);
    if (m_regionDragSource == this)
        grabMouse();
    setRegionCursor(edges);
    emit regionInteractionStarted();
}

void ScreenRecordingAreaWindow::updateRegionDrag(const QPoint& pointer) {
    if (!m_regionDragActive)
        return;
    const QPoint delta = pointer - m_regionDragOrigin;
    QRect next = m_regionDragRect.translated(delta);
    if (m_regionDragEdges) {
        namespace geometry = snow_shot::presentation::resize_geometry;
        const auto drag = geometry::dragGeometry(m_regionDragRect, m_regionDragEdges, delta,
                                                 m_regionEffectiveEdges);
        m_regionEffectiveEdges = drag.edges;
        int minimum = minimumRegionExtent();
#ifdef Q_OS_MACOS
        const QRect candidate =
            geometry::anchoredRect(m_regionDragRect, m_regionDragEdges, drag.edges,
                                   drag.requestedSize.expandedTo(QSize(1, 1)));
        if (QScreen* target = QGuiApplication::screenAt(candidate.center()))
            minimum = snow_shot::presentation::recording::screenRecordingMinimumExtent(
                target->devicePixelRatio());
#endif
        next = geometry::anchoredRect(m_regionDragRect, m_regionDragEdges, drag.edges,
                                      drag.requestedSize.expandedTo(QSize(minimum, minimum)));
    }
    applyRegionDragGeometry(next);
    setRegionCursor(m_regionEffectiveEdges);
}

void ScreenRecordingAreaWindow::applyRegionDragGeometry(const QRect& region) {
    const QRect previous = m_recordingRegion;
#ifdef Q_OS_MACOS
    // Moving a tiny region onto a lower-density display must retain the physical minimum.
    placeRecordingRegion(
        snow_shot::presentation::recording::screenRecordingNormalizedRegion(region));
#else
    placeRecordingRegion(region);
#endif
    if (previous != m_recordingRegion)
        emit recordingRegionChanged(m_recordingRegion);
}

void ScreenRecordingAreaWindow::cancelRegionInteraction() {
    if (!m_regionDragActive || m_cancellingRegionInteraction)
        return;
    const QScopedValueRollback<bool> cancelling(m_cancellingRegionInteraction, true);
    applyRegionDragGeometry(m_regionDragRect);
    finishRegionInteraction();
}

void ScreenRecordingAreaWindow::finishRegionInteraction() {
    if (!m_regionDragActive)
        return;
    synchronizeWindowGeometry();
    m_regionDragActive = false;
    m_regionDragSource = nullptr;
    if (m_regionDragHandle)
        m_regionDragHandle->stopDragging();
    if (QWidget::mouseGrabber() == this)
        releaseMouse();
    emit regionInteractionFinished();
    updateNativeMouseRouting(regionPointer(QCursor::pos()));
}

void ScreenRecordingAreaWindow::layoutSelection() {
#ifdef Q_OS_MACOS
    const qreal scale = 1.0;
#else
    const qreal scale = devicePixelRatioF();
#endif
    QRectF selection = QRectF(rect()).marginsRemoved(
        QMarginsF(m_physicalInsets.left() / scale, m_physicalInsets.top() / scale,
                  m_physicalInsets.right() / scale, m_physicalInsets.bottom() / scale));
    const auto metrics = snow_shot::presentation::recording::screenRecordingAreaFrameMetrics(scale);
    QRectF frame = metrics.expandedRect(selection);
    qreal padding = metrics.paddingWidth;
    const auto nativeGeometry = snow_shot::presentation::recording::screenRecordingObservedGeometry(
        nativeClientGeometry(*this), scale, m_physicalInsets.toMargins());
    if (nativeGeometry.recordingRegion.isValid()) {
        selection = nativeGeometry.selectionRect;
        frame = nativeGeometry.frameRect;
        padding = nativeGeometry.paddingWidth;
    }
    if (m_selectionRect == selection && m_frameRect == frame && m_paddingWidth == padding) {
        return;
    }
    m_selectionRect = selection;
    m_frameRect = frame;
    m_paddingWidth = padding;
    m_canvas->setGeometry(m_selectionRect.toAlignedRect());
    updateCanvasTextBounds();
    layoutCountdownOverlay();
    layoutRegionDragHandle();
    emit selectionLayoutChanged();
    update();
}

void ScreenRecordingAreaWindow::updateCanvasTextBounds() {
    // At fractional scale the aligned widget can extend past the captured pixels.
    const QRectF capture = m_selectionRect.translated(-m_canvas->pos());
    bool invertible = false;
    const auto viewToCanvas = m_canvas->canvasToViewTransform().inverted(&invertible);
    m_canvas->setTextEditingBounds(invertible && capture.isValid()
                                       ? std::optional<QRectF>(viewToCanvas.mapRect(capture))
                                       : std::nullopt);
}

void ScreenRecordingAreaWindow::scheduleGeometrySynchronization() {
    if (m_geometrySyncPending) {
        return;
    }
    m_geometrySyncPending = true;
    QMetaObject::invokeMethod(
        this,
        [this]() {
            m_geometrySyncPending = false;
            SNOW_SHOT_RECORDING_PERF_MILESTONE("area.geometry_sync_entered");
            synchronizeWindowGeometry();
            SNOW_SHOT_RECORDING_PERF_MILESTONE("area.geometry_synchronized");
        },
        Qt::QueuedConnection);
}

void ScreenRecordingAreaWindow::synchronizeWindowGeometry(const QEvent* geometryEvent) {
    if (m_settingRegion || !m_recordingRegion.isValid()) {
        return;
    }
    if (m_followCaptureActive) {
        if (geometry() != m_viewportWindowGeometry)
            layoutCaptureViewport();
        else
            synchronizeCaptureViewport();
        return;
    }
#ifdef Q_OS_MACOS
    if (geometry() == m_viewportWindowGeometry)
        return;
    if (!geometryEvent) {
        const QScopedValueRollback<bool> settingRegion(m_settingRegion, true);
        setGeometry(m_viewportWindowGeometry);
        return;
    }
    // Let native placement finish before restoring the selected frame. Only
    // explicit QWidget moves and resizes may feed back into the capture region.
    if (geometryEvent->spontaneous() || !isVisible()) {
        scheduleGeometrySynchronization();
        return;
    }
    m_viewportWindowGeometry = geometry();
#else
    Q_UNUSED(geometryEvent);
#endif
#if defined(Q_OS_WIN) || defined(_WIN32)
    // QWidget delivers its initial move/resize before applying geometry to a hidden HWND.
    // The deferred observation after Show/WM_WINDOWPOSCHANGED sees the committed client pixels.
    if (QGuiApplication::platformName() == QStringLiteral("windows") &&
        !IsWindowVisible(reinterpret_cast<HWND>(internalWinId()))) {
        return;
    }
#endif
    layoutSelection();
#ifdef Q_OS_MACOS
    const QRect region = m_selectionRect.translated(geometry().topLeft()).toRect();
#else
    const qreal scale = devicePixelRatioF();
    const QScreen* currentScreen = screen();
    const QPoint logicalOrigin =
        currentScreen != nullptr ? currentScreen->geometry().topLeft() : QPoint();
    const QPoint physicalOrigin =
        currentScreen != nullptr
            ? ScreenshotGeometryMapper::physicalRectForScreen(*currentScreen).topLeft()
            : QPoint();
    const QPointF selectionOrigin = QPointF(mapToGlobal(QPoint())) + m_selectionRect.topLeft();
    QRect region(physicalOrigin.x() + qRound((selectionOrigin.x() - logicalOrigin.x()) * scale),
                 physicalOrigin.y() + qRound((selectionOrigin.y() - logicalOrigin.y()) * scale),
                 qRound(m_selectionRect.width() * scale), qRound(m_selectionRect.height() * scale));
    const auto nativeGeometry = snow_shot::presentation::recording::screenRecordingObservedGeometry(
        nativeClientGeometry(*this), scale, m_physicalInsets.toMargins());
    if (nativeGeometry.recordingRegion.isValid()) {
        region = nativeGeometry.recordingRegion;
    }
#endif
    if (region.width() >= minimumRegionExtent() && region.height() >= minimumRegionExtent() &&
        region != m_recordingRegion) {
        m_recordingRegion = region;
        emit recordingRegionChanged(region);
    }
}

bool ScreenRecordingAreaWindow::event(QEvent* event) {
    if (event->type() == QEvent::WindowBlocked || event->type() == QEvent::WindowUnblocked) {
        m_windowBlocked = event->type() == QEvent::WindowBlocked;
        cancelRegionInteraction();
        applyInputMode();
    }
    if (m_regionEscapeRelease && event->type() == QEvent::KeyRelease &&
        static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape) {
        m_regionEscapeRelease = false;
        return true;
    }
    if (m_regionDragActive &&
        (event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress) &&
        static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape) {
        if (event->type() == QEvent::KeyPress) {
            m_regionEscapeRelease = true;
            cancelRegionInteraction();
        }
        event->accept();
        return true;
    }
    if (event->type() == QEvent::Hide || event->type() == QEvent::WindowDeactivate ||
        (event->type() == QEvent::UngrabMouse && m_regionDragSource == this))
        cancelRegionInteraction();
    if (event->type() == QEvent::Hide) {
        if (m_regionDragHandle)
            m_regionDragHandle->hide();
        m_regionInputRouter.reset();
    }
    const bool handled = QWidget::event(event);
    if (event->type() == QEvent::WinIdChange)
        emit captureSurfaceChanged();
    // A translucent backing-store flush can round the native surface by one pixel
    // after the last resize event, without delivering another logical resize.
    if (event->type() == QEvent::DevicePixelRatioChange ||
        event->type() == QEvent::ScreenChangeInternal) {
        if (m_followCaptureActive)
            layoutCaptureViewport();
        else
            synchronizeWindowGeometry();
    } else if (event->type() == QEvent::UpdateRequest) {
        // A pending native position notification already observes the post-flush
        // geometry. Otherwise reconcile now without allocating another GUI event.
        if (!m_followCaptureActive || !m_geometrySyncPending)
            synchronizeWindowGeometry();
    }
    return handled;
}

void ScreenRecordingAreaWindow::moveEvent(QMoveEvent* event) {
    QWidget::moveEvent(event);
    synchronizeWindowGeometry(event);
    layoutRegionDragHandle();
}

void ScreenRecordingAreaWindow::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    synchronizeWindowGeometry(event);
    layoutRegionDragHandle();
}

void ScreenRecordingAreaWindow::closeEvent(QCloseEvent* event) {
    event->ignore();
    emit closeRequested();
}

void ScreenRecordingAreaWindow::enterEvent(QEnterEvent* event) {
    if (regionEditingEnabled())
        updateRegionCursor(event->position());
    QWidget::enterEvent(event);
}

void ScreenRecordingAreaWindow::mousePressEvent(QMouseEvent* event) {
    const auto edges = resizeEdgesAt(event->position());
    if (event->button() == Qt::LeftButton && (edges || m_trimming)) {
        beginRegionDrag(regionPointer(event->globalPosition()), edges);
        event->accept();
        return;
    }
    QWidget::mousePressEvent(event);
}

void ScreenRecordingAreaWindow::mouseMoveEvent(QMouseEvent* event) {
    if (m_regionDragActive && m_regionDragSource == this) {
        if (event->buttons().testFlag(Qt::LeftButton))
            updateRegionDrag(regionPointer(event->globalPosition()));
        else
            cancelRegionInteraction();
        event->accept();
        return;
    }
    if (regionEditingEnabled())
        updateRegionCursor(event->position());
    QWidget::mouseMoveEvent(event);
}

void ScreenRecordingAreaWindow::mouseReleaseEvent(QMouseEvent* event) {
    if (m_regionDragActive && m_regionDragSource == this && event->button() == Qt::LeftButton) {
        updateRegionDrag(regionPointer(event->globalPosition()));
        finishRegionInteraction();
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

bool ScreenRecordingAreaWindow::nativeEvent(const QByteArray& eventType, void* message,
                                            qintptr* result) {
#if defined(Q_OS_WIN) || defined(_WIN32)
    const auto* msg = static_cast<MSG*>(message);
    if (msg != nullptr && result != nullptr) {
        if (m_regionDragActive &&
            (msg->message == WM_CANCELMODE || (msg->message == WM_CAPTURECHANGED &&
                                               reinterpret_cast<HWND>(msg->lParam) != msg->hwnd))) {
            cancelRegionInteraction();
        }
        if (m_webcamControl && m_webcamControl->interacting() &&
            (msg->message == WM_CANCELMODE || (msg->message == WM_CAPTURECHANGED &&
                                               reinterpret_cast<HWND>(msg->lParam) != msg->hwnd)))
            cancelWebcamInteraction();
        if ((m_regionDragActive || (m_webcamControl && m_webcamControl->interacting())) &&
            msg->message == WM_NCHITTEST) {
            *result = HTCLIENT;
            return true;
        }
        if (msg->message == WM_WINDOWPOSCHANGED) {
            scheduleGeometrySynchronization();
        }
        if (msg->message == WM_NCHITTEST) {
            POINT point{static_cast<short>(LOWORD(msg->lParam)),
                        static_cast<short>(HIWORD(msg->lParam))};
            ScreenToClient(msg->hwnd, &point);
            const QPointF local(point.x / devicePixelRatioF(), point.y / devicePixelRatioF());
            const bool interactive = drawingEnabled();
            *result = interactive || regionInteractionRegion().contains(logicalPixel(local))
                          ? HTCLIENT
                          : HTTRANSPARENT;
            return true;
        }
    }
#endif
    return QWidget::nativeEvent(eventType, message, result);
}

void ScreenRecordingAreaWindow::applyNativePassThrough(bool enabled) {
#if defined(Q_OS_WIN) || defined(_WIN32)
    if (QGuiApplication::platformName() != QStringLiteral("windows")) {
        return;
    }
    const HWND handle = reinterpret_cast<HWND>(winId());
    if (handle == nullptr) {
        return;
    }
    const LONG_PTR previous = GetWindowLongPtrW(handle, GWL_EXSTYLE);
    LONG_PTR next = enabled ? previous | WS_EX_TRANSPARENT : previous & ~WS_EX_TRANSPARENT;
    const bool focusable = drawingEnabled() || regionEditingEnabled();
    next = focusable ? next & ~WS_EX_NOACTIVATE : next | WS_EX_NOACTIVATE;
    if (next != previous) {
        SetWindowLongPtrW(handle, GWL_EXSTYLE, next);
        SetWindowPos(handle, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE |
                         SWP_FRAMECHANGED);
    }
#elif defined(Q_OS_MACOS)
    if (QGuiApplication::platformName() != QStringLiteral("cocoa"))
        return;
    NSView* view = reinterpret_cast<NSView*>(winId());
    NSWindow* window = view.window;
    window.ignoresMouseEvents = enabled;
    snow_shot::platform::configureScreenRecordingAreaWindow(this);
#else
    Q_UNUSED(enabled);
#endif
}

void ScreenRecordingAreaWindow::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event);
    SNOW_SHOT_RECORDING_PERF_MILESTONE("area.first_paint_begin");
    SNOW_SHOT_RECORDING_PERF_COUNTER("area.paints", 1);
    QColor color = kIdleColor;
    if (countdownActive()) {
        // The waiting state reuses the paused border colour until the delayed
        // start swaps it for the recording colour.
        color = kPausedColor;
    } else if (m_state == ScreenshotToolPalette::RecordingState::Recording) {
        color = kRecordingColor;
    } else if (m_state == ScreenshotToolPalette::RecordingState::Paused) {
        color = kPausedColor;
    }

    QPainter painter(this);
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    painter.fillRect(rect(), Qt::transparent);
    // The clear above already left the selection fully transparent. Repainting it
    // with a zero-alpha surface colour would rewrite most of the window for no
    // visible change, which dominates the first paint on large regions.
    const QColor surface = inputSurfaceColor();
    if (surface.alpha() != 0) {
        painter.fillRect(m_selectionRect, surface);
    } else if (regionEditingEnabled()) {
        painter.save();
        painter.setClipRegion(regionInteractionRegion());
        painter.fillRect(rect(), QColor(0, 0, 0, 2));
        painter.restore();
    }
    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
    if (m_trimming && !m_audioOnly) {
        painter.fillRect(m_selectionRect, Qt::black);
        if (!m_previewFrame.isNull()) {
            const QSizeF fitted =
                QSizeF(m_previewFrame.size()).scaled(m_selectionRect.size(), Qt::KeepAspectRatio);
            const QRectF target(m_selectionRect.center() -
                                    QPointF(fitted.width() / 2, fitted.height() / 2),
                                fitted);
            painter.setRenderHint(QPainter::SmoothPixmapTransform);
            painter.drawImage(target, m_previewFrame);
        }
    }
    painter.setRenderHint(QPainter::Antialiasing, false);
    const auto border = snow_shot::presentation::recording::screenRecordingAreaBorderGeometry(
        m_frameRect, m_selectionRect, m_paddingWidth,
        m_followCaptureActive ? m_viewportScale : devicePixelRatioF());
    painter.fillRect(border.top, color);
    painter.fillRect(border.bottom, color);
    painter.fillRect(border.left, color);
    painter.fillRect(border.right, color);
    SNOW_SHOT_RECORDING_PERF_MILESTONE("area.first_paint_end");
}
