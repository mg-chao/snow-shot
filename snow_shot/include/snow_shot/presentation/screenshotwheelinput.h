#pragma once

#include "snow_draw_qt/snow_canvas_wheel_input.h"

#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <optional>

namespace snow_shot::presentation {

inline bool usesPreciseWheelDelta(const QWheelEvent& event) {
    return snow_canvas_wheel::usesPreciseDelta(event);
}

inline int pinnedWheelAngleDelta(const QWheelEvent& event) {
    const QPoint angle = event.angleDelta();
#ifdef Q_OS_WIN
    // Qt reports Alt+vertical mouse wheel on X. Shift+wheel can also be
    // delivered as horizontal scrolling. Keep pixel-based trackpad input on Y.
    if (event.pixelDelta().isNull() && angle.y() == 0 &&
        event.modifiers().testAnyFlags(Qt::AltModifier | Qt::ShiftModifier))
        return angle.x();
#endif
    return angle.y();
}

// The canvas library owns discrete adjustment thresholds and gesture boundaries.
using WheelStepAccumulator = snow_canvas_wheel::StepAccumulator;

inline int verticalWheelDelta(const QWheelEvent& event) {
    return usesPreciseWheelDelta(event) ? event.pixelDelta().y() : event.angleDelta().y();
}

struct WheelStepPolicy {
    enum class Mode { Additive, Ticks };
    Mode mode;
    double interval;

    static constexpr WheelStepPolicy ticks(double interval) {
        return {Mode::Ticks, interval};
    }
    static constexpr WheelStepPolicy additive(double interval) {
        return {Mode::Additive, interval};
    }

    // An unchanged boundary value can resolve a mixed selection. A rejected step cannot.
    [[nodiscard]] std::optional<double> next(double value, int steps, double minimum,
                                             double maximum) const {
        if (!steps || !std::isfinite(value) || interval <= 0 || minimum > maximum)
            return std::nullopt;
        // Resized annotations may exceed the creation range. The first inward notch
        // returns to the boundary and any remaining notches proceed from there.
        if (value < minimum || value > maximum) {
            if ((steps > 0 && value > maximum) || (steps < 0 && value < minimum))
                return std::nullopt;
            value = std::clamp(value, minimum, maximum);
            steps += steps > 0 ? -1 : 1;
            if (!steps)
                return value;
        }
        if (mode == Mode::Additive)
            return std::clamp(value + steps * interval, minimum, maximum);

        // Ticks are relative to zero, even for ranges such as 128..1000 ms.
        // Decimal scales such as 1.2 / 0.1 can land just below an integer.
        const double position = value / interval;
        double tick = std::round(position);
        if (!qFuzzyCompare(position, tick))
            tick = steps > 0 ? std::floor(position) : std::ceil(position);
        return std::clamp((tick + steps) * interval, minimum, maximum);
    }
};

inline constexpr auto opacityWheelStep = WheelStepPolicy::additive(5);

inline int wheelBackgroundPercent(int percent, int steps) {
    constexpr auto policy = WheelStepPolicy::ticks(10);
    return qRound(policy.next(percent, steps, 0, 100).value_or(percent));
}

} // namespace snow_shot::presentation
