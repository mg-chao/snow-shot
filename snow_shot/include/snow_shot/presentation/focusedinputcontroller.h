// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/platform/focusedfullscreenwindow.h"
#include "snow_shot/platform/focusedwindowmonitor.h"

#include <QList>
#include <atomic>
#include <functional>
#include <memory>

namespace snow_shot::presentation {
enum class GlobalShortcutAction;

// One update per input transition. A settings edit can change both the bindings
// and the focus policy that decides which of them should be registered.
struct GlobalInputUpdate {
    QList<GlobalShortcutAction> shortcutActions;
    bool shortcutEligibilityChanged = false;
    bool mouseBindingsChanged = false;
    bool mouseSuppressionChanged = false;

    [[nodiscard]] bool empty() const {
        return shortcutActions.isEmpty() && !shortcutEligibilityChanged && !mouseBindingsChanged &&
               !mouseSuppressionChanged;
    }
};

// Owns automatic suppression only. Manual gates, shortcut exceptions and active
// gestures remain the responsibility of their respective input managers.
class FocusedInputController final : public QObject {
    Q_OBJECT
  public:
    explicit FocusedInputController(
        platform::FocusedWindowMonitor& monitor,
        platform::FocusedWindowMatcher matcher = platform::createFocusedWindowMatcher());
    void initialize();
    void refresh();
    [[nodiscard]] bool shortcutsSuppressed() const {
        return m_suppressed.shortcuts;
    }
    [[nodiscard]] bool mouseSuppressed() const {
        return m_suppressed.mouse;
    }
    // Reports whether focus is stable. The shortcut manager decides which
    // action, if any, owns the binding under the resulting suppression state.
    [[nodiscard]] bool refreshShortcutFocus();
    [[nodiscard]] bool allowsMouseActivation();

    // Native hooks cannot call Qt or wait for the GUI thread. Even an older copy of
    // their configuration must see a focus change before claiming a new press.
    [[nodiscard]] std::shared_ptr<const std::atomic_bool> mouseBlocked() const {
        return m_mouseBlocked;
    }

  signals:
    void inputsChanged(const snow_shot::presentation::GlobalInputUpdate& update);
    void shortcutSuppressionChanged(bool suppressed);
    void mouseSuppressionChanged(bool suppressed);

  private:
    struct Scope {
        bool shortcuts = false;
        bool mouse = false;
    };
    void loadRules();
    void publish(Scope next, GlobalInputUpdate update, bool pending = false);
    [[nodiscard]] bool sample(GlobalInputUpdate update = {});

    platform::FocusedWindowWatch m_watch;
    platform::FocusedWindowMatcher m_matcher;
    platform::FocusedWindowRules m_rules;
    Scope m_scope;
    Scope m_suppressed;
    std::shared_ptr<std::atomic_bool> m_mouseBlocked = std::make_shared<std::atomic_bool>(false);
    bool m_initialized = false;
};

// Managers with a focus controller receive settings and focus changes together.
// Standalone managers subscribe to the same settings batches without a window watch.
QMetaObject::Connection observeGlobalInputs(FocusedInputController* focus, QObject* receiver,
                                            std::function<void(const GlobalInputUpdate&)> apply);

} // namespace snow_shot::presentation
