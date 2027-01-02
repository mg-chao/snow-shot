// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QObject>
#include <QPointer>
#include <QTimer>

#include <functional>
#include <memory>
#include <optional>
#include <utility>

// Retain only presentation intent, never captured pixels or worker reservations.
// The controller closes this admission together with capture admission, before notifying
// observers. Each step rechecks suspension at dispatch; resume retries only pending work.
// All calls and non-throwing actions execute on the context's thread.
class ScreenshotDeferredPresentation final {
  public:
    using Action = std::function<void()>;
    enum class Restore { Automatic, ActiveGroup };
    struct Actions {
        Action prewarmCapture;
        Action prewarmPin;
        Action restorePins;
    };
    ScreenshotDeferredPresentation(QObject& context, Actions actions,
                                   std::function<bool()> idle = {})
        : m_state(std::make_shared<State>()) {
        m_state->context = &context;
        m_state->idle = std::move(idle);
        m_state->actions = std::move(actions);
    }
    ScreenshotDeferredPresentation(const ScreenshotDeferredPresentation&) = delete;
    ScreenshotDeferredPresentation& operator=(const ScreenshotDeferredPresentation&) = delete;
    ~ScreenshotDeferredPresentation() {
        stop();
    }
    void requestPrewarm() {
        if (m_state->stopped)
            return;
        m_state->prewarmCapture = true;
        m_state->prewarmPin = true;
        schedule(m_state);
    }
    // Both requests read the current group at dispatch. A group switch closes the old
    // windows immediately, so a coalesced automatic restore must never delay the switch.
    void requestRestore(Restore reason) {
        if (m_state->stopped)
            return;
        if (m_state->restore != Restore::ActiveGroup)
            m_state->restore = reason;
        schedule(m_state);
    }
    void setSuspended(bool suspended) {
        m_state->suspended = suspended;
        if (!suspended)
            schedule(m_state);
    }
    void resume() {
        schedule(m_state);
    }
    void stop() {
        m_state->stopped = true;
        m_state->actions = {};
    }

  private:
    struct State {
        QPointer<QObject> context;
        std::function<bool()> idle;
        Actions actions;
        bool prewarmCapture = false;
        bool prewarmPin = false;
        std::optional<Restore> restore;
        bool suspended = false;
        bool stopped = false;
        bool scheduled = false;
        bool executing = false;

        bool pending() const {
            return prewarmCapture || prewarmPin || restore.has_value();
        }

        Action takeNext() {
            if (restore != Restore::ActiveGroup) {
                if (std::exchange(prewarmCapture, false))
                    return actions.prewarmCapture;
                if (std::exchange(prewarmPin, false))
                    return actions.prewarmPin;
            }
            restore.reset();
            return actions.restorePins;
        }
    };
    static void schedule(const std::shared_ptr<State>& state) {
        if (state->stopped || state->suspended || state->scheduled || state->executing ||
            !state->context || !state->pending())
            return;
        state->scheduled = true;
        QTimer::singleShot(0, state->context, [weak = std::weak_ptr<State>(state)] {
            const auto current = weak.lock();
            if (!current)
                return;
            current->scheduled = false;
            if (current->stopped || current->suspended || !current->context)
                return;
            if (current->restore != Restore::ActiveGroup && current->idle && !current->idle())
                return;
            current->executing = true;
            const auto action = current->takeNext();
            if (action)
                action();
            // The callback can destroy the controller or this owner, suspend it, or
            // process nested events. No owner access follows external code.
            current->executing = false;
            schedule(current);
        });
    }
    std::shared_ptr<State> m_state;
};
