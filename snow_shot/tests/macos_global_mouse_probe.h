// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "../src/platform/macos/globalmousebackend_p.h"

#include <ApplicationServices/ApplicationServices.h>
#include <atomic>
#include <chrono>
#include <deque>
#include <unistd.h>
#include <vector>

namespace mac_mouse_test {

// Install the receiver first. Snow Shot's head-inserted filters see the tagged events before
// this receiver consumes them. Leave all real user input alone, including during failed tests.
class Probe final {
  public:
    using Clock = std::chrono::steady_clock;
    using Api = snow_shot::presentation::detail::MacGlobalMouseApi;
    static bool permitted() {
        return CGPreflightListenEventAccess() && AXIsProcessTrusted() &&
               CGPreflightPostEventAccess();
    }

    static constexpr CGEventMask receiverMask =
        CGEventMaskBit(kCGEventMouseMoved) | CGEventMaskBit(kCGEventLeftMouseDown) |
        CGEventMaskBit(kCGEventLeftMouseDragged) | CGEventMaskBit(kCGEventLeftMouseUp) |
        CGEventMaskBit(kCGEventScrollWheel) | CGEventMaskBit(kCGEventKeyDown) |
        CGEventMaskBit(kCGEventKeyUp);

    // Query the system independently of the enable/disable requests made by the backend.
    static std::optional<CGEventMask> activeMask() {
        uint32_t count = 0;
        if (CGGetEventTapList(0, nullptr, &count) != kCGErrorSuccess)
            return std::nullopt;
        std::vector<CGEventTapInformation> list(count + 8);
        if (CGGetEventTapList(static_cast<uint32_t>(list.size()), list.data(), &count) !=
                kCGErrorSuccess ||
            count > list.size())
            return std::nullopt;
        CGEventMask mask = 0;
        for (const auto& tap : list) {
            if (tap.enabled && tap.tappingProcess == getpid() && tap.processBeingTapped == 0 &&
                tap.options == kCGEventTapOptionDefault && tap.eventsOfInterest != receiverMask)
                mask |= tap.eventsOfInterest;
        }
        return mask;
    }

    bool install() {
        receiver = CGEventTapCreate(kCGSessionEventTap, kCGHeadInsertEventTap,
                                    kCGEventTapOptionDefault, receiverMask, receive, this);
        if (!receiver)
            return false;
        auto* source = CFMachPortCreateRunLoopSource(nullptr, receiver, 0);
        if (!source)
            return false;
        CFRunLoopAddSource(CFRunLoopGetCurrent(), source, kCFRunLoopDefaultMode);
        CFRelease(source);
        return post(kCGEventMouseMoved) && waitFor(1);
    }

    ~Probe() {
        if (receiver) {
            CFMachPortInvalidate(receiver);
            CFRelease(receiver);
        }
    }

    Api api() {
        auto native = snow_shot::presentation::detail::nativeMacGlobalMouseApi();
        native.createTap = [this, create = native.createTap](
                               CGEventMask mask, CGEventTapCallBack callback, void* context) {
            auto& entry = filters.emplace_back(*this, callback, context);
            return create(mask, filter, &entry);
        };
        return native;
    }

    bool post(CGEventType type, CGEventFlags flags = 0) {
        if (!receiver || !CGEventTapIsEnabled(receiver))
            return false;
        auto event = CGEventCreate(nullptr);
        if (!event)
            return false;
        CGEventSetType(event, type);
        CGEventSetFlags(event, flags);
        CGEventSetIntegerValueField(event, kCGEventSourceUserData, tag());
        if (type == kCGEventKeyDown || type == kCGEventKeyUp)
            CGEventSetIntegerValueField(event, kCGKeyboardEventKeycode, 53);
        sent = Clock::now();
        CGEventPost(kCGSessionEventTap, event);
        CFRelease(event);
        return true;
    }

    bool waitFor(int count) const {
        const auto deadline = Clock::now() + std::chrono::seconds(2);
        while (received < count && Clock::now() < deadline)
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, true);
        return received == count;
    }

    std::atomic_int callbacks{0};
    int received = 0;
    int moves = 0;
    int scrolls = 0;
    CGEventFlags scrollFlags = 0;
    std::atomic_int pointerCallbacks{0};
    CGEventType lastType = kCGEventNull;
    CGEventFlags lastFlags = 0;
    Clock::time_point sent, delivered;

  private:
    struct Filter {
        Probe& owner;
        CGEventTapCallBack callback;
        void* context;
    };
    std::deque<Filter> filters;
    CFMachPortRef receiver = nullptr;
    int64_t tag() const {
        return 0x534E4F5700000000LL | getpid();
    }
    static CGEventRef filter(CGEventTapProxy proxy, CGEventType type, CGEventRef event,
                             void* data) {
        auto& entry = *static_cast<Filter*>(data);
        if (type != kCGEventTapDisabledByTimeout && type != kCGEventTapDisabledByUserInput) {
            if (!event ||
                CGEventGetIntegerValueField(event, kCGEventSourceUserData) != entry.owner.tag())
                return event;
            ++entry.owner.callbacks;
            if (type == kCGEventMouseMoved || type == kCGEventLeftMouseDragged ||
                type == kCGEventScrollWheel)
                ++entry.owner.pointerCallbacks;
        }
        return entry.callback(proxy, type, event, entry.context);
    }
    static CGEventRef receive(CGEventTapProxy, CGEventType type, CGEventRef event, void* data) {
        auto& p = *static_cast<Probe*>(data);
        if (!event || CGEventGetIntegerValueField(event, kCGEventSourceUserData) != p.tag())
            return event;
        p.delivered = Clock::now();
        ++p.received;
        p.lastType = type;
        p.lastFlags = CGEventGetFlags(event);
        if (type == kCGEventMouseMoved)
            ++p.moves;
        if (type == kCGEventScrollWheel) {
            p.scrollFlags = p.lastFlags;
            ++p.scrolls;
        }
        return nullptr;
    }
};
} // namespace mac_mouse_test
