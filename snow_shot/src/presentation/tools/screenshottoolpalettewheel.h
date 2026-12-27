// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/screenshotwheelinput.h"

#include <QHash>
#include <QPointer>
#include <QWidget>

#include <functional>
#include <memory>
#include <utility>

namespace snow_shot::presentation {

// One binding per interactive surface. Standalone controls receive wheels
// directly and groups can route an ongoing gesture to the hovered binding.
class PaletteWheelBinding final : public QObject {
  public:
    using Step = std::function<void(int)>;

    static PaletteWheelBinding* bind(QWidget* control, QObject* context, Step step,
                                     bool includeParent = false) {
        auto* binding = find(control);
        auto* target = includeParent ? control->parentWidget() : control;
        if (binding && binding->target() != target) {
            delete binding;
            binding = nullptr;
        }
        if (!binding)
            binding = new PaletteWheelBinding(control, target);
        binding->m_context = context;
        binding->m_step = std::make_shared<const Step>(std::move(step));
        binding->reset();
        return binding;
    }

    QWidget* target() const {
        return m_target;
    }

    // Called only while building or indexing a row, never to dispatch a wheel.
    static PaletteWheelBinding* find(const QWidget* target) {
        for (auto* child : target->children()) {
            if (auto* binding = dynamic_cast<PaletteWheelBinding*>(child))
                return binding;
        }
        return nullptr;
    }

    void reset() {
        m_steps.reset();
    }

    bool handle(QWheelEvent& event) {
        if (!m_context || !m_control->isEnabled() || !m_control->isVisible())
            return false;
        // Begin and end events can have zero movement.
        const int steps = m_steps.consume(event);
        if (!verticalWheelDelta(event))
            return false;
        event.accept();
        if (steps) {
            // Applying an edit may synchronously retire or rebind this editor.
            const auto step = m_step;
            (*step)(steps);
        }
        return true;
    }

  private:
    PaletteWheelBinding(QWidget* control, QWidget* target)
        : QObject(control), m_control(control), m_target(target) {
        control->installEventFilter(this);
        if (control != target)
            target->installEventFilter(this);
    }

    bool eventFilter(QObject* watched, QEvent* event) override {
        switch (event->type()) {
        case QEvent::Wheel: {
            auto& wheel = *static_cast<QWheelEvent*>(event);
            return watched == m_target && QRectF(m_target->rect()).contains(wheel.position()) &&
                   handle(wheel);
        }
        case QEvent::Hide:
        case QEvent::Leave:
        case QEvent::EnabledChange:
        case QEvent::ParentChange:
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonRelease:
            reset();
            break;
        default:
            break;
        }
        return false;
    }

    QWidget* const m_control;
    QWidget* const m_target;
    QPointer<QObject> m_context;
    std::shared_ptr<const Step> m_step;
    WheelStepAccumulator m_steps;
};

// A toolbar and each multi-row popup have independent gesture targets. Keep
// the index and its connections together as controls can outlive the router.
class PaletteWheelRouter final : public QObject {
  public:
    struct Hit {
        const QWidget* target;
        PaletteWheelBinding* binding;
    };

    void add(PaletteWheelBinding* binding) {
        const QWidget* target = binding->target();
        if (m_bindings.value(target) == binding)
            return;
        m_bindings.insert(target, binding);
        connect(binding, &QObject::destroyed, this, [this, target, binding] {
            if (m_bindings.value(target) == binding)
                m_bindings.remove(target);
        });
    }

    [[nodiscard]] Hit resolve(const QWidget* window, const QWidget* receiver,
                              const QWheelEvent& event) {
        const auto* target = targetAt(window, receiver, event);
        PaletteWheelBinding* binding = nullptr;
        for (auto* widget = target; widget; widget = widget->parentWidget()) {
            binding = m_bindings.value(widget);
            if (binding || widget->isWindow())
                break;
        }
        if (binding != m_active) {
            if (m_active)
                m_active->reset();
            m_active = binding;
        }
        return {target, binding};
    }

  private:
    // Qt can keep delivering a scroll gesture to its initial receiver after the
    // pointer crosses into another control. Preserve fractional local coordinates.
    static const QWidget* targetAt(const QWidget* window, const QWidget* receiver,
                                   const QWheelEvent& event) {
        if (!window->isVisible())
            return nullptr;
        const auto local = event.position();
        if (receiver && receiver->isVisible() && local.x() >= 0 && local.y() >= 0 &&
            local.x() < receiver->width() && local.y() < receiver->height()) {
            const auto* child = receiver->childAt(local);
            return child ? child : receiver;
        }
        const QPointF point = receiver ? receiver->mapTo(window, local)
                                       : window->mapFromGlobal(event.globalPosition());
        return window->childAt(point);
    }

    QHash<const QWidget*, PaletteWheelBinding*> m_bindings;
    QPointer<PaletteWheelBinding> m_active;
};

} // namespace snow_shot::presentation
