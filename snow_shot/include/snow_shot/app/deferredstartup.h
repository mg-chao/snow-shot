// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QObject>
#include <QPointer>
#include <QTimer>

#include <deque>
#include <functional>
#include <memory>
#include <utility>

namespace snow_shot::app {

// Own the finite work deferred until the first requested file or capture has presented. Each step
// observes current admission, including a pause acquired reentrantly by the preceding step.
// The composition root owns services and decides availability; this owner only retains work.
// All calls are on the context's thread. Step and admission callbacks must not throw.
class DeferredStartup final {
  public:
    using Action = std::function<void()>;
    using Steps = std::deque<Action>;

    DeferredStartup(
        QObject& context, std::function<bool()> available,
        std::function<bool()> idle = [] { return true; })
        : m_state(std::make_shared<State>()) {
        m_state->context = &context;
        m_state->available = std::move(available);
        m_state->idle = std::move(idle);
    }
    DeferredStartup(const DeferredStartup&) = delete;
    DeferredStartup& operator=(const DeferredStartup&) = delete;
    ~DeferredStartup() {
        stop();
    }

    // The first presentation continuation may complete more than once; work is still admitted once.
    void start(Steps afterPresentation, Steps whenIdle = {}) {
        const auto state = m_state;
        if (state->started || state->stopped)
            return;
        state->started = true;
        state->afterPresentation = std::move(afterPresentation);
        state->whenIdle = std::move(whenIdle);
        schedule(state);
    }

    // Restoration retries only the next unconsumed step, never a completed native operation.
    void resume() {
        schedule(m_state);
    }
    void stop() {
        m_state->stopped = true;
        m_state->afterPresentation.clear();
        m_state->whenIdle.clear();
        m_state->available = {};
        m_state->idle = {};
    }

  private:
    struct State {
        QPointer<QObject> context;
        std::function<bool()> available;
        std::function<bool()> idle;
        Steps afterPresentation;
        Steps whenIdle;
        bool started = false;
        bool stopped = false;
        bool scheduled = false;
        bool executing = false;
    };

    static void schedule(const std::shared_ptr<State>& state) {
        if (!state->started || state->stopped || state->scheduled || state->executing ||
            !state->context || (state->afterPresentation.empty() && state->whenIdle.empty()))
            return;
        state->scheduled = true;
        QTimer::singleShot(0, state->context, [weak = std::weak_ptr<State>(state)] {
            const auto pending = weak.lock();
            if (!pending)
                return;
            pending->scheduled = false;
            if (pending->stopped || !pending->context)
                return;
            pending->executing = true;
            // An admission callback may destroy the owner and clear both predicates.
            const auto admitted = [&pending](std::function<bool()> check) {
                return check() && !pending->stopped && pending->context;
            };
            const bool needsIdle = pending->afterPresentation.empty();
            if (!admitted(pending->available) || (needsIdle && !admitted(pending->idle))) {
                pending->executing = false;
                return;
            }
            auto& steps = needsIdle ? pending->whenIdle : pending->afterPresentation;
            auto step = std::move(steps.front());
            steps.pop_front();
            if (step)
                step();
            // The step may destroy its controller or this owner. Shared state carries only
            // cancellation and remaining work; no member access follows that callback.
            pending->executing = false;
            schedule(pending);
        });
    }

    std::shared_ptr<State> m_state;
};

} // namespace snow_shot::app
