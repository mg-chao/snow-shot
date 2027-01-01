#ifndef SNOW_SHOT_PLATFORM_MACOS_GLOBALMOUSEBACKEND_P_H
#define SNOW_SHOT_PLATFORM_MACOS_GLOBALMOUSEBACKEND_P_H

#include "snow_shot/presentation/globalmousemanager.h"
#include <CoreGraphics/CoreGraphics.h>

namespace snow_shot::presentation::detail {

// A coherent snapshot from one CoreGraphics input-state domain.
struct MacGlobalMouseInputState {
    Qt::MouseButtons buttons;
    CGEventFlags modifierFlags = 0;
    bool escapeDown = false;
};

// Native calls are injectable so lifecycle tests never install a system hook
// or request TCC access. Event translation is tested with private CGEvents.
struct MacGlobalMouseApi {
    std::function<bool()> listenAccess;
    std::function<bool()> accessibilityAccess;
    std::function<CFMachPortRef(CGEventMask, CGEventTapCallBack, void*)> createTap;
    std::function<void(CFMachPortRef, bool)> enableTap;
    std::function<bool(CFMachPortRef)> tapEnabled;
    std::function<MacGlobalMouseInputState()> inputState;
    std::function<std::optional<QPointF>()> cursor;
    std::function<void()> requestAccess;
    std::function<void(bool)> openSettings;
    std::function<bool()> sessionActive;
};

// Native button n occupies bit n. Qt defines names through bit 26 and a full
// 32-bit MouseButtonMask. Upper bits are for balancing presses, never for binding.
inline constexpr unsigned macMouseButtonCount = 32;

// Each stream can be subscribed to or interrupted independently. Button state
// comes from the gate, while the pointer stream orders releases with motion.
struct MacMouseStreams {
    bool buttons = false;
    bool pointer = false;
    bool keyboard = false;
    [[nodiscard]] bool any() const {
        return buttons || pointer || keyboard;
    }
    friend bool operator==(const MacMouseStreams&, const MacMouseStreams&) = default;
};

class MacGlobalMouseInput {
  public:
    // The button tap always records physical state. During tracking the pointer
    // tap recognizes the same transitions in order with movement on its port.
    enum class ButtonDelivery { Direct, Ordered };
    void recordButton(CGEventType type, CGEventRef event);

    [[nodiscard]] MacMouseStreams subscriptions(bool hasBindings) const;
    [[nodiscard]] GlobalMouseModifiers maskedModifiers() const;
    [[nodiscard]] bool active() const {
        return gesture.active();
    }
    // Mutates an event only after the session input establishes gesture ownership.
    // Source process and state identifiers describe provenance, not user intent.
    [[nodiscard]] GlobalMouseInputResult handle(CGEventType type, CGEventRef event,
                                                const GlobalMouseConfiguration& configuration,
                                                ButtonDelivery delivery = ButtonDelivery::Direct);
    [[nodiscard]] GlobalMouseInputResult beginPreview(settings::SettingsGlobalMouseAction action,
                                                      const QPointF& position);
    [[nodiscard]] GlobalMouseInputResult finishPreview(const QPointF& position);
    [[nodiscard]] std::optional<GlobalMouseDragEvent> interrupt();
    void cancel(quint64 id) {
        gesture.cancel(id);
    }
    // An unsuccessful claim was never visible to the UI or to Quartz.
    void rejectBegin() {
        gesture.reset();
        maskedFlags = 0;
    }
    void resynchronize(const MacGlobalMouseInputState& state, MacMouseStreams interrupted);
    void reset();

  private:
    GlobalMouseGesture gesture;
    Qt::MouseButtons heldButtons;
    CGEventFlags maskedFlags = 0;
    bool escapeConsumed = false;
    QPointF lastPosition;

    [[nodiscard]] GlobalMouseInputResult keyboard(CGEventType type, CGEventRef event,
                                                  CGEventFlags flags);
    [[nodiscard]] GlobalMouseInputResult pointer(CGEventType type, CGEventRef event,
                                                 CGEventFlags flags);
    [[nodiscard]] GlobalMouseInputResult button(CGEventType type, CGEventRef event,
                                                CGEventFlags flags,
                                                const GlobalMouseConfiguration& configuration,
                                                ButtonDelivery delivery);
    void updatePosition(CGEventRef event);
    void stripActivationFlags(CGEventRef event, CGEventFlags flags) const;
};

[[nodiscard]] MacGlobalMouseApi nativeMacGlobalMouseApi();
[[nodiscard]] std::unique_ptr<GlobalMouseBackend>
createMacGlobalMouseBackend(MacGlobalMouseApi api);
} // namespace snow_shot::presentation::detail

namespace snow_shot::presentation {
[[nodiscard]] std::unique_ptr<GlobalMouseBackend> createMacOSGlobalMouseBackend();
}
#endif
