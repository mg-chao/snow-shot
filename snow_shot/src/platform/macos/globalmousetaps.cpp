// SPDX-License-Identifier: GPL-3.0-or-later
#include "globalmousetaps_p.h"

#include <utility>

namespace snow_shot::presentation::detail {
namespace {
constexpr CGEventMask buttonEvents =
    CGEventMaskBit(kCGEventLeftMouseDown) | CGEventMaskBit(kCGEventLeftMouseUp) |
    CGEventMaskBit(kCGEventRightMouseDown) | CGEventMaskBit(kCGEventRightMouseUp) |
    CGEventMaskBit(kCGEventOtherMouseDown) | CGEventMaskBit(kCGEventOtherMouseUp);
constexpr CGEventMask pointerEvents =
    CGEventMaskBit(kCGEventLeftMouseDragged) | CGEventMaskBit(kCGEventRightMouseDragged) |
    CGEventMaskBit(kCGEventOtherMouseDragged) | CGEventMaskBit(kCGEventMouseMoved) |
    CGEventMaskBit(kCGEventScrollWheel);
constexpr CGEventMask keyboardEvents = CGEventMaskBit(kCGEventFlagsChanged) |
                                       CGEventMaskBit(kCGEventKeyDown) |
                                       CGEventMaskBit(kCGEventKeyUp);

} // namespace

MacGlobalMouseTapSet::MacGlobalMouseTapSet(const MacGlobalMouseApi& api, Handler handler)
    : api(api), handle(std::move(handler)) {}

MacGlobalMouseTapSet::Tap::Tap(MacGlobalMouseTapSet& owner, Source source)
    : owner(owner), source(source) {}

MacGlobalMouseTapSet::Tap::~Tap() {
    close();
}

CGEventRef MacGlobalMouseTapSet::Tap::callback(CGEventTapProxy, CGEventType type, CGEventRef event,
                                               void* context) {
    auto& tap = *static_cast<Tap*>(context);
    if (!tap.enabled)
        return event;
    return tap.owner.handle(tap.source, type, event);
}

bool MacGlobalMouseTapSet::Tap::open(CGEventMask mask, bool wanted) {
    port = owner.api.createTap(mask, callback, this);
    if (!port)
        return false;
    // Quartz creates taps enabled. Disarm high-volume sources before attaching them.
    owner.api.enableTap(port, wanted);
    enabled = owner.api.tapEnabled(port);
    if (enabled != wanted) {
        close();
        return false;
    }
    runLoopSource = CFMachPortCreateRunLoopSource(nullptr, port, 0);
    if (!runLoopSource) {
        close();
        return false;
    }
    CFRunLoopAddSource(CFRunLoopGetCurrent(), runLoopSource, kCFRunLoopCommonModes);
    return true;
}

void MacGlobalMouseTapSet::Tap::close() {
    if (runLoopSource) {
        CFRunLoopSourceInvalidate(runLoopSource);
        CFRelease(runLoopSource);
        runLoopSource = nullptr;
    }
    if (port) {
        if (enabled && CFMachPortIsValid(port))
            owner.api.enableTap(port, false);
        CFMachPortInvalidate(port);
        CFRelease(port);
        port = nullptr;
    }
    enabled = false;
}

bool MacGlobalMouseTapSet::Tap::intact() const {
    return port && CFMachPortIsValid(port) && owner.api.tapEnabled(port) == enabled;
}

bool MacGlobalMouseTapSet::Tap::setEnabled(bool wanted) {
    if (!port || !CFMachPortIsValid(port))
        return false;
    if (enabled == wanted && owner.api.tapEnabled(port) == wanted)
        return true;
    owner.api.enableTap(port, wanted);
    enabled = owner.api.tapEnabled(port);
    return enabled == wanted;
}

bool MacGlobalMouseTapSet::installed() const {
    return buttons.installed() && pointer.installed() && keyboard.installed();
}

MacMouseStreams MacGlobalMouseTapSet::interruptions(std::optional<Source> reported) const {
    // Inspect before repairing any ports. A disabled notification reports a gap
    // even if Quartz already shows the tap as enabled again.
    return {reported == Source::Buttons || !buttons.intact(),
            reported == Source::Pointer || !pointer.intact(),
            reported == Source::Keyboard || !keyboard.intact()};
}

bool MacGlobalMouseTapSet::install(MacMouseStreams initial) {
    // The keyboard filter has a disjoint mask. Keep it live across repairs
    // so an owned Escape release cannot slip through a failed installation.
    if (!keyboard.installed() && !keyboard.open(keyboardEvents, initial.keyboard))
        return false;
    if (!pointer.installed()) {
        if (!pointer.open(pointerEvents | buttonEvents, initial.pointer))
            return false;
        // Quartz inserts at the head. The button tap must precede the pointer
        // tap to arm tracking before the first drag, even after a repair.
        buttons.close();
    }
    return buttons.installed() || buttons.open(buttonEvents, true);
}

bool MacGlobalMouseTapSet::apply(MacMouseStreams requested) {
    if (!requested.buttons) {
        close();
        return true;
    }
    // Only called for a subscription change or explicit recovery. Check even
    // unchanged ports before the initial press can be swallowed.
    return pointer.setEnabled(requested.pointer) && keyboard.setEnabled(requested.keyboard) &&
           buttons.setEnabled(true);
}

void MacGlobalMouseTapSet::retain(MacMouseStreams remaining) {
    if (!remaining.buttons) {
        close();
        return;
    }
    // A failed enable can leave a valid but disabled port. Only retain taps
    // still delivering releases so the retry resamples every interrupted stream.
    if (!remaining.pointer || !pointer.receiving())
        pointer.close();
    if (!remaining.keyboard || !keyboard.receiving())
        keyboard.close();
    if (!buttons.receiving())
        buttons.close();
}

void MacGlobalMouseTapSet::close() {
    pointer.close();
    buttons.close();
    keyboard.close();
}

} // namespace snow_shot::presentation::detail
