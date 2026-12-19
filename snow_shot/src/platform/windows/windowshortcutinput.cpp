// SPDX-License-Identifier: GPL-3.0-or-later
#include "windowshortcutinput_p.h"

#include <QCoreApplication>
#include <QKeyEvent>
#include <QWindow>
#include <qt_windows.h>
#include <algorithm>
#include <iterator>
#include <utility>

namespace snow_shot::platform::windows {
WindowShortcutInput::WindowShortcutInput(std::function<void(quint32)> released)
    : m_released(std::move(released)) {
    if (auto* app = QCoreApplication::instance()) {
        app->installNativeEventFilter(this);
        app->installEventFilter(this);
    }
}

bool WindowShortcutInput::nativeEventFilter(const QByteArray& type, void* message, qintptr*) {
    if (!message || type != QByteArrayLiteral("windows_generic_MSG"))
        return false;
    const auto& msg = *static_cast<const MSG*>(message);
    const auto flags = HIWORD(msg.lParam);
    const auto scan = LOBYTE(flags) | ((flags & KF_EXTENDED) ? 0xe000U : 0U);
    if (msg.message == WM_KEYUP || msg.message == WM_SYSKEYUP) {
        m_released(scan);
    } else if (msg.message == WM_KEYDOWN || msg.message == WM_SYSKEYDOWN) {
        // Qt can batch multiple native messages before delivering any QKeyEvents.
        // Bound unmatched messages (e.g. IME input that never becomes a shortcut).
        if (m_pending.size() >= 256)
            m_pending.removeFirst();
        m_pending.append(
            {scan, static_cast<quint32>(msg.wParam), msg.time, (flags & KF_REPEAT) != 0});
    }
    return false;
}

bool WindowShortcutInput::Press::matches(const QKeyEvent& event) const {
    return scan == event.nativeScanCode() && virtualKey == event.nativeVirtualKey() &&
           timestamp == event.timestamp();
}

bool WindowShortcutInput::eventFilter(QObject* watched, QEvent* event) {
    const auto type = event->type();
    if (type == QEvent::ApplicationDeactivate) {
        m_forwardedScans.clear();
        m_current.reset();
        m_pending.clear();
    }
    if ((type != QEvent::ShortcutOverride && type != QEvent::KeyPress &&
         type != QEvent::KeyRelease) ||
        !qobject_cast<QWindow*>(watched))
        return false;

    // Match once at the QWindow boundary, before forwarding to widgets and their
    // parents. All managers must see the same result for this press.
    const auto& key = *static_cast<QKeyEvent*>(event);
    m_current.reset();
    const auto scan = key.nativeScanCode();
    const auto vk = key.nativeVirtualKey();
    if (type == QEvent::KeyRelease) {
        if (!key.isAutoRepeat()) {
            m_forwardedScans.remove(vk);
            for (auto& held : m_forwardedScans) {
                if (held == scan)
                    held = 0;
            }
        }
        return false;
    }
    const auto it = std::ranges::find_if(m_pending, [&](const Press& p) { return p.matches(key); });
    if (it != m_pending.end()) {
        m_current = *it;
        if (type == QEvent::KeyPress) {
            m_pending.erase(m_pending.begin(), std::next(it));
            m_forwardedScans.remove(vk);
        }
    } else if (scan && vk) {
        // SendMessage bypasses the dispatcher (e.g. a native modal loop).
        // Only override Qt when the observed scan and virtual key have diverged.
        const auto heldKey = m_forwardedScans.key(scan);
        const auto previousScan = m_forwardedScans.value(vk, scan);
        if ((!key.isAutoRepeat() && heldKey && heldKey != vk) ||
            (key.isAutoRepeat() && !heldKey && previousScan != scan))
            m_current = Press{scan, vk, static_cast<quint32>(key.timestamp()), heldKey != 0};
        if (type == QEvent::KeyPress)
            m_forwardedScans.insert(vk, scan);
    }
    return false;
}

std::optional<bool> WindowShortcutInput::pressRepeat(const QKeyEvent& event) const {
    // Qt tracks virtual keys across layout changes. The Windows previous-state
    // flag describes the physical press even when the virtual key has changed.
    if (event.type() != QEvent::KeyRelease && m_current && m_current->matches(event))
        return m_current->repeat;
    return std::nullopt;
}

} // namespace snow_shot::platform::windows
