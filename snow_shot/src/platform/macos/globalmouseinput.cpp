#include "globalmousebackend_p.h"

#include <IOKit/hidsystem/IOLLEvent.h>
#include <cmath>
#include <limits>
#include <utility>

namespace snow_shot::presentation::detail {
namespace {
constexpr CGEventFlags activationFlags = kCGEventFlagMaskCommand | kCGEventFlagMaskControl |
                                         kCGEventFlagMaskAlternate | kCGEventFlagMaskShift;
CGEventFlags nativeModifierMask(CGEventFlags flags) {
    // Remove the device-specific left/right bits as well as the aggregate flags.
    // Otherwise applications inspecting NSEvent's raw flags can still see the chord.
    if (flags & kCGEventFlagMaskCommand)
        flags |= NX_DEVICELCMDKEYMASK | NX_DEVICERCMDKEYMASK;
    if (flags & kCGEventFlagMaskControl)
        flags |= NX_DEVICELCTLKEYMASK | NX_DEVICERCTLKEYMASK;
    if (flags & kCGEventFlagMaskAlternate)
        flags |= NX_DEVICELALTKEYMASK | NX_DEVICERALTKEYMASK;
    if (flags & kCGEventFlagMaskShift)
        flags |= NX_DEVICELSHIFTKEYMASK | NX_DEVICERSHIFTKEYMASK;
    return flags;
}
bool isPress(CGEventType type) {
    return type == kCGEventLeftMouseDown || type == kCGEventRightMouseDown ||
           type == kCGEventOtherMouseDown;
}

Qt::MouseButton buttonForEvent(CGEventType type, CGEventRef event) {
    if (type == kCGEventLeftMouseDown || type == kCGEventLeftMouseUp ||
        type == kCGEventLeftMouseDragged)
        return Qt::LeftButton;
    if (type == kCGEventRightMouseDown || type == kCGEventRightMouseUp ||
        type == kCGEventRightMouseDragged)
        return Qt::RightButton;
    if (type != kCGEventOtherMouseDown && type != kCGEventOtherMouseUp &&
        type != kCGEventOtherMouseDragged)
        return Qt::NoButton;
    const auto button = CGEventGetIntegerValueField(event, kCGMouseEventButtonNumber);
    // Preserve ownership even for auxiliary buttons with no configurable action.
    if (button >= 2 && button < macMouseButtonCount)
        return static_cast<Qt::MouseButton>(quint32{1} << static_cast<unsigned>(button));
    return Qt::NoButton;
}
GlobalMouseModifiers modifiersForFlags(CGEventFlags flags) {
    GlobalMouseModifiers result;
    if (flags & kCGEventFlagMaskCommand)
        result |= GlobalMouseModifier::Command;
    if (flags & kCGEventFlagMaskControl)
        result |= GlobalMouseModifier::Control;
    if (flags & kCGEventFlagMaskAlternate)
        result |= GlobalMouseModifier::Alt;
    if (flags & kCGEventFlagMaskShift)
        result |= GlobalMouseModifier::Shift;
    return result;
}
} // namespace

MacMouseStreams MacGlobalMouseInput::subscriptions(bool hasBindings) const {
    const bool pointer = gesture.needsMouseInput();
    const bool keyboard = gesture.pending() || escapeConsumed || maskedFlags != 0;
    return {hasBindings || pointer || keyboard, pointer, keyboard};
}

GlobalMouseModifiers MacGlobalMouseInput::maskedModifiers() const {
    return modifiersForFlags(maskedFlags);
}

void MacGlobalMouseInput::updatePosition(CGEventRef event) {
    // Quartz session coordinates are global desktop points, including negative origins.
    const CGPoint point = CGEventGetLocation(event);
    constexpr auto limit = std::numeric_limits<int>::max() - 1.0;
    if (std::abs(point.x) <= limit && std::abs(point.y) <= limit)
        lastPosition = QPointF(point.x, point.y);
}

void MacGlobalMouseInput::stripActivationFlags(CGEventRef event, CGEventFlags flags) const {
    if (maskedFlags)
        CGEventSetFlags(event, flags & ~nativeModifierMask(maskedFlags));
}

GlobalMouseInputResult MacGlobalMouseInput::keyboard(CGEventType type, CGEventRef event,
                                                     CGEventFlags flags) {
    // Preserve the actual left/right key transitions. Never manufacture a release.
    if (type == kCGEventFlagsChanged)
        return {};
    if (CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode) == 53) {
        if (type == kCGEventKeyUp && std::exchange(escapeConsumed, false))
            return {.consumed = true};
        if (type == kCGEventKeyDown) {
            if (escapeConsumed)
                return {.consumed = true};
            // A repeat can be the first Escape we see after enabling the keyboard
            // tap. Its original press and matching release belong to the foreground.
            if (!CGEventGetIntegerValueField(event, kCGKeyboardEventAutorepeat)) {
                auto result = gesture.handle({GlobalMouseInput::Kind::Cancel, lastPosition}, {});
                if (result.consumed) {
                    escapeConsumed = true;
                    return result;
                }
            }
        }
    }
    stripActivationFlags(event, flags);
    return {};
}

GlobalMouseInputResult MacGlobalMouseInput::pointer(CGEventType type, CGEventRef event,
                                                    CGEventFlags flags) {
    // A disabled tap may still have a queued event. Pending UI work or a held
    // activation key alone must never change mouse flags after the last release.
    if (!gesture.needsMouseInput())
        return {};
    if (type == kCGEventScrollWheel) {
        stripActivationFlags(event, flags);
        return {};
    }
    if (type != kCGEventMouseMoved) {
        const auto button = buttonForEvent(type, event);
        if (button == Qt::NoButton)
            return {};
        // The foreground application never saw a claimed press. A Qt preview,
        // however, must keep its original drag and release.
        if (gesture.ownsButton(button))
            CGEventSetType(event, kCGEventMouseMoved);
    }
    stripActivationFlags(event, flags);
    if (!gesture.active())
        return {};
    updatePosition(event);
    return gesture.handle({GlobalMouseInput::Kind::Move, lastPosition}, {});
}

void MacGlobalMouseInput::recordButton(CGEventType type, CGEventRef event) {
    heldButtons.setFlag(buttonForEvent(type, event), isPress(type));
}

GlobalMouseInputResult MacGlobalMouseInput::button(CGEventType type, CGEventRef event,
                                                   CGEventFlags flags,
                                                   const GlobalMouseConfiguration& configuration,
                                                   ButtonDelivery delivery) {
    const auto button = buttonForEvent(type, event);
    if (button == Qt::NoButton)
        return {};
    const bool press = isPress(type);
    const auto previous = heldButtons;
    if (delivery == ButtonDelivery::Direct) {
        heldButtons.setFlag(button, press);
        if (press && previous.testFlag(button))
            return {.consumed = gesture.ownsButton(button)};
        if (!gesture.needsMouseInput() && (!press || !(flags & activationFlags)))
            return {};
    } else if (!gesture.needsMouseInput()) {
        // A transition queued before disarming cannot initiate a new gesture.
        return {};
    }
    updatePosition(event);
    auto result =
        gesture.handle({press ? GlobalMouseInput::Kind::Press : GlobalMouseInput::Kind::Release,
                        lastPosition, button, modifiersForFlags(flags), false, previous},
                       configuration);
    if (result.event && result.event->kind == GlobalMouseDragEvent::Kind::Begin)
        maskedFlags = flags & activationFlags;
    return result;
}

GlobalMouseInputResult MacGlobalMouseInput::handle(CGEventType type, CGEventRef event,
                                                   const GlobalMouseConfiguration& configuration,
                                                   ButtonDelivery delivery) {
    if (!event)
        return {};
    // Only retain modifiers still present on the session event. Once retired,
    // later independent presses must remain visible while capture is pending.
    const auto flags = CGEventGetFlags(event);
    maskedFlags &= flags;
    switch (type) {
    case kCGEventFlagsChanged:
    case kCGEventKeyDown:
    case kCGEventKeyUp:
        return keyboard(type, event, flags);
    case kCGEventMouseMoved:
    case kCGEventLeftMouseDragged:
    case kCGEventRightMouseDragged:
    case kCGEventOtherMouseDragged:
    case kCGEventScrollWheel:
        return pointer(type, event, flags);
    case kCGEventLeftMouseDown:
    case kCGEventRightMouseDown:
    case kCGEventOtherMouseDown:
    case kCGEventLeftMouseUp:
    case kCGEventRightMouseUp:
    case kCGEventOtherMouseUp:
        return button(type, event, flags, configuration, delivery);
    default:
        return {};
    }
}

GlobalMouseInputResult MacGlobalMouseInput::beginPreview(settings::SettingsGlobalMouseAction action,
                                                         const QPointF& position) {
    auto result = gesture.beginButtonDrag(action, position);
    if (result.event) {
        heldButtons |= Qt::LeftButton;
        lastPosition = position;
    }
    return result;
}

GlobalMouseInputResult MacGlobalMouseInput::finishPreview(const QPointF& position) {
    heldButtons.setFlag(Qt::LeftButton, false);
    lastPosition = position;
    return gesture.handle({GlobalMouseInput::Kind::Release, position, Qt::LeftButton}, {});
}

std::optional<GlobalMouseDragEvent> MacGlobalMouseInput::interrupt() {
    return gesture.handle({GlobalMouseInput::Kind::Cancel, lastPosition}, {}).event;
}
void MacGlobalMouseInput::resynchronize(const MacGlobalMouseInputState& state,
                                        MacMouseStreams interrupted) {
    // A session snapshot can be ahead of queued events on another port. Only
    // the stream that lost delivery may retire an owned press from the snapshot.
    if (interrupted.pointer) {
        for (unsigned i = 0; i < macMouseButtonCount; ++i) {
            const auto button = static_cast<Qt::MouseButton>(quint32{1} << i);
            if (gesture.ownsButton(button) && !state.buttons.testFlag(button))
                static_cast<void>(
                    gesture.handle({GlobalMouseInput::Kind::Release, lastPosition, button}, {}));
        }
    }
    if (interrupted.buttons || interrupted.pointer)
        heldButtons = state.buttons;
    if (interrupted.keyboard)
        escapeConsumed = escapeConsumed && state.escapeDown;
    // All three streams carry modifier flags. No modifier transition is swallowed.
    maskedFlags &= state.modifierFlags;
}
void MacGlobalMouseInput::reset() {
    gesture.reset();
    heldButtons = {};
    maskedFlags = 0;
    escapeConsumed = false;
    lastPosition = {};
}
} // namespace snow_shot::presentation::detail
