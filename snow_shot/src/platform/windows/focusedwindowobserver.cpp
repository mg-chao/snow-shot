#include "focusedwindowobserver_p.h"

#include "snow_shot/platform/focusedfullscreenwindow.h"

#include <QHash>

namespace snow_shot::platform {
namespace {

class WindowsFocusedWindowObserver final : public FocusedWindowObserver {
  public:
    explicit WindowsFocusedWindowObserver(windows::detail::FocusedWindowApi api) : m_api(api) {
        // Focus returning to Snow Shot must restore the user's shortcuts too.
        m_foregroundHook = install(EVENT_SYSTEM_FOREGROUND, 0);
    }

    ~WindowsFocusedWindowObserver() override {
        remove(m_geometryHook);
        remove(m_foregroundHook);
    }

    bool refreshTarget(bool trackGeometry) override {
        if (!m_foregroundHook)
            m_foregroundHook = install(EVENT_SYSTEM_FOREGROUND, 0);
        HWND window = trackGeometry ? m_api.foregroundWindow() : nullptr;
        DWORD process = 0;
        DWORD thread = window ? m_api.windowThreadProcessId(window, &process) : 0;
        const bool targetKnown = !window || (thread && process);
        if (!isExternalFocusedWindowProcess(process)) {
            window = nullptr;
            thread = 0;
        }

        // A global location hook would also receive caret and child-window traffic
        // from every other application. Reuse the hook across windows on one thread.
        m_window = window;
        if (m_thread != thread) {
            remove(m_geometryHook);
            m_thread = thread;
        }
        if (thread && !m_geometryHook)
            m_geometryHook = install(EVENT_OBJECT_LOCATIONCHANGE, thread);
        return m_foregroundHook && targetKnown && (!thread || m_geometryHook);
    }

  private:
    // Out-of-context hooks call back on the installing thread, without user data.
    static auto& observers() {
        static thread_local QHash<HWINEVENTHOOK, WindowsFocusedWindowObserver*> hooks;
        return hooks;
    }

    HWINEVENTHOOK install(DWORD event, DWORD thread) {
        const auto hook =
            m_api.setWinEventHook(event, event, nullptr, onEvent, 0, thread, WINEVENT_OUTOFCONTEXT);
        if (hook)
            observers().insert(hook, this);
        return hook;
    }

    void remove(HWINEVENTHOOK& hook) {
        if (hook) {
            observers().remove(hook);
            m_api.unhookWinEvent(hook);
            hook = nullptr;
        }
    }

    static void CALLBACK onEvent(HWINEVENTHOOK hook, DWORD event, HWND window, LONG object,
                                 LONG child, DWORD, DWORD) {
        if (object != OBJID_WINDOW || child != CHILDID_SELF)
            return;
        auto* self = observers().value(hook);
        if (!self)
            return;
        if (event == EVENT_SYSTEM_FOREGROUND) {
            emit self->foregroundChanged();
        } else if (event == EVENT_OBJECT_LOCATIONCHANGE && window == self->m_window) {
            emit self->geometryChanged();
        }
    }

    const windows::detail::FocusedWindowApi m_api;
    HWINEVENTHOOK m_foregroundHook = nullptr;
    HWINEVENTHOOK m_geometryHook = nullptr;
    HWND m_window = nullptr;
    DWORD m_thread = 0;
};

} // namespace

std::unique_ptr<FocusedWindowObserver> windows::detail::observeFocusedWindow(FocusedWindowApi api) {
    return std::make_unique<WindowsFocusedWindowObserver>(api);
}

std::unique_ptr<FocusedWindowObserver> createFocusedWindowObserver() {
    return windows::detail::observeFocusedWindow({});
}

} // namespace snow_shot::platform
