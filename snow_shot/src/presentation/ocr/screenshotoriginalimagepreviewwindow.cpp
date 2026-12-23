#include "snow_shot/presentation/screenshotoriginalimagepreviewwindow.h"
#include "snow_shot/platform/windowpresentation.h"

#include "previewrenderer.h"
#include "snow_shot/presentation/canvasstatusreadout.h"
#include "../pinned/screenshotpinnedresizegeometry.h"
#include "../pinned/pinnedwindowplatform.h"
#include "../pinned/screenshotpinnedgeometrymapping.h"

#ifdef Q_OS_MACOS
#include "../../platform/macos/windowcursorcoordinator.h"
#include "snow_shot/platform/screenshotnative.h"
#endif

#include <QApplication>
#include <QEvent>
#include <QHideEvent>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QResizeEvent>
#include <QScreen>
#include <QScopedValueRollback>
#include <QScopeGuard>
#include <QTimer>
#include <QWindow>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>

#if defined(Q_OS_WIN) || defined(_WIN32)
#include <QtGui/qscreen_platform.h>
#include <qt_windows.h>
#endif

namespace {
namespace storage = snow_shot::storage;
namespace resize_geometry = screenshot_pinned_resize_geometry;
constexpr int kPreviewGap = 4;
constexpr int kWheelScaleStep = 10;
constexpr bool kSizeToSourcePixels =
    storage::kPinnedGeometryUnits == storage::PinnedGeometryUnits::PhysicalPixels;

std::optional<QPointF> cursorPosition(const QSinglePointEvent& event) {
#if defined(Q_OS_WIN) || defined(_WIN32)
    if (ScreenshotOriginalImagePreviewWindow::usesPhysicalGeometry()) {
        POINT cursor{};
        if (GetCursorPos(&cursor))
            return QPointF(cursor.x, cursor.y);
        return std::nullopt;
    }
#endif
    return event.globalPosition();
}

struct PlacementContext final {
    QScreen* screen = nullptr;
    QRect workArea;
};

qreal distanceToRect(const QPointF& point, const QRect& rect) {
    const qreal dx =
        point.x() - std::clamp(point.x(), qreal(rect.left()), qreal(rect.x()) + rect.width());
    const qreal dy =
        point.y() - std::clamp(point.y(), qreal(rect.top()), qreal(rect.y()) + rect.height());
    return dx * dx + dy * dy;
}

PlacementContext placementContext(const QRect& result) {
#if defined(Q_OS_WIN) || defined(_WIN32)
    if (ScreenshotOriginalImagePreviewWindow::usesPhysicalGeometry()) {
        const RECT rectangle{result.x(), result.y(), result.x() + result.width(),
                             result.y() + result.height()};
        const HMONITOR monitor = MonitorFromRect(&rectangle, MONITOR_DEFAULTTONEAREST);
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        if (!monitor || GetMonitorInfoW(monitor, &info) == FALSE)
            return {};
        QScreen* selected = nullptr;
        for (QScreen* screen : QGuiApplication::screens()) {
            const auto* native = screen->nativeInterface<QNativeInterface::QWindowsScreen>();
            if (native && native->handle() == monitor) {
                selected = screen;
                break;
            }
        }
        return {selected,
                QRect(info.rcWork.left, info.rcWork.top, info.rcWork.right - info.rcWork.left,
                      info.rcWork.bottom - info.rcWork.top)};
    }
#endif
    QScreen* selected = nullptr;
    qint64 largestArea = -1;
    qreal shortestDistance = std::numeric_limits<qreal>::max();
    const QPointF center = QRectF(result).center();
    for (QScreen* screen : QGuiApplication::screens()) {
        const QRect intersection = result.intersected(screen->geometry());
        const qint64 area = qint64(intersection.width()) * intersection.height();
        const qreal distance = distanceToRect(center, screen->geometry());
        if (area > largestArea || (area == largestArea && distance < shortestDistance)) {
            selected = screen;
            largestArea = area;
            shortestDistance = distance;
        }
    }
    if (!selected)
        return {};
#ifdef Q_OS_MACOS
    return {selected,
            snow_shot::presentation::pinnedDisplayGeometry(*selected).usableBounds.toRect()};
#else
    return {selected, selected->availableGeometry()};
#endif
}

#if defined(Q_OS_WIN) || defined(_WIN32)
HWND nativeWindow(WId id) {
    return reinterpret_cast<HWND>(id); // NOLINT(performance-no-int-to-ptr)
}

#endif

QRect desktopBounds(const QScreen& screen) {
#ifdef Q_OS_WIN
    if (ScreenshotOriginalImagePreviewWindow::usesPhysicalGeometry()) {
        return QRect(GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN),
                     GetSystemMetrics(SM_CXVIRTUALSCREEN), GetSystemMetrics(SM_CYVIRTUALSCREEN));
    }
#endif
    return screen.virtualGeometry();
}
} // namespace

ScreenshotOriginalImagePreviewWindow::ScreenshotOriginalImagePreviewWindow(QWidget* parent)
    : QWidget(parent, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint |
                          Qt::WindowDoesNotAcceptFocus),
      m_surface(this, snow_shot::presentation::PinnedSurface::Role::Companion),
      m_frame(std::make_unique<snow_shot::presentation::PreviewFrame>()) {
    setObjectName(QStringLiteral("screenshotOriginalImagePreviewWindow"));
    setWindowFlag(Qt::NoDropShadowWindowHint);
    setAttribute(Qt::WA_ShowWithoutActivating);
    setAttribute(Qt::WA_TranslucentBackground);
    setAutoFillBackground(false);
    setFocusPolicy(Qt::NoFocus);
    setCursor(Qt::OpenHandCursor);
    m_scaleLabel = new CanvasStatusReadout(this);
    m_scaleLabel->setObjectName(QStringLiteral("originalImagePreviewScaleReadout"));
    if (usesPhysicalGeometry()) {
        connect(m_scaleLabel, &CanvasStatusReadout::presentationChanged, this, [this] {
            // Message, layout and visibility can all change during one geometry update.
            // Publish the final state once, even when the underlying raster is reused.
            m_readoutDirty = true;
            update();
        });
    }
    m_surface.platform()->environmentChanged = [this](bool) {
        if (!m_applyingGeometry)
            scheduleRefresh();
    };
}

ScreenshotOriginalImagePreviewWindow::~ScreenshotOriginalImagePreviewWindow() = default;

bool ScreenshotOriginalImagePreviewWindow::usesPhysicalGeometry() {
    return snow_shot::presentation::PinnedSurface::usesPhysicalDesktop();
}

QRect ScreenshotOriginalImagePreviewWindow::nativeClientRect(QWidget* widget) {
    if (!widget)
        return {};
#if defined(Q_OS_WIN) || defined(_WIN32)
    if (usesPhysicalGeometry()) {
        QWidget* topLevel = widget->window();
        const HWND hwnd = nativeWindow(topLevel->internalWinId());
        RECT client{};
        POINT origin{};
        if (!hwnd || GetClientRect(hwnd, &client) == FALSE ||
            ClientToScreen(hwnd, &origin) == FALSE)
            return {};
        const QRect native(origin.x, origin.y, client.right - client.left,
                           client.bottom - client.top);
        if (widget == topLevel)
            return native;
        if (topLevel->width() <= 0 || topLevel->height() <= 0)
            return {};
        const QPoint logicalOrigin = widget->mapTo(topLevel, QPoint());
        const auto x = [&](int value) {
            return qRound(qreal(value) * native.width() / topLevel->width());
        };
        const auto y = [&](int value) {
            return qRound(qreal(value) * native.height() / topLevel->height());
        };
        return QRect(native.x() + x(logicalOrigin.x()), native.y() + y(logicalOrigin.y()),
                     x(logicalOrigin.x() + widget->width()) - x(logicalOrigin.x()),
                     y(logicalOrigin.y() + widget->height()) - y(logicalOrigin.y()))
            .intersected(native);
    }
#endif
    return QRect(widget->mapToGlobal(QPoint()), widget->size());
}

ScreenshotOriginalImagePreviewWindow::PlacementInputs
ScreenshotOriginalImagePreviewWindow::placementInputs(const RecognitionCompanionAnchor& anchor,
                                                      const QRect& source) {
    const auto context = placementContext(anchor.resultRect);
    if (!context.screen)
        return {};
    const qreal dpr = context.screen->devicePixelRatio();
    const bool physical = usesPhysicalGeometry();
    // macOS pins and selections already supply their size in desktop points.
    // Windows sizes the client to the source pixels, even when the offscreen
    // platform needs a covering logical widget to represent that client.
    QSize baseline = anchor.resultRect.size();
    if (kSizeToSourcePixels && source.isValid())
        baseline = physical
                       ? source.size()
                       : ScreenshotPinnedGeometryMapping::coveringLogicalSize(source.size(), dpr);
    return {anchor.resultRect,
            context.workArea,
            context.screen,
            baseline,
            physical ? qRound(kPreviewGap * dpr) : kPreviewGap,
            anchor.preferLeft};
}

ScreenshotOriginalImagePreviewWindow::Output ScreenshotOriginalImagePreviewWindow::formulaOutput(
    const RecognitionCompanionAnchor& anchor) const {
    const auto inputs = placementInputs(anchor);
    if (!inputs.screen)
        return {devicePixelRatioF(), 1};
    if (isVisible() && (m_dragOffset || m_placement == inputs))
        return {devicePixelRatioF(), scaleFactor()};
    // The automatically placed preview can land on a different screen than the result.
    const auto automatic = inputs.automatic();
    const auto destination = placementContext(automatic.geometry);
    const auto* screen = destination.screen ? destination.screen : inputs.screen.data();
    return {screen->devicePixelRatio(), automatic.scale};
}

bool ScreenshotOriginalImagePreviewWindow::present(
    const ScreenshotOriginalImagePreviewState& state) {
    const auto notifyHidden = qScopeGuard([this] {
        if (!isVisible())
            emit hidden();
    });
    const QScopedValueRollback<bool> presenting(m_presenting, true);
    if (!state.isValid()) {
        clear();
        return false;
    }
    const auto inputs = placementInputs(state, state.sourcePixels());
    if (!inputs.screen || !inputs.workArea.isValid()) {
        clear();
        return false;
    }
    const bool placementChanged = m_placement != inputs;
    const bool automatic = placementChanged && !m_dragOffset;
    const auto placement =
        automatic ? inputs.automatic() : Placement{m_targetGeometry, scaleFactor()};
    if (!presentFrame(state, placement.geometry,
                      automatic ? placement.scale * 100 : m_scalePercent))
        return isVisible() && !raster().isNull();

    m_autoPlacementPending = placementChanged && m_dragOffset;
    if (automatic) {
        m_placement = inputs;
        hideScaleReadout();
        m_wheelSteps.reset();
    }
    if (m_state.transientOwner != state.transientOwner ||
        m_state.aboveSibling != state.aboveSibling || m_state.pinned != state.pinned ||
        m_state.staysOnTop != state.staysOnTop)
        m_siblingStackedAbove = false;
    m_state = state;
    setAccessibleDescription(state.formula() ? state.formula()->status : QString{});
    refreshStacking();
    if (!isVisible()) {
        show();
        // Qt can restore the flag-derived native level while mapping a hidden tool window.
        // Reconcile the pin's current stacking policy after that first mapping too.
        refreshStacking();
    }
    reconcileNativeGeometry();
    return isVisible();
}

void ScreenshotOriginalImagePreviewWindow::suspend() {
    // A controller-initiated hide is not an external dismissal.
    const QScopedValueRollback<bool> presenting(m_presenting, true);
    clear();
    if (!snow_shot::platform::tryReleaseHiddenWindowBuffers(
            *this, snow_shot::platform::WindowFrameSource::Native))
        destroy(true, true);
}

void ScreenshotOriginalImagePreviewWindow::clear() {
    m_autoPlacementPending = false;
    endDrag();
    hideScaleReadout();
    m_wheelSteps.reset();
    snow_shot::platform::hideWindowForSurfaceRelease(*this);
    m_state = {};
    m_placement = {};
    *m_frame = {};
    m_targetGeometry = {};
    m_scalePercent = 100;
    m_siblingStackedAbove = false;
    m_readoutDirty = false;
    if (windowHandle())
        windowHandle()->setTransientParent(nullptr);
}

void ScreenshotOriginalImagePreviewWindow::refreshStacking() {
    if (!windowHandle())
        return;
    QWindow* owner =
        m_state.transientOwner ? m_state.transientOwner->window()->windowHandle() : nullptr;
    if (windowHandle()->transientParent() != owner)
        windowHandle()->setTransientParent(owner);
#ifdef Q_OS_MACOS
    if (QGuiApplication::platformName() == QStringLiteral("cocoa")) {
        snow_shot::platform::macos::configureWindowCursorUpdates(this);
        snow_shot::platform::configureControlledWindowGeometry(this);
        if (m_state.pinned) {
            if (auto* platform = snow_shot::presentation::configurePinnedAuxiliary(this)) {
                static_cast<void>(platform->setInputTransparent(false));
                static_cast<void>(platform->setStaysOnTop(m_state.staysOnTop));
            }
            if (isVisible() && m_state.aboveSibling && m_state.aboveSibling != this &&
                m_state.aboveSibling->isWindow() && m_state.aboveSibling->isVisible() &&
                nativeClientRect(m_state.aboveSibling).intersects(m_targetGeometry)) {
                if (!m_siblingStackedAbove)
                    m_siblingStackedAbove =
                        snow_shot::platform::stackScreenshotWindowBelow(this, m_state.aboveSibling);
            } else {
                m_siblingStackedAbove = false;
            }
        } else {
            snow_shot::platform::configureScreenshotRecognitionWindow(this);
        }
        return;
    }
#endif
#if defined(Q_OS_WIN) || defined(_WIN32)
    if (usesPhysicalGeometry()) {
        const HWND hwnd = nativeWindow(internalWinId());
        const bool currentlyOnTop = (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
        if (currentlyOnTop != m_state.staysOnTop)
            static_cast<void>(SetWindowPos(hwnd, m_state.staysOnTop ? HWND_TOPMOST : HWND_NOTOPMOST,
                                           0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE));
        if (isVisible() && m_state.aboveSibling && m_state.aboveSibling != this &&
            m_state.aboveSibling->isWindow() && m_state.aboveSibling->isVisible() &&
            m_state.aboveSibling->internalWinId() &&
            nativeClientRect(m_state.aboveSibling).intersects(m_targetGeometry)) {
            const HWND sibling = nativeWindow(m_state.aboveSibling->internalWinId());
            const bool siblingOnTop =
                (GetWindowLongPtrW(sibling, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
            bool alreadyAbove = false;
            for (HWND before = GetWindow(hwnd, GW_HWNDPREV); before;
                 before = GetWindow(before, GW_HWNDPREV)) {
                if (before == sibling) {
                    alreadyAbove = true;
                    break;
                }
            }
            if (siblingOnTop == m_state.staysOnTop && !alreadyAbove)
                static_cast<void>(
                    SetWindowPos(hwnd, sibling, 0, 0, 0, 0,
                                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER));
        }
        return;
    }
#endif
    if (windowFlags().testFlag(Qt::WindowStaysOnTopHint) != m_state.staysOnTop)
        setWindowFlag(Qt::WindowStaysOnTopHint, m_state.staysOnTop);
}

const QImage& ScreenshotOriginalImagePreviewWindow::raster() const {
    return m_frame->image();
}

bool ScreenshotOriginalImagePreviewWindow::presentFrame(
    const ScreenshotOriginalImagePreviewState& state, const QRect& target, qreal percent) {
    using namespace snow_shot::presentation;
    const auto destination = placementContext(target);
    if (!destination.screen || !target.isValid())
        return false;

    const bool physical = usesPhysicalGeometry();
    const qreal dpr = destination.screen->devicePixelRatio();
    QRect client = target;
    if (!state.formula() && !previewFitsRaster(target.size(), physical ? 1.0 : dpr))
        client = target.intersected(desktopBounds(*destination.screen));

    // Stage the pixels first. Allocation failures do not move the window,
    // reset a wheel gesture or disturb a visible readout's dismissal deadline.
    auto candidate = *m_frame;
    const auto prepare = [&](qreal density) {
        const auto plan =
            previewRenderPlan(state, target, client, percent / 100, density, physical, font());
        return plan && candidate.prepare(*plan, state.image, density);
    };
    if (!prepare(dpr))
        return false;

    const QScopedValueRollback<bool> applying(m_applyingGeometry, true);
    const QRect previous = m_surface.committedGeometry();
    // A spanning window can be assigned to a different backing display.
    if (!applyGeometry(client, destination.screen) ||
        (!qFuzzyCompare(dpr, devicePixelRatioF()) && !prepare(devicePixelRatioF()))) {
        const auto old = placementContext(previous);
        if (raster().isNull() || !old.screen || !applyGeometry(previous, old.screen))
            hide();
        return false;
    }

    const bool changed = raster().constBits() != candidate.image().constBits();
    const bool retagged =
        !qFuzzyCompare(raster().devicePixelRatio(), candidate.image().devicePixelRatio());
    const bool relayout = previous.size() != client.size() || m_scalePercent != percent || retagged;
    m_targetGeometry = target;
    m_scalePercent = percent;
    if (changed || retagged) {
        *m_frame = std::move(candidate);
        if (changed)
            ++m_rasterGeneration;
        m_readoutDirty = m_readoutDirty || !m_scaleLabel->isHidden();
        update();
    }
    if (relayout)
        updateScaleReadout();
    return true;
}

bool ScreenshotOriginalImagePreviewWindow::applyGeometry(const QRect& target, QScreen* screen) {
    if (internalWinId() == 0) {
        setScreen(screen);
        // winId() marks this tool WA_NativeWindow and can promote its owner's alien
        // recognition/canvas siblings. Create only the preview's own native surface.
        create();
    }
    if (usesPhysicalGeometry())
        windowHandle()->installEventFilter(this);
    // Commit the target first. Otherwise the controller still constrains a Qt
    // resize to the previous client, and Qt measures it on the wrong display.
    if (!m_surface.place(target, screen))
        return false;
    if (usesPhysicalGeometry()) {
        const auto covering = ScreenshotPinnedGeometryMapping::coveringLogicalSize(
            target.size(), devicePixelRatioF());
        if (covering.isValid() && size() != covering)
            resize(covering);
    }
    return true;
}

void ScreenshotOriginalImagePreviewWindow::hideEvent(QHideEvent* event) {
    m_wheelSteps.reset();
    hideScaleReadout();
    endDrag();
    QWidget::hideEvent(event);
    if (!m_presenting)
        emit hidden();
}

bool ScreenshotOriginalImagePreviewWindow::beginDrag(const QPointF& cursor) {
    if (!isVisible() || !m_targetGeometry.isValid())
        return false;
    // Anchor the full zoomed image, even when the native client is clipped to the desktop.
    m_dragOffset = cursor.toPoint() - m_targetGeometry.topLeft();
    // Keep receiving movement if the release was lost and no button is held anymore.
    setMouseTracking(true);
    setCursor(Qt::ClosedHandCursor);
    return true;
}

void ScreenshotOriginalImagePreviewWindow::moveDrag(const QPointF& cursor) {
    if (!m_dragOffset)
        return;
    const QRect moved(cursor.toPoint() - *m_dragOffset, m_targetGeometry.size());
    if (moved == m_targetGeometry)
        return;
    const auto generation = m_rasterGeneration;
    const auto dpr = raster().devicePixelRatio();
    if (!presentFrame(m_state, moved, m_scalePercent)) {
        endDrag();
        return;
    }
    if (generation != m_rasterGeneration || !qFuzzyCompare(dpr, raster().devicePixelRatio()))
        emit outputChanged();
    m_siblingStackedAbove = false;
    refreshStacking();
    reconcileNativeGeometry();
}

void ScreenshotOriginalImagePreviewWindow::endDrag() {
    m_dragOffset.reset();
    setMouseTracking(false);
    setCursor(Qt::OpenHandCursor);
    if (m_autoPlacementPending)
        scheduleRefresh();
}

bool ScreenshotOriginalImagePreviewWindow::applyWheelScaleSteps(int steps, const QPointF& cursor) {
    if (!isVisible() || m_dragOffset || steps == 0 || !m_targetGeometry.isValid())
        return false;
    const int displayedPercent = qRound(m_scalePercent);
    const qreal percent = snow_shot::presentation::PinnedSurface::wheelScalePercent(
        m_scalePercent, steps, kWheelScaleStep);
    if (qRound(percent) == displayedPercent)
        return false;
    const QRect target = resize_geometry::anchoredScaleRect(
        m_targetGeometry, resize_geometry::scaledSize(m_placement.baseline, percent / 100),
        resize_geometry::scaleAnchorFromSetting(m_state.mouseWheelZoomMode), cursor);
    if (!presentFrame(m_state, target, percent))
        return false;
    m_siblingStackedAbove = false;
    refreshStacking();
    m_scaleLabel->showTransient();
    reconcileNativeGeometry();
    emit outputChanged();
    return true;
}

void ScreenshotOriginalImagePreviewWindow::wheelEvent(QWheelEvent* event) {
    if (m_dragOffset) {
        m_wheelSteps.reset();
        event->accept();
        return;
    }
    if (event->pixelDelta().y() == 0 && event->angleDelta().y() == 0 &&
        event->phase() == Qt::NoScrollPhase) {
        QWidget::wheelEvent(event);
        return;
    }
    const int steps = m_wheelSteps.consume(*event);
    if (const auto cursor = cursorPosition(*event); cursor && steps != 0)
        static_cast<void>(applyWheelScaleSteps(steps, *cursor));
    event->accept();
}

void ScreenshotOriginalImagePreviewWindow::hideScaleReadout() {
    m_scaleLabel->dismiss();
}

void ScreenshotOriginalImagePreviewWindow::updateScaleReadout() {
    m_scaleLabel->setMessage(CanvasStatusReadout::Message::Scale, qRound(m_scalePercent));
    m_scaleLabel->layoutIn(scaleReadoutAnchor());
}

QRectF ScreenshotOriginalImagePreviewWindow::scaleReadoutAnchor() const {
    if (usesPhysicalGeometry() && m_targetGeometry.isValid())
        return QRectF(QPointF(),
                      QSizeF(m_surface.committedGeometry().size()) / devicePixelRatioF());
    return QRectF(rect());
}

void ScreenshotOriginalImagePreviewWindow::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) {
        if (const auto cursor = cursorPosition(*event); cursor && beginDrag(*cursor)) {
            event->accept();
            return;
        }
    }
    QWidget::mousePressEvent(event);
}

void ScreenshotOriginalImagePreviewWindow::mouseMoveEvent(QMouseEvent* event) {
    if (m_dragOffset) {
        const auto cursor = cursorPosition(*event);
        if (event->buttons().testFlag(Qt::LeftButton) && cursor)
            moveDrag(*cursor);
        else
            endDrag();
        event->accept();
        return;
    }
    QWidget::mouseMoveEvent(event);
}

void ScreenshotOriginalImagePreviewWindow::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton && m_dragOffset) {
        if (const auto cursor = cursorPosition(*event))
            moveDrag(*cursor);
        endDrag();
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void ScreenshotOriginalImagePreviewWindow::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event);
    QPainter painter(this);
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    const auto extent = raster().deviceIndependentSize();
    if (extent.width() < width() || extent.height() < height())
        painter.fillRect(rect(), Qt::transparent);
    if (!raster().isNull())
        painter.drawImage(QPointF(), raster());
}

void ScreenshotOriginalImagePreviewWindow::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    if (m_applyingGeometry)
        return;
#if defined(Q_OS_WIN) || defined(_WIN32)
    if (usesPhysicalGeometry() && m_targetGeometry.isValid() &&
        (m_state.formula() || !m_state.image.isNull()) && !m_adjustingPaintSurface) {
        // QWidgetWindow rounds native extents onto its logical grid before forwarding this
        // event. Keep the paint surface large enough for every physical row and column; the
        // native client retains its independently committed content extent.
        const QSize coveringSize = ScreenshotPinnedGeometryMapping::coveringLogicalSize(
            m_surface.committedGeometry().size(), devicePixelRatioF());
        if (size() != coveringSize) {
            const QScopedValueRollback<bool> adjusting(m_adjustingPaintSurface, true);
            resize(coveringSize);
        }
    }
#endif
    updateScaleReadout();
}

bool ScreenshotOriginalImagePreviewWindow::event(QEvent* event) {
    if (event && event->type() == QEvent::DeferredDelete)
        return QWidget::event(event);
    if (event && event->type() == QEvent::UngrabMouse)
        endDrag();
    if (event && event->type() == QEvent::WindowDeactivate)
        m_wheelSteps.reset();
    const bool handled = QWidget::event(event);
    if (event && event->type() == QEvent::UpdateRequest)
        reconcileNativeGeometry();
    if (event && (event->type() == QEvent::Hide || event->type() == QEvent::WinIdChange))
        m_siblingStackedAbove = false;
    if (event &&
        (event->type() == QEvent::DevicePixelRatioChange ||
         event->type() == QEvent::ScreenChangeInternal || event->type() == QEvent::WinIdChange ||
         (event->type() == QEvent::FontChange && m_state.formula() &&
          !m_state.formula()->status.isEmpty())) &&
        !m_applyingGeometry)
        scheduleRefresh();
    return handled;
}

bool ScreenshotOriginalImagePreviewWindow::eventFilter(QObject* watched, QEvent* event) {
    if (usesPhysicalGeometry() && watched == windowHandle() && event &&
        (event->type() == QEvent::Expose || event->type() == QEvent::Resize) &&
        !m_forwardingWindowEvent) {
        // QWidgetWindow's expose and resize handlers can flush the backing store directly,
        // bypassing the QWidget update request. Complete that dispatch once, then restore the
        // native rectangle before the event returns, just as for a regular repaint below.
        const QPointer<ScreenshotOriginalImagePreviewWindow> alive(this);
        m_forwardingWindowEvent = true;
        QCoreApplication::sendEvent(watched, event);
        if (alive) {
            m_forwardingWindowEvent = false;
            reconcileNativeGeometry();
        }
        return true;
    }
    return QWidget::eventFilter(watched, event);
}

void ScreenshotOriginalImagePreviewWindow::reconcileNativeGeometry() {
    if (!usesPhysicalGeometry() || !isVisible() || m_applyingGeometry || m_surface.isApplying() ||
        !m_targetGeometry.isValid())
        return;
    const QScopedValueRollback<bool> applying(m_applyingGeometry, true);
    if (std::exchange(m_readoutDirty, false)) {
        if (m_scaleLabel->isHidden())
            m_frame->setOverlay({}, {});
        else
            m_frame->setOverlay(m_scaleLabel->geometry(),
                                [this](QPainter& painter) { m_scaleLabel->paintOverlay(painter); });
    }
    const auto client = m_surface.committedGeometry();
    if (!m_frame->publish(*this, client, m_surface.observedGeometry() != client))
        hide();
}

void ScreenshotOriginalImagePreviewWindow::scheduleRefresh() {
    if (m_refreshPending || !isVisible() || (!m_state.formula() && m_state.image.isNull()))
        return;
    m_refreshPending = true;
    QTimer::singleShot(0, this, [this] {
        m_refreshPending = false;
        // A drag or a parent hide may suppress the preview before this queued update runs.
        if (!isVisible() || (!m_state.formula() && m_state.image.isNull()))
            return;
        const auto state = m_state;
        if (present(state))
            emit outputChanged();
    });
}

bool ScreenshotOriginalImagePreviewWindow::nativeEvent(const QByteArray& eventType, void* message,
                                                       qintptr* result) {
#if defined(Q_OS_WIN) || defined(_WIN32)
    if (usesPhysicalGeometry() && message && (m_targetGeometry.isValid() || m_applyingGeometry) &&
        (eventType == QByteArrayLiteral("windows_generic_MSG") ||
         eventType == QByteArrayLiteral("windows_dispatcher_MSG"))) {
        const auto* native = static_cast<MSG*>(message);
        if (native->hwnd == nativeWindow(internalWinId())) {
            if (native->message == WM_WINDOWPOSCHANGING &&
                m_surface.constrainWindowPosition(reinterpret_cast<WINDOWPOS*>(native->lParam))) {
                if (result)
                    *result = 0;
                return true;
            }
            if (native->message == WM_WINDOWPOSCHANGED) {
                // Retain the chosen position and exact viewport extent as native updates settle.
                reconcileNativeGeometry();
            }
        }
    }
#endif
    return QWidget::nativeEvent(eventType, message, result);
}
