#include "snow_shot/presentation/screenshotfloatingtoolpalettewindow.h"

#include "screenshotfloatingtoolpalettenative.h"
#include "snow_shot/platform/windowpresentation.h"
#include "snow_shot/presentation/screenshotgeometry.h"
#include "snow_shot/presentation/screenshottoolpalettehost.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/settingsadapters.h"

#include "screenshottoolbarperfinstrumentation.h"
#include "../recording/screenrecordingperfinstrumentation.h"

#include "widgets/control_scale.h"
#include "widgets/dpi_stable_window_controller.h"
#include "widgets/button.h"
#include "widgets/detail/top_level_popup_window.h"
#include "widgets/popup_interaction_host.h"
#if defined(Q_OS_MACOS)
#include "widgets/detail/window_surface_mac_p.h"
#include "snow_shot/platform/screenshotnative.h"
#endif
#include "widgets/select.h"
#include "widgets/slider.h"
#include "icon_renderer.h"

#include <QAbstractSpinBox>
#include <QEvent>
#include <QGuiApplication>
#include <QHideEvent>
#include <QJsonValue>
#include <QLineEdit>
#include <QListView>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPointF>
#include <QRegion>
#include <QScreen>
#include <QScopedValueRollback>
#include <QShowEvent>
#include <QTimer>
#include <QWheelEvent>
#include <QWindow>
#include <QtGlobal>

#include <algorithm>
#include <cmath>

#if defined(Q_OS_WIN) || defined(_WIN32)
#include <qt_windows.h>
#include <windowsx.h>
#endif

namespace {
namespace native = screenshot_floating_palette_native;

constexpr QSize kToolbarWindowPresetSize(1242, 142);

bool startsKeyboardInteraction(QWidget* editor, const QEvent& event) {
    const bool mousePress =
        event.type() == QEvent::MouseButtonPress || event.type() == QEvent::MouseButtonDblClick;
    if ((!mousePress && event.type() != QEvent::FocusIn) || !editor->isEnabled()) {
        return false;
    }
    if (const auto* lineEdit = qobject_cast<QLineEdit*>(editor)) {
        return !lineEdit->isReadOnly();
    }
    if (const auto* slider = qobject_cast<adqt::widgets::AdMultiSlider*>(editor)) {
        return slider->keyboardEnabled() &&
               (!mousePress || static_cast<const QMouseEvent&>(event).button() == Qt::LeftButton);
    }
    return false;
}

void activateKeyboardWindow(QWindow* window) {
    if (window != nullptr && !native::activateWindow(window->winId())) {
        window->requestActivate();
    }
}
} // namespace

ScreenshotFloatingToolPaletteWindow::ScreenshotFloatingToolPaletteWindow(
    const ScreenshotToolPalette::Options& options, QWidget* parent,
    [[maybe_unused]] bool attachToMacOwner)
    : QWidget(parent, native::windowFlags()) {
#ifdef Q_OS_MACOS
    snow_shot::platform::configureControlledWindowGeometry(this);
    // Qt's transient parent alone cannot keep equal-level Cocoa tools above
    // their owner. Track native child ownership across show/hide and recreation.
    if (attachToMacOwner)
        adqt::widgets::detail::syncMacTopLevelPopupOwnership(this);
#endif
    SNOW_SHOT_TOOLBAR_PERF_SCOPE("window.base_ctor");
    applyWindowAttributes();

    // The native window is deliberately larger than the currently visible rows.
    // Right-align the palette in its host; macOS may offset the host inside the
    // fixed frame to keep the transparent reserve on the content's display.
    {
        SNOW_SHOT_TOOLBAR_PERF_SCOPE("window.base_ctor.host_and_palette");
        m_paletteHost = new ScreenshotToolPaletteHost(options, this);
    }

    refreshGeometryForVisibleContent(false);
#if !defined(Q_OS_MACOS)
    m_dpiController = new adqt::widgets::AdDpiStableWindowController(this, this);
    m_dpiController->resetBaseline();
    connect(m_dpiController, &adqt::widgets::AdDpiStableWindowController::scaleCommitReady, this,
            [this](const adqt::widgets::AdDpiStableWindowTransition& transition) {
                const QScopedValueRollback<bool> processing(m_processingNativeDpiChange, true);
                m_committedWindowDevicePixelRatio = transition.context.currentDpr;
                ensureReferenceDevicePixelRatio();
                refreshGeometryForVisibleContent(true);
                // A reused toolbar can intentionally have a new reference extent.
                // Native sizing is released, but painting remains suspended here.
                if (!physicalDragActive() && size() != fixedWindowSizeHint()) {
                    resize(fixedWindowSizeHint());
                }
                if (!physicalDragActive()) {
                    const QPointF physicalOffset =
                        QPointF(contentOffset() + mainToolbarContentRect().topLeft()) *
                        transition.context.currentDpr;
                    m_dpiController->restorePhysicalContentAnchor(transition.physicalContentAnchor,
                                                                  physicalOffset);
                }
                m_lastRequestedContentPosition = contentPosition();
                m_lastRequestedContentPositionValid = true;
                updateMainToolbarPositionSnapshot();
                updateWindowMask();
            });
    connect(m_dpiController, &adqt::widgets::AdDpiStableWindowController::scaleCommitCompleted,
            this, [this]() { emit dpiScaleCommitCompleted(); });
    syncPalettePhysicalScale();
#else
    // Cocoa window geometry is already in logical points. DPR only controls
    // rendering resolution; it must never compensate the toolbar's layout.
    syncPalettePhysicalScale();
#endif
    registerMaterializedScope(m_paletteHost);
    connect(m_paletteHost->palette(), &ScreenshotToolPalette::materializedScope, this,
            &ScreenshotFloatingToolPaletteWindow::registerMaterializedScope);

    connect(m_paletteHost, &ScreenshotToolPaletteHost::dragStarted, this,
            [this](const QPoint& pos) { beginPaletteDrag(pos); });
    connect(m_paletteHost, &ScreenshotToolPaletteHost::dragMoved, this,
            [this](const QPoint& pos) { updatePaletteDrag(pos); });
    connect(m_paletteHost, &ScreenshotToolPaletteHost::dragFinished, this,
            [this](const QPoint&) { finishPaletteDrag(true); });
    connect(m_paletteHost, &ScreenshotToolPaletteHost::dragCancelled, this,
            [this]() { finishPaletteDrag(true); });
    connect(m_paletteHost, &ScreenshotToolPaletteHost::visibleContentChanged, this,
            &ScreenshotFloatingToolPaletteWindow::handlePaletteContentChange);

    const auto applyToolbarSize = [this](const QString& size) {
        setPaletteScaleMultiplier(size == QStringLiteral("small") ? 0.8 : 1.0);
    };
    applyToolbarSize(snow_shot::storage::ScreenshotUiSettings().toolbarSize());
    auto& configuration = snow_shot::storage::ApplicationStorage::instance().configuration();
    connect(&configuration, &snow_shot::storage::ConfigurationStore::valueChanged, this,
            [applyToolbarSize](const QString& key, const QJsonValue&) {
                if (key == QStringLiteral("screenshot_ui/toolbar_size")) {
                    applyToolbarSize(snow_shot::storage::ScreenshotUiSettings().toolbarSize());
                }
            });
}

ScreenshotFloatingToolPaletteWindow::~ScreenshotFloatingToolPaletteWindow() {
    // QWidget destroys its children after this class's members are gone.
    // Stop their scope-removal callbacks before destroying the registry.
    for (QWidget* editorScope : m_keyboardEditorScopes.keys()) {
        disconnect(editorScope, nullptr, this, nullptr);
    }
}

void ScreenshotFloatingToolPaletteWindow::setPaletteScaleMultiplier(qreal multiplier) {
    if (!std::isfinite(multiplier) || multiplier <= 0.0) {
        multiplier = 1.0;
    }
    multiplier = std::clamp<qreal>(multiplier, 0.25, 4.0);
    if (qFuzzyCompare(m_paletteScaleMultiplier + 1.0, multiplier + 1.0)) {
        return;
    }
    m_paletteScaleMultiplier = multiplier;
    resetPhysicalSizeInvariant();
    refreshGeometryForVisibleContent(m_lastRequestedContentPositionValid || isVisible(), true);
}

qreal ScreenshotFloatingToolPaletteWindow::paletteScaleMultiplier() const {
    return m_paletteScaleMultiplier;
}

ScreenshotToolPalette* ScreenshotFloatingToolPaletteWindow::palette() const {
    return m_paletteHost != nullptr ? m_paletteHost->palette() : nullptr;
}

ScreenshotToolPaletteHost* ScreenshotFloatingToolPaletteWindow::paletteHost() const {
    return m_paletteHost;
}

void ScreenshotFloatingToolPaletteWindow::setOwnerWindow(QWidget* owner) {
    if (parentWidget() == owner && (windowFlags() & Qt::WindowType_Mask) == Qt::Tool) {
        setTransientOwnerWindow(owner);
        return;
    }

    cancelDrag();
    const bool wasVisible = isVisible();
    const QRect previousGeometry = geometry();
    if (wasVisible) {
        hide();
    }

    // Reparenting can replace the native surface before setTransientOwnerWindow runs.
    m_transientOwnerWindow = owner;
    setParent(owner, native::windowFlags());
    applyWindowAttributes();
    if (previousGeometry.isValid() && !previousGeometry.isEmpty()) {
        setGeometry(previousGeometry);
    }
    setTransientOwnerWindow(owner);
    if (m_placementScreen != nullptr) {
        applyPlacementScreen();
    }
    refreshGeometryForVisibleContent(true, true);

    if (wasVisible && (owner == nullptr || owner->isVisible())) {
        show();
        repaint();
        raise();
    }
}

void ScreenshotFloatingToolPaletteWindow::setTransientOwnerWindow(QWidget* owner) {
    m_transientOwnerWindow = owner;
    if (ScreenshotToolPalette* toolPalette = palette()) {
        toolPalette->setWatermarkTemplateModalOwnerWindow(owner);
    }

    if (owner != nullptr) {
        static_cast<void>(owner->winId());
    }
    static_cast<void>(winId());
    applyTransientOwnerWindow(this, owner);
}

void ScreenshotFloatingToolPaletteWindow::setAlwaysOnTop(bool enabled) {
    // Keep the default for the next native surface without hiding the current one.
    auto flags = windowFlags();
    flags.setFlag(Qt::WindowStaysOnTopHint, enabled);
    overrideWindowFlags(flags);
    syncWindowHints();
}

void ScreenshotFloatingToolPaletteWindow::applyTransientOwnerWindow(QWidget* window,
                                                                    QWidget* owner) {
    // WinIdChange also accompanies teardown. Observe existing surfaces only;
    // restoring ownership must never recreate a retiring toolbar or its owner.
    if (window == nullptr)
        return;
    const WId paletteWindowId = window->internalWinId();
    if (paletteWindowId == 0 || window->windowHandle() == nullptr ||
        (owner != nullptr && (owner->internalWinId() == 0 || owner->windowHandle() == nullptr))) {
        return;
    }
    if (owner != nullptr) {
        adqt::widgets::detail::setTopLevelToolTransientParent(window, owner);
    } else if (QWindow* handle = window->windowHandle(); handle && handle->transientParent()) {
        handle->setTransientParent(nullptr);
    }
    native::setNativePaletteOwner(paletteWindowId, owner);
}

void ScreenshotFloatingToolPaletteWindow::setPlacementContext(QScreen* screen,
                                                              const QRect& logicalBounds,
                                                              const QRect& physicalBounds,
                                                              bool preservePhysicalSize) {
    const bool placementScreenChangedByCaller = m_placementScreen != screen;
    const bool changed = placementScreenChangedByCaller ||
                         m_movementLogicalBounds != logicalBounds ||
                         m_movementPhysicalBounds != physicalBounds;
    if (placementScreenChangedByCaller && !preservePhysicalSize) {
        resetPhysicalSizeInvariant();
    }
    m_placementScreen = screen;
    m_movementLogicalBounds = logicalBounds;
    m_movementPhysicalBounds = physicalBounds;
    const bool placementScreenChanged = applyPlacementScreen();
    if (!changed && !placementScreenChanged) {
        return;
    }

    refreshGeometryForVisibleContent(m_lastRequestedContentPositionValid || isVisible(), true);
}

void ScreenshotFloatingToolPaletteWindow::setStyleToolbarAboveMain(bool above) {
    if (m_paletteHost == nullptr) {
        return;
    }

    m_styleToolbarAboveMain = above;
    const QPointer<ScreenshotFloatingToolPaletteWindow> guard(this);
    m_paletteHost->setFrameSize(fixedWindowSizeHint(), above);
    if (guard == nullptr) {
        return;
    }
    m_paletteHost->setStyleToolbarAboveMain(above);
    if (guard == nullptr) {
        return;
    }
    refreshGeometryForVisibleContent(m_lastRequestedContentPositionValid || isVisible());
    if (m_draggingPalette) {
        m_dragContentPosition = QPointF(contentPosition());
    }
}

void ScreenshotFloatingToolPaletteWindow::prepareForDisplay() {
    if (m_paletteHost != nullptr) {
        m_paletteHost->prepareForDisplay();
    }
    const qreal currentDpr = currentWindowDevicePixelRatio();
    const QSize windowSize = fixedWindowSizeHint();
    const bool windowSizeChanged = windowSize != size();
    const bool cachedWindowSizeChanged = m_lastAppliedWindowSize != windowSize;
    const bool cachedContentOffsetChanged = m_lastAppliedContentOffset != contentOffset();
    const bool cachedMainRectChanged =
        m_lastAppliedMainToolbarContentRect != mainToolbarContentRect();
    const bool hostSizeChanged = m_paletteHost != nullptr && m_paletteHost->size() != windowSize;
    if (m_lastAppliedWindowDevicePixelRatio <= 0.0 ||
        !qFuzzyCompare(m_lastAppliedWindowDevicePixelRatio + 1.0, currentDpr + 1.0) ||
        windowSizeChanged || cachedWindowSizeChanged || cachedContentOffsetChanged ||
        cachedMainRectChanged || hostSizeChanged) {
        refreshGeometryForVisibleContent(m_lastRequestedContentPositionValid || isVisible());
    }
}

void ScreenshotFloatingToolPaletteWindow::hideForSurfaceRelease() {
    m_windowPresentation.hideForRelease();
}

void ScreenshotFloatingToolPaletteWindow::prepareForSurfaceRelease() {
    endKeyboardFocusInteraction();
    cancelDrag();
    hideForSurfaceRelease();
    resetPhysicalSizeInvariant();
}

void ScreenshotFloatingToolPaletteWindow::releasePresentationBuffers() {
    prepareForSurfaceRelease();
    if (!m_windowPresentation.tryReleaseBuffers())
        destroy(true, true);
}

void ScreenshotFloatingToolPaletteWindow::releaseNativeSurface() {
    prepareForSurfaceRelease();
    if (internalWinId() || testAttribute(Qt::WA_WState_Created))
        destroy(true, true);
}

void ScreenshotFloatingToolPaletteWindow::restoreNativeSurface() {
    if (internalWinId() != 0 && testAttribute(Qt::WA_WState_Created)) {
        return;
    }

    applyWindowAttributes();
    resetPhysicalSizeInvariant();
    static_cast<void>(winId());
    if (m_transientOwnerWindow != nullptr) {
        setTransientOwnerWindow(m_transientOwnerWindow.data());
    } else {
        applyTransientOwnerWindow(this, parentWidget());
    }
    applyPlacementScreen();
    updateWindowMask();
    hide();
}

void ScreenshotFloatingToolPaletteWindow::resetPhysicalSizeInvariant() {
    if (m_dpiController != nullptr) {
        m_dpiController->resetBaseline();
    }
    m_referenceDevicePixelRatio = 0.0;
    m_committedWindowDevicePixelRatio = 0.0;
    m_lastAppliedWindowDevicePixelRatio = 0.0;
}

void ScreenshotFloatingToolPaletteWindow::moveContentTo(const QPoint& position) {
    SNOW_SHOT_TOOLBAR_PERF_SCOPE("window.move_content");
    const qreal currentDpr = currentWindowDevicePixelRatio();
    if (m_lastAppliedWindowDevicePixelRatio <= 0.0 ||
        !qFuzzyCompare(m_lastAppliedWindowDevicePixelRatio + 1.0, currentDpr + 1.0)) {
        syncPalettePhysicalScale();
        updatePaletteGeometryForVisibleContent();
    }
    const QPoint targetPosition = position;
    const QSize targetSize = fixedWindowSizeHint();
    if (!targetSize.isValid() || targetSize.isEmpty()) {
        return;
    }
    const bool windowSizeChanged = targetSize != size();
    m_lastRequestedContentPosition = targetPosition;
    m_lastRequestedContentPositionValid = true;
    applyContentGeometry(targetPosition, targetSize);
    if (contentPosition() != targetPosition) {
        applyContentGeometry(targetPosition, targetSize);
    }
    m_lastRequestedContentPosition = contentPosition();
    m_lastRequestedContentPositionValid = true;
    if (windowSizeChanged) {
        SNOW_SHOT_TOOLBAR_PERF_COUNTER("window.resize_reanchor");
        refreshPaletteWindow();
#if defined(SNOW_SHOT_TEST_HOOKS)
        ++m_windowResizeOrReanchorCount;
#endif
    }
    if (m_draggingPalette) {
        m_dragContentPosition = QPointF(targetPosition);
    }
    updateMainToolbarPositionSnapshot();
    updateWindowMask();
    if (!m_processingNativeDpiChange && windowSizeChanged) {
        refreshStablePhysicalWindowSize();
    }
}

QPoint ScreenshotFloatingToolPaletteWindow::contentPosition() const {
    return pos() + contentOffset();
}

void ScreenshotFloatingToolPaletteWindow::applyContentGeometry(const QPoint& position,
                                                               const QSize& windowSize) {
    QPoint windowPosition = position - contentOffset();
#if defined(Q_OS_MACOS)
    if (m_paletteHost != nullptr) {
        const QPoint paletteOffset = m_paletteHost->contentOffset();
        windowPosition = position - paletteOffset;
        if (m_movementLogicalBounds.contains(occupiedContentRect().translated(position)) &&
            windowSize.width() <= m_movementLogicalBounds.width() &&
            windowSize.height() <= m_movementLogicalBounds.height()) {
            // AppKit can relocate a masked window after a move if its transparent
            // reserve crosses a display seam. Keep the whole native frame on the
            // content's display and shift the host inside it, preserving the
            // requested global content position and the fixed toolbar metrics.
            windowPosition = ScreenshotGeometryMapper::clampContentPositionToRect(
                windowPosition, QRect(QPoint(), windowSize), m_movementLogicalBounds);
        }
        m_paletteHost->move(position - windowPosition - paletteOffset);
    }
#endif
    const QRect targetGeometry(windowPosition, windowSize);
    if (geometry() != targetGeometry) {
        setGeometry(targetGeometry);
    }
}

QRect ScreenshotFloatingToolPaletteWindow::occupiedContentRect() const {
    return m_paletteHost != nullptr ? m_paletteHost->occupiedContentRect()
                                    : QRect(QPoint(0, 0), contentSizeHint());
}

QRect ScreenshotFloatingToolPaletteWindow::visualContentRect() const {
    return m_paletteHost != nullptr ? m_paletteHost->visualContentRect()
                                    : QRect(QPoint(0, 0), contentSizeHint());
}

QRect ScreenshotFloatingToolPaletteWindow::fullContentRect() const {
    return m_paletteHost != nullptr ? m_paletteHost->fullContentRect()
                                    : QRect(QPoint(0, 0), contentSizeHint());
}

QRect ScreenshotFloatingToolPaletteWindow::bottomPlacementContentRect() const {
    return m_paletteHost != nullptr ? m_paletteHost->bottomPlacementContentRect()
                                    : QRect(QPoint(0, 0), contentSizeHint());
}

QRect ScreenshotFloatingToolPaletteWindow::topPlacementContentRect() const {
    return m_paletteHost != nullptr ? m_paletteHost->topPlacementContentRect()
                                    : QRect(QPoint(0, 0), contentSizeHint());
}

QRect ScreenshotFloatingToolPaletteWindow::topRightMainToolbarContentRect() const {
    return m_paletteHost != nullptr ? m_paletteHost->topRightMainToolbarContentRect()
                                    : QRect(QPoint(0, 0), contentSizeHint());
}

ScreenshotToolbarPlacementSnapshot ScreenshotFloatingToolPaletteWindow::placementSnapshot() const {
    ScreenshotToolbarPlacementSnapshot snapshot = m_paletteHost != nullptr
                                                      ? m_paletteHost->placementSnapshot()
                                                      : ScreenshotToolbarPlacementSnapshot{};
    snapshot.contentOffset = contentOffset();
    return snapshot;
}

QSize ScreenshotFloatingToolPaletteWindow::contentSizeHint() const {
    if (m_paletteHost != nullptr) {
        return m_paletteHost->contentSizeHint();
    }

    return sizeHint();
}

QSize ScreenshotFloatingToolPaletteWindow::windowSizeHint() const {
    return fixedWindowSizeHint();
}

bool ScreenshotFloatingToolPaletteWindow::containsInteractiveGlobalPoint(
    const QPoint& globalPosition) const {
    return isPointInInteractiveContent(mapFromGlobal(globalPosition)) ||
           adqt::widgets::detail::popupInteractionContainsGlobalPos(this, globalPosition);
}

bool ScreenshotFloatingToolPaletteWindow::stepStrokeWidth(int direction) {
    return m_paletteHost != nullptr && m_paletteHost->stepStrokeWidth(direction);
}

bool ScreenshotFloatingToolPaletteWindow::stepSelectionOpacity(int direction) {
    return m_paletteHost != nullptr && m_paletteHost->stepSelectionOpacity(direction);
}

bool ScreenshotFloatingToolPaletteWindow::stepSpotlightOpacity(int direction) {
    return m_paletteHost != nullptr && m_paletteHost->stepSpotlightOpacity(direction);
}

bool ScreenshotFloatingToolPaletteWindow::stepFilterIntensity(int direction) {
    return m_paletteHost != nullptr && m_paletteHost->stepFilterIntensity(direction);
}

bool ScreenshotFloatingToolPaletteWindow::stepBrushFilterStrokeWidth(int direction) {
    return m_paletteHost != nullptr && m_paletteHost->stepBrushFilterStrokeWidth(direction);
}

bool ScreenshotFloatingToolPaletteWindow::stepWatermarkFontSize(int direction) {
    return m_paletteHost != nullptr && m_paletteHost->stepWatermarkFontSize(direction);
}

void ScreenshotFloatingToolPaletteWindow::cancelDrag() {
    finishPaletteDrag(false);
}

bool ScreenshotFloatingToolPaletteWindow::physicalDragActive() const {
    return m_dpiController != nullptr && m_dpiController->physicalDragActive();
}

adqt::widgets::AdDpiStableWindowDiagnostics
ScreenshotFloatingToolPaletteWindow::dpiTransitionDiagnostics() const {
    return m_dpiController != nullptr ? m_dpiController->diagnostics()
                                      : adqt::widgets::AdDpiStableWindowDiagnostics{};
}

bool ScreenshotFloatingToolPaletteWindow::event(QEvent* event) {
    if (event != nullptr && event->type() == QEvent::WindowDeactivate) {
        finishPaletteDrag(true);
    }
    const bool devicePixelRatioChanged =
        event != nullptr && event->type() == QEvent::DevicePixelRatioChange;
    if (event != nullptr) {
        if (event->type() == QEvent::WinIdChange) {
            applyPlacementScreen();
            // Qt can replace the QWindow/HWND implicitly (for example when capture
            // exclusion enables composition), bypassing restoreNativeSurface().
            applyTransientOwnerWindow(this, m_transientOwnerWindow != nullptr
                                                ? m_transientOwnerWindow.data()
                                                : parentWidget());
        }
    }

    const bool handled = QWidget::event(event);
    if (event != nullptr && event->type() == QEvent::Move && !m_geometryCommitActive) {
        m_lastRequestedContentPosition = contentPosition();
        m_lastRequestedContentPositionValid = true;
        if (m_draggingPalette) {
            m_dragContentPosition = QPointF(m_lastRequestedContentPosition);
        }
        updateMainToolbarPositionSnapshot();
    }
    if (devicePixelRatioChanged && m_dpiController == nullptr) {
        refreshGeometryForVisibleContent(true, true);
    }
    return handled;
}

bool ScreenshotFloatingToolPaletteWindow::eventFilter(QObject* watched, QEvent* event) {
    auto* watchedWidget = qobject_cast<QWidget*>(watched);
    QWidget* editor = nullptr;
    QWidget* editorScope = nullptr;
    for (QWidget* widget = watchedWidget; widget != nullptr && widget != this;
         widget = widget->parentWidget()) {
        const auto registered = m_keyboardEditorScopes.constFind(widget);
        if (registered != m_keyboardEditorScopes.cend()) {
            editor = registered.value();
            editorScope = widget;
            break;
        }
    }
    if (editor != nullptr && event != nullptr) {
        if (startsKeyboardInteraction(editor, *event)) {
            beginKeyboardFocusInteraction(editor);
        } else if ((watched == editor || watched == editorScope) &&
                   event->type() == QEvent::FocusOut) {
            queueKeyboardFocusRelease(editor, KeyboardFocusRelease::FocusOut);
        }
    }

    if (event != nullptr && event->type() == QEvent::Wheel &&
        handleToolbarWheel(static_cast<QWheelEvent*>(event), watchedWidget)) {
        return true;
    }

    return QWidget::eventFilter(watched, event);
}

bool ScreenshotFloatingToolPaletteWindow::nativeEvent(const QByteArray& eventType, void* message,
                                                      qintptr* result) {
    adqt::widgets::detail::constrainTopLevelToolStackingToOwner(this, message);
#if defined(Q_OS_WIN) || defined(_WIN32)
    const auto* msg = static_cast<MSG*>(message);
    if (m_applyingWindowHints && msg != nullptr && msg->message == WM_STYLECHANGING &&
        msg->wParam == static_cast<WPARAM>(GWL_EXSTYLE)) {
        auto* style = reinterpret_cast<STYLESTRUCT*>(msg->lParam);
        // Qt 6.11's WindowCreationData::applyWindowFlags clears WS_EX_LAYERED
        // before initialize() restores it. That discards the displayed surface;
        // the next partial input repaint cannot restore the rest of the toolbar.
        // Both pin and focus changes must preserve the existing layered surface.
        style->styleNew |= style->styleOld & WS_EX_LAYERED;
    }
#endif
    if (handleNativeHitTest(message, result)) {
        return true;
    }
    return QWidget::nativeEvent(eventType, message, result);
}

void ScreenshotFloatingToolPaletteWindow::hideEvent(QHideEvent* event) {
    endKeyboardFocusInteraction();
    cancelDrag();
    QWidget::hideEvent(event);
}

void ScreenshotFloatingToolPaletteWindow::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    applyPlacementScreen();
    const qreal currentDpr = currentWindowDevicePixelRatio();
    if (m_lastAppliedWindowDevicePixelRatio <= 0.0 ||
        !qFuzzyCompare(m_lastAppliedWindowDevicePixelRatio + 1.0, currentDpr + 1.0)) {
        refreshGeometryForVisibleContent(true, true);
    } else {
        refreshPaletteWindow(true);
    }
}

void ScreenshotFloatingToolPaletteWindow::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event);
    SNOW_SHOT_RECORDING_PERF_MILESTONE("toolbar.first_paint");

    QPainter painter(this);
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    painter.fillRect(rect(), Qt::transparent);
}

void ScreenshotFloatingToolPaletteWindow::wheelEvent(QWheelEvent* event) {
    if (handleToolbarWheel(event, this)) {
        return;
    }

    QWidget::wheelEvent(event);
}

void ScreenshotFloatingToolPaletteWindow::updatePaletteGeometryForVisibleContent() {
    if (m_paletteHost == nullptr) {
        return;
    }

    [[maybe_unused]] const QSize previousHostSize = m_paletteHost->size();
    [[maybe_unused]] const QPoint previousHostPosition = m_paletteHost->pos();
    m_paletteHost->prepareForDisplay();
    const QSize windowSize = fixedWindowSizeHint();
    m_paletteHost->setFrameSize(windowSize, m_styleToolbarAboveMain);
#if defined(SNOW_SHOT_TEST_HOOKS)
    if (previousHostSize != m_paletteHost->size() || previousHostPosition != m_paletteHost->pos()) {
        ++m_paletteGeometryRefreshCount;
    }
#endif
}

void ScreenshotFloatingToolPaletteWindow::refreshPaletteWindow(bool forceRepaint) {
    if (!isVisible()) {
        return;
    }

    if (forceRepaint) {
        repaint();
    } else {
        update();
    }
}

bool ScreenshotFloatingToolPaletteWindow::handleNativeHitTest(void* message,
                                                              qintptr* result) const {
#if defined(Q_OS_WIN) || defined(_WIN32)
    if (message == nullptr || result == nullptr) {
        return false;
    }

    const auto* msg = static_cast<const MSG*>(message);
    if (msg->message != WM_NCHITTEST) {
        return false;
    }

    RECT nativeWindowRect{};
    if (msg->hwnd == nullptr || GetWindowRect(msg->hwnd, &nativeWindowRect) == 0) {
        return false;
    }

    const qreal devicePixelRatio = currentWindowDevicePixelRatio();
    const qreal scale = devicePixelRatio > 0.0 ? devicePixelRatio : 1.0;
    const QPoint localPosition(
        static_cast<int>(std::floor(
            static_cast<qreal>(GET_X_LPARAM(msg->lParam) - nativeWindowRect.left) / scale)),
        static_cast<int>(std::floor(
            static_cast<qreal>(GET_Y_LPARAM(msg->lParam) - nativeWindowRect.top) / scale)));
    if (isPointInInteractiveContent(localPosition)) {
        return false;
    }

    *result = HTTRANSPARENT;
    return true;
#else
    Q_UNUSED(message);
    Q_UNUSED(result);
    return false;
#endif
}

bool ScreenshotFloatingToolPaletteWindow::isPointInInteractiveContent(
    const QPoint& localPosition) const {
    if (!rect().contains(localPosition)) {
        return false;
    }
    if (m_paletteHost == nullptr) {
        return true;
    }

    const QRegion interactiveRegion =
        m_paletteHost->interactiveHostRegion().translated(m_paletteHost->pos());
    return interactiveRegion.contains(localPosition);
}

void ScreenshotFloatingToolPaletteWindow::handlePaletteContentChange() {
    SNOW_SHOT_TOOLBAR_PERF_SCOPE("window.palette_content_changed");
    if (m_paletteHost == nullptr) {
        return;
    }
    // Switching tools retires the previous tool's input row. Any keyboard
    // focus interaction that row owned must not outlive it.
    if (m_keyboardFocusInteractionActive && m_keyboardFocusEditor != nullptr &&
        !m_keyboardFocusEditor->isVisible()) {
        endKeyboardFocusInteraction();
    }
    // A secondary panel can change visibility without changing the fixed frame
    // or the main-row anchor.
    updateWindowMask();

    const QSize newWindowSize = fixedWindowSizeHint();
    const QPoint newContentOffset = contentOffset();
    const QRect newMainRect = mainToolbarContentRect();
    const bool sizeChanged = newWindowSize != m_lastAppliedWindowSize;
    const bool offsetChanged = newContentOffset != m_lastAppliedContentOffset;
    const bool mainAnchorChanged = newMainRect != m_lastAppliedMainToolbarContentRect;
    if (!sizeChanged && !offsetChanged && !mainAnchorChanged) {
        return;
    }

    const bool restoreMainToolbarPosition =
        mainAnchorChanged && m_lastMainToolbarGlobalTopLeftValid && !m_draggingPalette;
    if (restoreMainToolbarPosition && !newMainRect.isEmpty()) {
        // Preserve the main row in the geometry commit itself. Restoring it with
        // a second move exposes an intermediate native position when rows change.
        m_lastRequestedContentPosition = m_lastMainToolbarGlobalTopLeft - newMainRect.topLeft();
        m_lastRequestedContentPositionValid = true;
    }
    refreshGeometryForVisibleContent(true);
    emit visibleContentChanged();
}

bool ScreenshotFloatingToolPaletteWindow::applyPlacementScreen() {
    if (m_placementScreen == nullptr) {
        return false;
    }

    QWindow* handle = windowHandle();
    if (handle == nullptr) {
        return false;
    }
    if (handle->screen() == m_placementScreen) {
        return false;
    }

    handle->setScreen(m_placementScreen);
    return true;
}

void ScreenshotFloatingToolPaletteWindow::refreshGeometryForVisibleContent(
    bool preserveContentPosition, bool forceRepaint) {
    if (m_geometryCommitActive) {
        SNOW_SHOT_TOOLBAR_PERF_COUNTER("window.geometry_request_coalesced");
#if defined(SNOW_SHOT_TEST_HOOKS)
        ++m_coalescedGeometryRequestCount;
#endif
        m_geometryUpdatePending = true;
        m_pendingPreserveContentPosition =
            m_pendingPreserveContentPosition || preserveContentPosition;
        m_pendingForceRepaint = m_pendingForceRepaint || forceRepaint;
        return;
    }

    const bool updatesWereEnabled = updatesEnabled();
    if (updatesWereEnabled) {
        setUpdatesEnabled(false);
    }
    bool repaintRequested = forceRepaint;
    bool committed = false;
    bool preserve = preserveContentPosition;
    do {
        m_geometryCommitActive = true;
        m_geometryUpdatePending = false;
        m_pendingPreserveContentPosition = false;
        m_pendingForceRepaint = false;
        committed = commitGeometryUpdate(preserve) || committed;
        m_geometryCommitActive = false;
        if (m_geometryUpdatePending) {
            preserve = m_pendingPreserveContentPosition;
            repaintRequested = repaintRequested || m_pendingForceRepaint;
        }
    } while (m_geometryUpdatePending);

    if (updatesWereEnabled) {
        setUpdatesEnabled(true);
        if ((committed || repaintRequested) && isVisible()) {
            if (repaintRequested) {
                repaint();
            } else {
                update();
            }
        }
    }
}

bool ScreenshotFloatingToolPaletteWindow::commitGeometryUpdate(bool preserveContentPosition) {
    SNOW_SHOT_TOOLBAR_PERF_SCOPE("window.refresh_geometry");
    const bool hasExistingGeometry = geometry().isValid() && !geometry().isEmpty();
    const bool hasContentAnchor =
        preserveContentPosition && (m_lastRequestedContentPositionValid || hasExistingGeometry);
    const QPoint contentAnchor =
        m_lastRequestedContentPositionValid ? m_lastRequestedContentPosition : contentPosition();

    {
        SNOW_SHOT_TOOLBAR_PERF_SCOPE("window.refresh_geometry.sync_scale");
        syncPalettePhysicalScale();
    }
    {
        SNOW_SHOT_TOOLBAR_PERF_SCOPE("window.refresh_geometry.palette_geometry");
        updatePaletteGeometryForVisibleContent();
    }
    QSize windowSize;
    {
        SNOW_SHOT_TOOLBAR_PERF_SCOPE("window.refresh_geometry.size_hint");
        windowSize = fixedWindowSizeHint();
    }
    if (!windowSize.isValid() || windowSize.isEmpty()) {
        return false;
    }

    const qreal currentDpr = m_committedWindowDevicePixelRatio > 0.0
                                 ? m_committedWindowDevicePixelRatio
                                 : currentWindowDevicePixelRatio();
    const QPoint newContentOffset = contentOffset();
    const QRect newMainToolbarRect = mainToolbarContentRect();
    const bool changed =
        m_lastAppliedWindowDevicePixelRatio <= 0.0 ||
        !qFuzzyCompare(m_lastAppliedWindowDevicePixelRatio + 1.0, currentDpr + 1.0) ||
        m_lastAppliedWindowSize != windowSize || size() != windowSize ||
        m_lastAppliedContentOffset != newContentOffset ||
        m_lastAppliedMainToolbarContentRect != newMainToolbarRect;
    if (!changed) {
        updateWindowMask();
        return false;
    }

    SNOW_SHOT_TOOLBAR_PERF_COUNTER("window.geometry_committed");
#if defined(SNOW_SHOT_TEST_HOOKS)
    ++m_committedGeometryPassCount;
#endif

    {
        SNOW_SHOT_TOOLBAR_PERF_SCOPE("window.refresh_geometry.apply_geometry");
        if (hasContentAnchor && !m_processingNativeDpiChange) {
            m_lastRequestedContentPosition = contentAnchor;
            m_lastRequestedContentPositionValid = true;
            applyContentGeometry(contentAnchor, windowSize);
        } else if (!m_processingNativeDpiChange) {
            resize(windowSize);
        }
    }
    if (m_processingNativeDpiChange) {
        m_lastRequestedContentPosition =
            physicalDragActive() ? m_dragContentPosition.toPoint() : contentPosition();
        m_lastRequestedContentPositionValid = true;
    }
    if (m_draggingPalette && hasContentAnchor) {
        m_dragContentPosition =
            QPointF(m_processingNativeDpiChange ? m_lastRequestedContentPosition : contentAnchor);
    }
    updateMainToolbarPositionSnapshot();
    m_lastAppliedWindowDevicePixelRatio = currentDpr;
    m_lastAppliedWindowSize = windowSize;
    m_lastAppliedContentOffset = contentOffset();
    m_lastAppliedMainToolbarContentRect = newMainToolbarRect;
    updateWindowMask();
#if defined(SNOW_SHOT_TEST_HOOKS)
    ++m_windowResizeOrReanchorCount;
#endif
    if (!m_processingNativeDpiChange) {
        SNOW_SHOT_TOOLBAR_PERF_SCOPE("window.refresh_geometry.stable_physical_size");
        refreshStablePhysicalWindowSize();
    }
    return true;
}

void ScreenshotFloatingToolPaletteWindow::ensureReferenceDevicePixelRatio() {
    if (m_referenceDevicePixelRatio > 0.0) {
        return;
    }
    if (m_placementScreen != nullptr && m_placementScreen->devicePixelRatio() > 0.0) {
        m_referenceDevicePixelRatio = m_placementScreen->devicePixelRatio();
        return;
    }
    if (m_dpiController != nullptr && m_dpiController->hasBaseline()) {
        m_referenceDevicePixelRatio = m_dpiController->referenceDpr();
        return;
    }

    const qreal devicePixelRatio = targetDevicePixelRatio();
    m_referenceDevicePixelRatio = devicePixelRatio > 0.0 ? devicePixelRatio : 1.0;
}

void ScreenshotFloatingToolPaletteWindow::syncPalettePhysicalScale() {
    if (m_paletteHost == nullptr) {
        return;
    }

#if defined(Q_OS_MACOS)
    const qreal currentDpr = currentWindowDevicePixelRatio();
    const qreal referenceDpr = currentDpr;
#else
    ensureReferenceDevicePixelRatio();
    const qreal currentDpr = m_committedWindowDevicePixelRatio > 0.0
                                 ? m_committedWindowDevicePixelRatio
                                 : currentWindowDevicePixelRatio();
    const qreal referenceDpr = m_referenceDevicePixelRatio;
#endif
    const adqt::widgets::AdControlScaleContext context =
        adqt::widgets::AdControlScaleContext::fromDprsAndContentScale(referenceDpr, currentDpr,
                                                                      m_paletteScaleMultiplier);
#if !defined(Q_OS_MACOS)
    if (m_dpiController != nullptr && !m_dpiController->hasBaseline()) {
        // Establish the requested pixel extent before moving/resizing can deliver
        // DPI messages. Measuring an intermediate placement would freeze the old size.
        const QSize physicalExtent = adqt::widgets::scaleControlSize(
            kToolbarWindowPresetSize, referenceDpr * m_paletteScaleMultiplier);
        m_dpiController->captureBaseline(referenceDpr, physicalExtent);
    }
#endif
    m_paletteHost->setScaleContext(context);
    m_paletteHost->setShadowMargins(ScreenshotToolPaletteHost::defaultShadowMargins());
}

void ScreenshotFloatingToolPaletteWindow::refreshStablePhysicalWindowSize() {
#if !defined(Q_OS_MACOS)
    if (m_dpiController != nullptr) {
        // Normal layout/DPI synchronization only observes the established baseline.
        if (!m_dpiController->hasBaseline())
            m_dpiController->captureBaseline(targetDevicePixelRatio());
        m_dpiController->setPhysicalContentOffset(
            QPointF(contentOffset() + mainToolbarContentRect().topLeft()) *
            currentWindowDevicePixelRatio());
    }
#endif
}

QRect ScreenshotFloatingToolPaletteWindow::mainToolbarContentRect() const {
    return m_paletteHost != nullptr ? m_paletteHost->mainToolbarContentRect() : QRect();
}

void ScreenshotFloatingToolPaletteWindow::updateMainToolbarPositionSnapshot() {
    const QRect mainRect = mainToolbarContentRect();
    if (mainRect.isEmpty()) {
        m_lastMainToolbarGlobalTopLeftValid = false;
        return;
    }

    const QPoint currentContentPosition =
        physicalDragActive() ? m_dragContentPosition.toPoint() : contentPosition();
    m_lastMainToolbarGlobalTopLeft = currentContentPosition + mainRect.topLeft();
    m_lastMainToolbarGlobalTopLeftValid = true;
}

qreal ScreenshotFloatingToolPaletteWindow::currentWindowDevicePixelRatio() const {
#if defined(SNOW_SHOT_TEST_HOOKS)
    if (m_testWindowDevicePixelRatio > 0.0) {
        return m_testWindowDevicePixelRatio;
    }
#endif
    if (QWindow* handle = const_cast<ScreenshotFloatingToolPaletteWindow*>(this)->windowHandle()) {
        const qreal windowDpr = handle->devicePixelRatio();
        if (windowDpr > 0.0) {
            return windowDpr;
        }
    }

    const qreal widgetDpr = devicePixelRatioF();
    if (widgetDpr > 0.0) {
        return widgetDpr;
    }

    return 1.0;
}

qreal ScreenshotFloatingToolPaletteWindow::targetDevicePixelRatio() const {
    if (m_placementScreen != nullptr && m_placementScreen->devicePixelRatio() > 0.0) {
        return m_placementScreen->devicePixelRatio();
    }

    return currentWindowDevicePixelRatio();
}

void ScreenshotFloatingToolPaletteWindow::beginPaletteDrag(const QPoint& globalPosition) {
    if (m_paletteHost == nullptr) {
        return;
    }

    QPointF physicalPosition;
    if (native::currentPhysicalCursorPosition(&physicalPosition)) {
        beginPaletteDragAtPhysicalPosition(globalPosition, physicalPosition);
        return;
    }

    m_draggingPalette = true;
    m_lastDragPosition = dragPositionForEvent(globalPosition);
    m_dragContentPosition = QPointF(contentPosition());
    raise();
}

void ScreenshotFloatingToolPaletteWindow::beginPaletteDragAtPhysicalPosition(
    const QPoint& globalPosition, const QPointF& physicalPosition) {
    if (m_paletteHost == nullptr) {
        return;
    }

    m_draggingPalette = true;
    m_lastDragPosition = dragPositionForEvent(globalPosition, physicalPosition);
    if (m_dpiController != nullptr && m_dpiController->beginPhysicalDrag(physicalPosition)) {
        m_dragContentPosition = QPointF(contentPosition());
        raise();
        return;
    }
    m_dragContentPosition = QPointF(contentPosition());
}

void ScreenshotFloatingToolPaletteWindow::updatePaletteDrag(const QPoint& globalPosition) {
    if (!m_draggingPalette) {
        return;
    }

    QPointF physicalPosition;
    if (native::currentPhysicalCursorPosition(&physicalPosition) &&
        updatePaletteDragAtPhysicalPosition(globalPosition, physicalPosition)) {
        return;
    }

    const QPointF dragPosition = dragPositionForEvent(globalPosition);
    const QPointF delta = dragPosition - m_lastDragPosition;
    m_lastDragPosition = dragPosition;
    if (qFuzzyIsNull(delta.x()) && qFuzzyIsNull(delta.y())) {
        return;
    }

    m_dragContentPosition += delta;
    moveContentDuringDrag(m_dragContentPosition.toPoint());
}

QPoint
ScreenshotFloatingToolPaletteWindow::constrainedContentPosition(const QPoint& position) const {
    return constrainedContentPosition(QPointF(position)).toPoint();
}

QPointF
ScreenshotFloatingToolPaletteWindow::constrainedContentPosition(const QPointF& position) const {
    if (!m_movementLogicalBounds.isValid()) {
        return position;
    }

    const QRect paletteRect = occupiedContentRect();
    if (paletteRect.isEmpty()) {
        return position;
    }

    QPointF constrained = position;
    const double minX = static_cast<double>(m_movementLogicalBounds.left() - paletteRect.left());
    const double minY = static_cast<double>(m_movementLogicalBounds.top() - paletteRect.top());
    const double maxX =
        std::max(minX, static_cast<double>(m_movementLogicalBounds.right() - paletteRect.right()));
    const double maxY = std::max(
        minY, static_cast<double>(m_movementLogicalBounds.bottom() - paletteRect.bottom()));
    constrained.setX(std::clamp(constrained.x(), minX, maxX));
    constrained.setY(std::clamp(constrained.y(), minY, maxY));
    return constrained;
}

bool ScreenshotFloatingToolPaletteWindow::updatePaletteDragAtPhysicalPosition(
    const QPoint& globalPosition, const QPointF& physicalPosition) {
    if (!m_draggingPalette || !physicalDragActive()) {
        return false;
    }

    const QPointF dragPosition = dragPositionForEvent(globalPosition, physicalPosition);
    m_dragContentPosition += dragPosition - m_lastDragPosition;
    m_lastDragPosition = dragPosition;
    if (!m_dpiController->moveForPhysicalCursor(physicalPosition)) {
        m_dpiController->endPhysicalDrag();
        moveContentDuringDrag(m_dragContentPosition.toPoint());
        return true;
    }

    m_lastRequestedContentPosition = m_dragContentPosition.toPoint();
    m_lastRequestedContentPositionValid = true;
    updateMainToolbarPositionSnapshot();
    return true;
}

void ScreenshotFloatingToolPaletteWindow::moveContentDuringDrag(const QPoint& position) {
    SNOW_SHOT_TOOLBAR_PERF_SCOPE("window.drag_move");
    const QPoint targetPosition = position;
    m_lastRequestedContentPosition = targetPosition;
    m_lastRequestedContentPositionValid = true;

    const QPoint targetWindowPosition = targetPosition - contentOffset();
    if (pos() != targetWindowPosition) {
        move(targetWindowPosition);
    }

    m_lastRequestedContentPosition = contentPosition();
    m_dragContentPosition = QPointF(m_lastRequestedContentPosition);
    updateMainToolbarPositionSnapshot();
}

void ScreenshotFloatingToolPaletteWindow::finishPaletteDrag(bool emitFinished) {
    if (!m_draggingPalette) {
        return;
    }

    m_draggingPalette = false;
    if (m_dpiController != nullptr) {
        m_dpiController->endPhysicalDrag();
    }
    if (m_paletteHost != nullptr) {
        m_paletteHost->cancelDrag();
    }
    if (emitFinished) {
        emit dragFinished();
    }
}

bool ScreenshotFloatingToolPaletteWindow::handleToolbarWheel(QWheelEvent* event,
                                                             const QWidget* receiver) {
    return m_paletteHost != nullptr && m_paletteHost->handleToolbarWheel(event, receiver);
}

void ScreenshotFloatingToolPaletteWindow::applyWindowAttributes() {
#if defined(Q_OS_MACOS)
    setAttribute(Qt::WA_MacAlwaysShowToolWindow, true);
#endif
    setAttribute(Qt::WA_TranslucentBackground, true);
    setAttribute(Qt::WA_NoSystemBackground, true);
    const bool acceptsFocus = !windowFlags().testFlag(Qt::WindowDoesNotAcceptFocus);
    setAttribute(Qt::WA_ShowWithoutActivating, !acceptsFocus);
    // Tool windows must still dispatch tooltip events.
    setAttribute(Qt::WA_AlwaysShowToolTips, true);
    setAutoFillBackground(false);
    setFocusPolicy(acceptsFocus ? Qt::StrongFocus : Qt::NoFocus);
}

void ScreenshotFloatingToolPaletteWindow::updateWindowMask() {
#if defined(Q_OS_MACOS)
    if (m_paletteHost == nullptr) {
        return;
    }
    // Cocoa uses this mask for input and backing-layer clipping. The host keeps
    // antialiased edge coverage while excluding corners, gaps and unused frame
    // space; painted alpha supplies the smooth silhouette for AppKit's shadow.
    const QRegion body =
        m_paletteHost->surfaceHostRegion().translated(m_paletteHost->pos()).intersected(rect());
    if (mask() != body) {
        setMask(body);
    }
    if (isVisible()) {
        adqt::widgets::detail::updateMacWindowSurfaceShadow(this);
    }
#endif
}

void ScreenshotFloatingToolPaletteWindow::prewarmScopeIcons(QWidget* scope) {
    if (scope == nullptr) {
        return;
    }
    QList<adqt::icons::IconPixmapRequest> requests;
    const qreal dpr = m_placementScreen != nullptr
                          ? m_placementScreen->devicePixelRatio()
                          : (screen() != nullptr ? screen()->devicePixelRatio() : 1.0);
    const QList<adqt::widgets::AdButton*> buttons = scope->findChildren<adqt::widgets::AdButton*>();
    for (const auto* button : buttons) {
        if (button == nullptr || !button->iconRef().isValid()) {
            continue;
        }
        adqt::icons::IconPixmapRequest request;
        request.ref = button->iconRef();
        request.render.logicalSize = button->iconSize();
        request.render.devicePixelRatio = dpr;
        requests.append(request);
    }
    adqt::icons::prewarm(requests);
}

bool ScreenshotFloatingToolPaletteWindow::registerKeyboardEditor(QWidget* scope, QWidget* editor) {
    // Enabled and read-only states can change while the row remains materialized.
    if (scope->focusPolicy() == Qt::NoFocus || m_keyboardEditorScopes.value(scope) == editor) {
        return false;
    }
    m_keyboardEditorScopes.insert(scope, editor);
    scope->installEventFilter(this);
    for (QWidget* child : scope->findChildren<QWidget*>()) {
        child->installEventFilter(this);
    }
    connect(scope, &QObject::destroyed, this,
            [this, scope]() { m_keyboardEditorScopes.remove(scope); });
    connect(editor, &QObject::destroyed, this, [this]() {
        QTimer::singleShot(0, this, [this]() {
            if (m_keyboardFocusInteractionActive && m_keyboardFocusEditor == nullptr) {
                endKeyboardFocusInteraction();
            }
        });
    });
    return true;
}

void ScreenshotFloatingToolPaletteWindow::registerMaterializedScope(QWidget* scope) {
    if (scope == nullptr) {
        return;
    }
    const auto selects = scope->findChildren<adqt::widgets::AdSelect*>();
    for (QLineEdit* editor : scope->findChildren<QLineEdit*>()) {
        // Searchable selects own their focus interaction for the popup's lifetime.
        const bool selectEditor =
            std::any_of(selects.cbegin(), selects.cend(),
                        [editor](const auto* select) { return select->isAncestorOf(editor); });
        // Spin boxes own focus, editing completion and affixes outside the line edit.
        auto* spinBox = qobject_cast<QAbstractSpinBox*>(editor->parentWidget());
        QWidget* editorScope = spinBox != nullptr ? static_cast<QWidget*>(spinBox) : editor;
        if (selectEditor || !registerKeyboardEditor(editorScope, editor)) {
            continue;
        }
        const QPointer<QWidget> guardedEditor = editor;
        const auto finishEditing = [this, guardedEditor]() {
            queueKeyboardFocusRelease(guardedEditor, KeyboardFocusRelease::EditingFinished);
        };
        if (spinBox != nullptr) {
            connect(spinBox, &QAbstractSpinBox::editingFinished, this, finishEditing);
        } else {
            connect(editor, &QLineEdit::editingFinished, this, finishEditing);
        }
    }
    for (auto* slider : scope->findChildren<adqt::widgets::AdMultiSlider*>()) {
        // Detached popups own their activation. Inline sliders keep focus after a drag
        // so the user can fine-tune the value with the arrow keys.
        if (slider->window() == this) {
            registerKeyboardEditor(slider, slider);
        }
    }
    for (adqt::widgets::AdSelect* select : selects) {
        if (select == nullptr || select->lineEdit() == nullptr ||
            select->property("snowShotFloatingFocusRegistered").toBool()) {
            continue;
        }
        select->setProperty("snowShotFloatingFocusRegistered", true);
        if (!select->searchEnabled()) {
            // A detached list opens without activating. Hand it the active editor's
            // focus so FocusOut can restore the toolbar's non-activating policy.
            connect(select, &adqt::widgets::AdSelect::popupVisibleChanged, this,
                    [this, select](bool visible) {
                        if (!visible || !m_keyboardFocusInteractionActive ||
                            QGuiApplication::focusWindow() != windowHandle() ||
                            select->window() != this || select->focusPolicy() == Qt::NoFocus)
                            return;
                        auto* view = select->view();
                        if (view && view->window() != this)
                            activateKeyboardWindow(view->window()->windowHandle());
                    });
            continue;
        }
        connect(select, &adqt::widgets::AdSelect::popupOpening, this,
                [this, select]() { beginKeyboardFocusInteraction(select->lineEdit()); });
        connect(select, &adqt::widgets::AdSelect::popupVisibleChanged, this,
                [this, select](bool visible) {
                    if (!visible) {
                        endKeyboardFocusInteraction(select->lineEdit());
                    }
                });
    }
    for (adqt::widgets::AdButton* button : scope->findChildren<adqt::widgets::AdButton*>()) {
        if (button == nullptr || button->property("snowShotDpiSurfaceRegistered").toBool()) {
            continue;
        }
        button->setProperty("snowShotDpiSurfaceRegistered", true);
        if (m_dpiController != nullptr && button->busyIndicatorSurface() != nullptr) {
            m_dpiController->registerAuxiliarySurface(button->busyIndicatorSurface());
        }
        connect(button, &adqt::widgets::AdButton::busyIndicatorSurfaceChanged, this,
                [this](QWidget* surface) {
                    if (m_dpiController != nullptr) {
                        m_dpiController->registerAuxiliarySurface(surface);
                    }
                });
    }
    prewarmScopeIcons(scope);
}

void ScreenshotFloatingToolPaletteWindow::syncWindowHints() {
    auto* handle = windowHandle();
    if (!handle)
        return;

    // Qt reapplies all native flags at once. The widget owns the persistent
    // hints, while an active editor temporarily overrides only focus acceptance.
    const auto defaults = windowFlags();
    const bool acceptsFocus =
        m_keyboardFocusInteractionActive || !defaults.testFlag(Qt::WindowDoesNotAcceptFocus);
    const auto current = handle->flags();
    auto flags = current;
    flags.setFlag(Qt::WindowStaysOnTopHint, defaults.testFlag(Qt::WindowStaysOnTopHint));
    flags.setFlag(Qt::WindowDoesNotAcceptFocus, !acceptsFocus);
    if (flags == current)
        return;

    const QScopedValueRollback applying(m_applyingWindowHints, true);
    handle->setFlags(flags);
#if defined(Q_OS_WIN) || defined(_WIN32)
    if (internalWinId() && QGuiApplication::platformName() == QStringLiteral("windows"))
        static_cast<void>(native::setKeyboardFocusEnabled(internalWinId(), acceptsFocus));
#endif
}

void ScreenshotFloatingToolPaletteWindow::beginKeyboardFocusInteraction(QWidget* editor) {
    if (editor == nullptr) {
        return;
    }

    // A queued completion belongs to the interaction that produced it, even
    // when another click reopens the same editor before that callback runs.
    ++m_keyboardFocusInteractionGeneration;
    m_keyboardFocusEditor = editor;
    m_keyboardFocusInteractionActive = true;
#if defined(Q_OS_WIN) || defined(_WIN32)
    static_cast<void>(winId());
#endif
    syncWindowHints();
    activateKeyboardWindow(windowHandle());
    editor->setFocus(Qt::MouseFocusReason);
}

void ScreenshotFloatingToolPaletteWindow::queueKeyboardFocusRelease(QWidget* editor,
                                                                    KeyboardFocusRelease reason) {
    if (editor == nullptr || m_keyboardFocusEditor != editor) {
        return;
    }
    const quint64 generation = m_keyboardFocusInteractionGeneration;
    QTimer::singleShot(0, this, [this, generation, reason]() {
        if (generation != m_keyboardFocusInteractionGeneration || !m_keyboardFocusEditor) {
            return;
        }
        // Return commits text even if the editor retains focus. A transient focus
        // change within a compound editor should leave the interaction active.
        if (reason == KeyboardFocusRelease::EditingFinished || !m_keyboardFocusEditor->hasFocus()) {
            endKeyboardFocusInteraction();
        }
    });
}

void ScreenshotFloatingToolPaletteWindow::endKeyboardFocusInteraction(QWidget* editor) {
    if (editor != nullptr && m_keyboardFocusEditor != editor) {
        return;
    }
    m_keyboardFocusEditor.clear();
    if (!m_keyboardFocusInteractionActive) {
        return;
    }

    m_keyboardFocusInteractionActive = false;
    ++m_keyboardFocusInteractionGeneration;
    syncWindowHints();

    // A popup or another window can take focus before the queued FocusOut runs.
    // Restore the owner only while the toolbar still owns activation.
    if (QGuiApplication::focusWindow() != windowHandle()) {
        return;
    }
    QWidget* owner =
        m_transientOwnerWindow != nullptr ? m_transientOwnerWindow.data() : parentWidget();
    if (owner != nullptr && owner->isVisible()) {
        activateKeyboardWindow(owner->windowHandle());
    }
}

QSize ScreenshotFloatingToolPaletteWindow::fixedWindowSizeHint() const {
    // Keep the native frame stable across tool changes on every platform. Cocoa's
    // panel mask excludes the transparent reserve from native input routing.
    const qreal scale = m_paletteHost != nullptr ? m_paletteHost->physicalScale() : 1.0;
    return QSize(qMax(1, qRound(kToolbarWindowPresetSize.width() * scale)),
                 qMax(1, qRound(kToolbarWindowPresetSize.height() * scale)));
}

QPoint ScreenshotFloatingToolPaletteWindow::contentOffset() const {
    return m_paletteHost != nullptr ? m_paletteHost->pos() + m_paletteHost->contentOffset()
                                    : QPoint();
}

QPointF
ScreenshotFloatingToolPaletteWindow::dragPositionForEvent(const QPoint& globalPosition) const {
    QPointF physicalPosition;
    if (native::currentPhysicalCursorPosition(&physicalPosition)) {
        return dragPositionForEvent(globalPosition, physicalPosition);
    }

    return QPointF(globalPosition);
}

QPointF
ScreenshotFloatingToolPaletteWindow::dragPositionForEvent(const QPoint& globalPosition,
                                                          const QPointF& physicalPosition) const {
    return ScreenshotGeometryMapper::logicalDragPositionForPhysicalPoint(
        QPointF(globalPosition), physicalPosition, m_movementLogicalBounds,
        m_movementPhysicalBounds);
}
