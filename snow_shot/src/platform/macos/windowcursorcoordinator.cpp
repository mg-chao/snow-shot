#include "windowcursorcoordinator_p.h"

#include <QAbstractEventDispatcher>
#include <QApplication>
#include <QEvent>
#include <QMouseEvent>
#include <QPlatformSurfaceEvent>
#include <QVarLengthArray>
#include <utility>

namespace snow_shot::platform::macos::detail {
WindowCursorCoordinator::WindowCursorCoordinator(Backend backend, QObject* parent)
    : QObject(parent), m_backend(std::move(backend)) {
    qApp->installEventFilter(this);
    connect(QAbstractEventDispatcher::instance(), &QAbstractEventDispatcher::aboutToBlock, this,
            &WindowCursorCoordinator::observeCursorOwnership);
}

void WindowCursorCoordinator::addWindow(QWidget* window) {
    if (!window || m_roots.contains(window))
        return;
    m_roots.append(window);
    observeWindow(window->windowHandle());
    connect(window, &QObject::destroyed, this, [this] {
        m_roots.removeAll(nullptr);
        invalidateHover();
    });
    invalidateHover();
}

void WindowCursorCoordinator::observeWindow(QWindow* window) {
    if (!window || m_observed.contains(window))
        return;
    m_observed.insert(window);
    connect(window, &QWindow::transientParentChanged, this,
            &WindowCursorCoordinator::invalidateHover);
    connect(window, &QObject::destroyed, this, [this, window] {
        m_observed.remove(window);
        m_blocked.remove(window);
        m_destroying.remove(window);
        invalidateHover();
    });
}

bool WindowCursorCoordinator::manages(QWidget* widget) const {
    QWidget* window = widget->window();
    if (m_roots.contains(window))
        return true;
    QVarLengthArray<QWindow*, 4> visited;
    QWindow* surface = window->windowHandle();
    for (QWindow* owner = surface; owner && !visited.contains(owner);
         owner = owner->transientParent()) {
        visited.append(owner);
        for (const auto& root : m_roots) {
            if (root && root->windowHandle() == owner)
                return true;
        }
    }
    // A pooled tool's live transient owner takes precedence over a QObject
    // parent retained only for storage/lifetime ownership.
    if (surface && surface->transientParent())
        return false;
    for (QWidget* owner = window->parentWidget(); owner; owner = owner->parentWidget()) {
        if (m_roots.contains(owner))
            return true;
    }
    return false;
}

void WindowCursorCoordinator::invalidateHover() {
    m_hoverDirty = true;
    invalidateCursor();
}

void WindowCursorCoordinator::invalidateCursor() {
    if (m_queued || m_roots.isEmpty())
        return;
    m_queued = true;
    // Event filters run before the receiver. Apply only after Qt has resolved
    // child-widget/tool cursors and committed input transparency for this event.
    QMetaObject::invokeMethod(
        this,
        [this] {
            m_queued = false;
            refresh();
        },
        Qt::QueuedConnection);
}

void WindowCursorCoordinator::clearInteraction() {
    m_pressedWindow.clear();
    m_pressedSurface.clear();
    m_buttons = Qt::NoButton;
}

void WindowCursorCoordinator::observeCursorOwnership() {
    // QWidget::releaseMouse() need not send an UngrabMouse event on Cocoa.
    QWidget* grabber = m_backend.mouseGrabber();
    const QCursor* cursor = QGuiApplication::overrideCursor();
    const std::optional<QCursor> current = cursor ? std::optional(*cursor) : std::nullopt;
    if (m_override != current) {
        m_override = current;
        invalidateCursor();
    }
    if (grabber != m_grabber) {
        m_grabber = grabber;
        invalidateHover();
    }
}

bool WindowCursorCoordinator::surfaceAcceptsInput(QWindow* surface) const {
    return surface && surface->handle() &&
           !surface->flags().testFlag(Qt::WindowTransparentForInput) &&
           !m_blocked.contains(surface) && !m_destroying.contains(surface);
}

bool WindowCursorCoordinator::acceptsInput(QWidget* target) const {
    QWidget* window = target->window();
    if (!window->isVisible() || !window->isEnabled() ||
        window->testAttribute(Qt::WA_TransparentForMouseEvents) ||
        !surfaceAcceptsInput(window->windowHandle()) || !m_backend.inputEnabled(target))
        return false;
    // A Qt popup's grab must not let the underlying canvas replace its cursor.
    QWidget* popup = QApplication::activePopupWidget();
    return !popup || popup->window() == window;
}

WindowCursorCoordinator::Owner WindowCursorCoordinator::cursorOwner() {
    if (!m_backend.active()) {
        clearInteraction();
        return {};
    }
    if (m_backend.suspended())
        return {};

    const bool physicalPress = m_backend.buttonsPressed && m_backend.buttonsPressed();
    if (m_backend.buttonsPressed && !physicalPress && m_buttons != Qt::NoButton) {
        clearInteraction();
        m_hoverDirty = true;
    }
    QWidget* grabber = m_backend.mouseGrabber();
    if (m_grabber != grabber) {
        m_grabber = grabber;
        m_hoverDirty = true;
    }
    if (grabber)
        return {grabber, CursorSource::Grab};
    if (m_buttons != Qt::NoButton)
        return {m_pressedSurface ? m_pressedWindow.data() : nullptr, CursorSource::Grab};
    // A native gesture that never entered Qt has no managed implicit owner.
    if (physicalPress)
        return {};
    return {m_backend.hoverTarget(std::nullopt), CursorSource::Hover};
}

void WindowCursorCoordinator::refresh() {
    const auto [target, source] = cursorOwner();
    const bool checkHover = std::exchange(m_hoverDirty, false);
    const bool eligible = target && manages(target) && acceptsInput(target);
    if (checkHover && source == CursorSource::Hover && !QApplication::activePopupWidget() &&
        reconcileHover(eligible ? target->window() : nullptr))
        return;
    m_hoverRepairs.clear();
    if (eligible)
        m_backend.apply(target, source == CursorSource::Grab);
}

bool WindowCursorCoordinator::eventFilter(QObject* watched, QEvent* event) {
    auto* widget = qobject_cast<QWidget*>(watched);
    auto* surface = qobject_cast<QWindow*>(watched);
    if (surface && (event->type() == QEvent::Enter || event->type() == QEvent::Leave ||
                    event->type() == QEvent::MouseMove)) {
        // Qt routes ordinary moves between children. Check the widget tree
        // only on a boundary or when the window never received its enter.
        QWidget* entered = enteredNativeWidget();
        if (event->type() == QEvent::MouseMove && entered && entered->windowHandle() == surface &&
            entered->underMouse())
            invalidateCursor();
        else
            invalidateHover();
        return filterWindowHover(surface, event);
    }
    switch (event->type()) {
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonDblClick:
    case QEvent::MouseButtonRelease:
    case QEvent::MouseMove:
        if (widget) {
            const auto* mouse = static_cast<QMouseEvent*>(event);
            if (event->type() == QEvent::MouseMove && m_buttons == Qt::NoButton &&
                mouse->buttons() == Qt::NoButton) {
                invalidateCursor();
                break;
            }
            if (event->type() == QEvent::MouseButtonPress ||
                event->type() == QEvent::MouseButtonDblClick) {
                if (m_buttons == Qt::NoButton) {
                    m_pressedWindow = widget->window();
                    m_pressedSurface = m_pressedWindow->windowHandle();
                }
                m_buttons = mouse->buttons() | mouse->button();
            } else {
                m_buttons = mouse->buttons();
                if (m_buttons == Qt::NoButton)
                    clearInteraction();
            }
        }
        invalidateHover();
        break;
    case QEvent::ApplicationDeactivate:
        m_hoverReceiver.clear();
        clearInteraction();
        invalidateHover();
        break;
    case QEvent::WindowBlocked:
    case QEvent::WindowUnblocked:
        if (surface) {
            observeWindow(surface);
            if (event->type() == QEvent::WindowBlocked)
                m_blocked.insert(surface);
            else
                m_blocked.remove(surface);
        }
        invalidateHover();
        break;
    case QEvent::PlatformSurface:
        if (surface) {
            observeWindow(surface);
            if (static_cast<QPlatformSurfaceEvent*>(event)->surfaceEventType() ==
                QPlatformSurfaceEvent::SurfaceAboutToBeDestroyed) {
                m_destroying.insert(surface);
                if (auto* entered = enteredNativeWidget();
                    entered && (entered->windowHandle() == surface ||
                                entered->window()->windowHandle() == surface))
                    m_hoverReceiver.clear();
                if (m_pressedSurface == surface) {
                    m_pressedWindow.clear();
                    m_pressedSurface.clear();
                }
            } else
                m_destroying.remove(surface);
        }
        invalidateHover();
        break;
    case QEvent::Show:
    case QEvent::WinIdChange:
        observeWindow(surface ? surface : widget ? widget->windowHandle() : nullptr);
        invalidateHover();
        break;
    case QEvent::Hide:
        if (widget && (widget == m_hoverReceiver || widget == enteredWindow()))
            m_hoverReceiver.clear();
        if ((widget && widget == m_pressedWindow) || (surface && surface == m_pressedSurface)) {
            // A replacement/pooled surface cannot inherit an unfinished gesture.
            // Retain held buttons so hover cannot take over before its release.
            m_pressedWindow.clear();
            m_pressedSurface.clear();
        }
        invalidateHover();
        break;
    case QEvent::Enter:
    case QEvent::Leave:
        invalidateHover();
        if (widget) {
            if (event->type() == QEvent::Enter)
                m_hoverReceiver = widget;
            else if (widget == m_hoverReceiver)
                m_hoverReceiver = widget->isWindow() ? nullptr : widget->parentWidget();
        }
        break;
    case QEvent::CursorChange:
        invalidateCursor();
        break;
    case QEvent::GrabMouse:
    case QEvent::UngrabMouse:
    case QEvent::Move:
    case QEvent::Resize:
    case QEvent::ZOrderChange:
    case QEvent::ParentChange:
    case QEvent::EnabledChange:
    case QEvent::WindowActivate:
    case QEvent::WindowDeactivate:
    case QEvent::ApplicationActivate:
    case QEvent::ApplicationStateChange:
    case QEvent::DevicePixelRatioChange:
    case QEvent::ScreenChangeInternal:
    case QEvent::Expose:
        invalidateHover();
        break;
    default:
        break;
    }
    return false;
}
} // namespace snow_shot::platform::macos::detail
