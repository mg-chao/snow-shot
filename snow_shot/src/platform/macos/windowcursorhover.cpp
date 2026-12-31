// SPDX-License-Identifier: GPL-3.0-or-later
#include "windowcursorcoordinator_p.h"

#include <QApplication>
#include <QEvent>
#include <QMouseEvent>
#include <QtMath>
#include <QtGui/private/qhighdpiscaling_p.h>
#include <QtWidgets/private/qapplication_p.h>
#include <qpa/qwindowsysteminterface.h>

namespace snow_shot::platform::macos::detail {
namespace {
constexpr qsizetype kMaxHoverRepairs = 2;

bool outsideMask(QWindow* surface, const QPoint& local) {
    const QRegion mask = surface->mask();
    return !mask.isEmpty() && !mask.contains(local);
}

// Check the mask before treating a missing child as a hit on the window background.
QWidget* receiverAt(QWidget* window, const QPointF& local) {
    if (!window->rect().contains(QPoint(qFloor(local.x()), qFloor(local.y()))) ||
        outsideMask(window->windowHandle(), local.toPoint()))
        return nullptr;
    QWidget* child = window->childAt(local);
    return child ? child : window;
}

QWidget* nativeReceiver(QWidget* widget) {
    return widget && !widget->internalWinId() ? widget->nativeParentWidget() : widget;
}

QWidget* nativeReceiverAt(QWidget* window, const QPointF& global) {
    return nativeReceiver(receiverAt(window, window->mapFromGlobal(global)));
}

void enterWindow(QWindow* surface, const QPointF& global) {
    QWindowSystemInterface::handleEnterEvent<QWindowSystemInterface::SynchronousDelivery>(
        surface, QHighDpi::toNativeLocalPosition(surface->mapFromGlobal(global), surface),
        QHighDpi::toNativePixels(global, surface));
}

// sendSyntheticEnterLeave ignores top-levels. Let QWidgetWindow record the
// bare window as its next receiver, but keep the ancestor's existing hover.
// A queued enter/leave pair can be split by a modal opening in between.
class BackgroundEnterFilter final : public QObject {
  public:
    explicit BackgroundEnterFilter(QWidget* window) : m_window(window) {
        qApp->installEventFilter(this);
    }
    ~BackgroundEnterFilter() override {
        qApp->removeEventFilter(this);
    }

    bool eventFilter(QObject* watched, QEvent* event) override {
        return watched == m_window &&
               (event->type() == QEvent::Enter || event->type() == QEvent::HoverEnter);
    }

  private:
    QWidget* const m_window;
};

void returnToBackground(QPointer<QWidget> window, QPointer<QWidget> previous, const QPoint& local,
                        const QPoint& global) {
    {
        BackgroundEnterFilter filter(window);
        QEnterEvent enter(local, local, global);
        QCoreApplication::sendEvent(window->windowHandle(), &enter);
    }
    // Dispatch only the descendant leaves, including Qt's normal cursor reset.
    if (window && previous && previous->window() == window)
        QApplicationPrivate::dispatchEnterLeave(window, previous, global);
}

void finishWindowHover(QWidget* native) {
    // QWidgetWindow expects a native child to receive its own leave. QPA
    // already recorded the next surface, so only finish the widget hover.
    QPointer<QWidget> previous = native->window();
    QEvent leave(QEvent::Leave);
    QCoreApplication::sendEvent(native->windowHandle(), &leave);
    // Qt can merge a queued enter for the masked frame into that leave,
    // ending the child hover but leaving the top-level widget hovered.
    if (previous && previous->underMouse()) {
        QEvent exit(QEvent::Leave);
        QCoreApplication::sendEvent(previous, &exit);
    }
}
} // namespace

QWidget* WindowCursorCoordinator::enteredWindow() const {
    return m_hoverReceiver ? m_hoverReceiver->window() : nullptr;
}

QWidget* WindowCursorCoordinator::enteredNativeWidget() const {
    return nativeReceiver(m_hoverReceiver);
}

bool WindowCursorCoordinator::canRouteHover() const {
    return m_buttons == Qt::NoButton && !m_backend.mouseGrabber() &&
           !(m_backend.buttonsPressed && m_backend.buttonsPressed()) && m_backend.active() &&
           !m_backend.suspended() && !QApplication::activePopupWidget();
}

bool WindowCursorCoordinator::preserveWindowHover(QWidget* window) const {
    if (!acceptsInput(window))
        return false;
    const QPoint global = QCursor::pos();
    QWidget* receiver = receiverAt(window, window->mapFromGlobal(global));
    if (!receiver || receiver != m_hoverReceiver || !receiver->underMouse() ||
        m_backend.hoverTarget(std::nullopt) != window)
        return false;
    QWidget* native = enteredNativeWidget();
    if (!native || !surfaceAcceptsInput(native->windowHandle()))
        return false;

    // QPA has already changed its mouse window before our filter runs. Restore
    // it before returning, since a modal can open before the queued refresh.
    // The repeated enter is filtered before it reaches the widgets.
    enterWindow(native->windowHandle(), global);
    return true;
}

bool WindowCursorCoordinator::beginHoverRepair(QWidget* receiver) {
    // An enter handler can change the layout. Allow one new receiver to take
    // over, but stop on rejection, oscillation or continual widget replacement.
    if (m_hoverRepairs.contains(receiver) || m_hoverRepairs.size() >= kMaxHoverRepairs)
        return false;
    m_hoverRepairs.append(receiver);
    invalidateHover();
    return true;
}

bool WindowCursorCoordinator::reconcileHover(QWidget* window) {
    if (!window) {
        // A masked toolbar over the desktop has no successor to send an
        // enter. Wait for queued tracking events, then check the live point
        // before ending the hover through QPA.
        QWidget* previous = enteredWindow();
        if (!previous || !previous->underMouse() || !manages(previous) || !acceptsInput(previous))
            return false;
        QWidget* native = enteredNativeWidget();
        if (!native || !surfaceAcceptsInput(native->windowHandle()) ||
            !outsideMask(previous->windowHandle(), previous->mapFromGlobal(QCursor::pos())) ||
            !beginHoverRepair(m_hoverReceiver))
            return false;
        QWindowSystemInterface::handleLeaveEvent<QWindowSystemInterface::SynchronousDelivery>(
            native->windowHandle());
        return true;
    }
    const QPoint global = QCursor::pos();
    const QPoint local = window->mapFromGlobal(global);
    QWidget* receiver = receiverAt(window, local);
    QWidget* native = nativeReceiver(receiver);
    if (!native || !surfaceAcceptsInput(native->windowHandle()))
        return false;

    // Restore the actual mouse window after a modal. Within an entered
    // hierarchy native children keep their own tracking areas.
    if (!window->underMouse()) {
        if (!beginHoverRepair(receiver))
            return false;
        enterWindow(native->windowHandle(), global);
        return true;
    }
    if (native != window)
        return false;

    // QWidget ancestors remain underMouse() when a descendant is hovered.
    // A layout change can expose that ancestor again without a new enter.
    const bool exposedParent =
        receiver != m_hoverReceiver && receiver->isAncestorOf(m_hoverReceiver);
    if (receiver->underMouse() && !exposedParent)
        return false;

    if (!beginHoverRepair(receiver))
        return false;
    if (receiver == window) {
        returnToBackground(window, m_hoverReceiver, local, global);
    } else {
        // Use Qt's widget visibility transition. It balances sibling leaves
        // and enters without delivering a fictitious mouse move to the canvas.
        QApplicationPrivate::instance()->sendSyntheticEnterLeave(receiver);
    }
    return true;
}

void WindowCursorCoordinator::forwardMaskedMove(QWindow* surface, const QMouseEvent& move) const {
    const QPointF global = move.globalPosition();
    QWidget* target = m_backend.hoverTarget(QHighDpi::toNativePixels(global, surface));
    if (!target || !target->isWindow() || target->windowHandle() == surface || !manages(target) ||
        !acceptsInput(target))
        return;

    // The screenshot canvas can have its own native view. Use the closest
    // existing window without promoting any widgets to native children.
    QWidget* native = nativeReceiverAt(target, global);
    if (!native || !surfaceAcceptsInput(native->windowHandle()))
        return;
    QWindow* window = native->windowHandle();

    // Sending a move directly to QWidgetWindow can set underMouse() without
    // updating QPA's mouse window. A modal opened by the move would then send
    // its leave to the toolbar. Establish the destination before dispatch.
    if (native != enteredNativeWidget() || !native->underMouse()) {
        const QPointer<QWidget> targetGuard(target);
        const QPointer<QWindow> windowGuard(window);
        enterWindow(window, global);
        // Enter and leave handlers can open a modal, hide or replace the canvas.
        if (!targetGuard || !windowGuard || !canRouteHover() || !manages(target) ||
            !acceptsInput(target) || !surfaceAcceptsInput(window) ||
            nativeReceiverAt(target, global) != native)
            return;
    }

    // Qt drops a second QPA move at the same global position. Deliver this sample
    // to the hit window so QWidgetWindow performs normal child and hover routing.
    const QPointF local = window->mapFromGlobal(global);
    QMouseEvent mapped(QEvent::MouseMove, local, local, global, move.button(), move.buttons(),
                       move.modifiers(), move.source(), move.pointingDevice());
    mapped.setTimestamp(move.timestamp());
    QCoreApplication::sendEvent(window, &mapped);
}

bool WindowCursorCoordinator::filterWindowHover(QWindow* surface, const QEvent* event) {
    // Keep explicit transitions, including our background enter and the
    // deliberate leave Qt sends before WindowBlocked.
    if (event->type() != QEvent::MouseMove && !event->spontaneous())
        return false;
    if (m_roots.isEmpty() || !surface->handle() || m_destroying.contains(surface))
        return false;
    const auto* pointer =
        event->isSinglePointEvent() ? static_cast<const QSinglePointEvent*>(event) : nullptr;
    const bool inHole =
        pointer && surface->isTopLevel() && outsideMask(surface, pointer->position().toPoint());
    if (event->type() == QEvent::MouseMove && !inHole)
        return false;
    // The handle check above keeps this lookup from creating a native surface.
    auto* native = QWidget::find(surface->winId());
    if (!native || !manages(native) || (pointer && pointer->buttons() != Qt::NoButton) ||
        !canRouteHover())
        return false;
    QWidget* window = native->window();
    QWidget* previous = enteredWindow();
    const bool switching = previous && previous != window && manages(previous);
    // An enter or leave changes QPA's mouse window before our filter runs.
    // A stale tracking callback must not displace the current receiver.
    if (switching && event->type() != QEvent::MouseMove && preserveWindowHover(previous))
        return true;

    // Cocoa tracks the entire rectangular frame. Its move may be the only
    // one Qt receives, even when a different window owns the point.
    if (inHole) {
        if (previous == window)
            invalidateHover();
        if (event->type() == QEvent::MouseMove)
            forwardMaskedMove(surface, *static_cast<const QMouseEvent*>(event));
        return true;
    }

    // QWidgetWindow delivers a leave to Qt's last non-native mouse
    // receiver, even for a late exit from a different tracking area.
    if (event->type() == QEvent::Leave)
        return (switching && !window->underMouse()) || preserveWindowHover(window);
    // QPA records the new mouse window before dispatch. A repeated enter
    // would replace Qt's child receiver without first ending its hover.
    QWidget* previousNative = enteredNativeWidget();
    if (native == previousNative && native->underMouse() && pointer &&
        nativeReceiverAt(window, pointer->globalPosition()) == native)
        return true;
    // Tracking areas can report the next enter before the old exit. Finish
    // the previous hover before Qt replaces its last mouse receiver.
    if (switching && previousNative && previousNative->underMouse() &&
        previousNative->windowHandle()) {
        QPointer<QWindow> guard(surface);
        finishWindowHover(previousNative);
        return !guard;
    }
    return false;
}
} // namespace snow_shot::platform::macos::detail
