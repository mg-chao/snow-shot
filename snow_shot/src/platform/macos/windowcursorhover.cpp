// SPDX-License-Identifier: GPL-3.0-or-later
#include "windowcursorcoordinator_p.h"

#include <QApplication>
#include <QEvent>
#include <QMouseEvent>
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

// The top-level background is a real receiver. Holes and native children
// belong to other tracking areas, even when childAt() also returns null.
QWidget* hoverReceiverAt(QWidget* window, const QPoint& local) {
    if (!window->rect().contains(local) || outsideMask(window->windowHandle(), local))
        return nullptr;
    QWidget* child = window->childAt(local);
    if (!child)
        return window;
    if (child->internalWinId() || child->nativeParentWidget() != window)
        return nullptr;
    return child;
}

void enterWindow(QWindow* surface, const QPoint& local, const QPoint& global) {
    QWindowSystemInterface::handleEnterEvent<QWindowSystemInterface::SynchronousDelivery>(
        surface, QHighDpi::toNativeLocalPosition(local, surface),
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

void finishWindowHover(QPointer<QWidget> previous) {
    // QPA already recorded the next surface. Only finish its predecessor's
    // widget hover, without resetting Qt's current mouse window.
    QEvent leave(QEvent::Leave);
    QCoreApplication::sendEvent(previous->windowHandle(), &leave);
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

bool WindowCursorCoordinator::preserveWindowHover(QWidget* window) const {
    if (!acceptsInput(window))
        return false;
    const QPoint global = QCursor::pos();
    const QPoint local = window->mapFromGlobal(global);
    QWidget* receiver = hoverReceiverAt(window, local);
    if (!receiver || receiver != m_hoverReceiver || !receiver->underMouse() ||
        m_backend.hoverTarget() != window)
        return false;

    // QPA has already changed its mouse window before our filter runs. Restore
    // it before returning, since a modal can open before the queued refresh.
    // The repeated enter is filtered before it reaches the widgets.
    enterWindow(window->windowHandle(), local, global);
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
        QWindow* surface = previous->windowHandle();
        if (!outsideMask(surface, previous->mapFromGlobal(QCursor::pos())) ||
            !beginHoverRepair(m_hoverReceiver))
            return false;
        QWindowSystemInterface::handleLeaveEvent<QWindowSystemInterface::SynchronousDelivery>(
            surface);
        return true;
    }
    const QPoint global = QCursor::pos();
    const QPoint local = window->mapFromGlobal(global);
    QWidget* receiver = hoverReceiverAt(window, local);
    if (!receiver)
        return false;

    // QWidget ancestors remain underMouse() when a descendant is hovered.
    // A layout change can expose that ancestor again without a new enter.
    const bool exposedParent =
        receiver != m_hoverReceiver && receiver->isAncestorOf(m_hoverReceiver);
    const bool windowEntered = window->underMouse();
    if (windowEntered && receiver->underMouse() && !exposedParent)
        return false;

    if (!beginHoverRepair(receiver))
        return false;
    QWindow* surface = window->windowHandle();
    if (!windowEntered) {
        // Also restore Qt's current mouse window for the next modal's pre-block leave.
        enterWindow(surface, local, global);
    } else if (receiver == window) {
        returnToBackground(window, m_hoverReceiver, local, global);
    } else {
        // Use Qt's widget visibility transition. It balances sibling leaves
        // and enters without delivering a fictitious mouse move to the canvas.
        QApplicationPrivate::instance()->sendSyntheticEnterLeave(receiver);
    }
    return true;
}

bool WindowCursorCoordinator::filterWindowHover(QWindow* surface, const QEvent* event) {
    // Keep explicit transitions, including our background enter and the
    // deliberate leave Qt sends before WindowBlocked.
    if (event->type() != QEvent::MouseMove && !event->spontaneous())
        return false;
    if (m_roots.isEmpty() || !surface->isTopLevel() || !surface->handle() ||
        m_destroying.contains(surface))
        return false;
    const auto* pointer =
        event->isSinglePointEvent() ? static_cast<const QSinglePointEvent*>(event) : nullptr;
    const bool inHole = pointer && outsideMask(surface, pointer->position().toPoint());
    if (event->type() == QEvent::MouseMove && !inHole)
        return false;
    // The handle check above keeps this lookup from creating a native surface.
    auto* window = QWidget::find(surface->winId());
    if (!window || !manages(window) || (pointer && pointer->buttons() != Qt::NoButton) ||
        m_buttons != Qt::NoButton || m_backend.mouseGrabber() ||
        (m_backend.buttonsPressed && m_backend.buttonsPressed()) || !m_backend.active() ||
        m_backend.suspended() || QApplication::activePopupWidget())
        return false;
    QWidget* previous = enteredWindow();
    const bool switching = previous && previous != window && manages(previous);
    // An enter or leave changes QPA's mouse window before our filter runs.
    // A stale tracking callback must not displace the current receiver.
    if (switching && event->type() != QEvent::MouseMove && preserveWindowHover(previous))
        return true;

    // A move into a hole can be the only event within a rectangular frame.
    // Upgrade that move to a hover check without disturbing an underlying canvas.
    if (inHole) {
        if (previous == window)
            invalidateHover();
        return true;
    }

    // QWidgetWindow delivers a leave to Qt's last non-native mouse
    // receiver, even for a late exit from a different tracking area.
    if (event->type() == QEvent::Leave)
        return (switching && !window->underMouse()) || preserveWindowHover(window);
    // QPA records the new mouse window before dispatch. A repeated enter
    // would replace Qt's child receiver without first ending its hover.
    if (previous == window && window->underMouse() && pointer &&
        hoverReceiverAt(window, pointer->position().toPoint()))
        return true;
    // Tracking areas can report the next enter before the old exit. Finish
    // the previous hover before Qt replaces its last mouse receiver.
    if (switching && previous->underMouse() && previous->windowHandle()) {
        QPointer<QWindow> guard(surface);
        finishWindowHover(previous);
        return !guard;
    }
    return false;
}
} // namespace snow_shot::platform::macos::detail
