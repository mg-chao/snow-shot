#include "macos_global_mouse_probe.h"

#include <IOKit/hidsystem/IOLLEvent.h>
#include <QApplication>
#include <QSemaphore>
#include <QThread>
#include <array>
#include <atomic>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <vector>

namespace {
using namespace snow_shot::presentation;
using Status = GlobalMousePermissionState::Status;
using Kind = GlobalMouseDragEvent::Kind;
using Action = settings::SettingsGlobalMouseAction;
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}
struct Event {
    CGEventRef value = CGEventCreate(nullptr);
    Event(CGEventType type, CGEventFlags flags = kCGEventFlagMaskCommand, int button = 0,
          CGPoint point = {-123.0, 57.0}) {
        require(value != nullptr, "private event allocation");
        CGEventSetType(value, type);
        CGEventSetFlags(value, flags);
        CGEventSetIntegerValueField(value, kCGMouseEventButtonNumber, button);
        CGEventSetIntegerValueField(value, kCGEventSourceUnixProcessID, 0);
        CGEventSetLocation(value, point);
    }
    ~Event() {
        CFRelease(value);
    }
};
GlobalMouseConfiguration config(Qt::MouseButton button = Qt::LeftButton,
                                GlobalMouseModifiers modifiers = GlobalMouseModifier::Command) {
    return {{{Action::ScreenshotCopy, modifiers, button}}, true};
}
void inputMappingAndOwnership() {
    constexpr std::array flags{kCGEventFlagMaskControl, kCGEventFlagMaskAlternate,
                               kCGEventFlagMaskShift, kCGEventFlagMaskCommand};
    constexpr std::array modifiers{GlobalMouseModifier::Control, GlobalMouseModifier::Alt,
                                   GlobalMouseModifier::Shift, GlobalMouseModifier::Command};
    constexpr std::array buttons{Qt::LeftButton, Qt::RightButton, Qt::MiddleButton, Qt::BackButton,
                                 Qt::ForwardButton};
    for (unsigned mask = 1; mask < 16; ++mask) {
        CGEventFlags chord = 0;
        GlobalMouseModifiers domainChord;
        for (unsigned i = 0; i < flags.size(); ++i) {
            if ((mask & (1U << i)) != 0) {
                chord |= flags[i];
                domainChord |= modifiers[i];
            }
        }
        for (unsigned i = 0; i < buttons.size(); ++i) {
            const auto downType = i == 0   ? kCGEventLeftMouseDown
                                  : i == 1 ? kCGEventRightMouseDown
                                           : kCGEventOtherMouseDown;
            const auto upType = i == 0   ? kCGEventLeftMouseUp
                                : i == 1 ? kCGEventRightMouseUp
                                         : kCGEventOtherMouseUp;
            const auto moveType = i == 0   ? kCGEventLeftMouseDragged
                                  : i == 1 ? kCGEventRightMouseDragged
                                           : kCGEventOtherMouseDragged;
            detail::MacGlobalMouseInput input;
            const auto configuration = config(buttons[i], domainChord);
            Event down(downType, chord | kCGEventFlagMaskAlphaShift, static_cast<int>(i));
            auto begin = input.handle(downType, down.value, configuration);
            require(begin.consumed && begin.event && begin.event->position == QPoint(-123, 57),
                    "physical modifier chord and all buttons map exactly; Caps Lock is ignored");
            Event key(kCGEventKeyDown, chord | kCGEventFlagMaskAlphaShift);
            CGEventSetIntegerValueField(key.value, kCGKeyboardEventKeycode, 0);
            require(!input.handle(kCGEventKeyDown, key.value, configuration).consumed &&
                        CGEventGetFlags(key.value) == kCGEventFlagMaskAlphaShift,
                    "unrelated keys pass with only the initiating modifiers removed");
            Event move(moveType, chord, static_cast<int>(i), {-42.5, -91.5});
            auto update = input.handle(moveType, move.value, {});
            require(update.event && update.event->position == QPointF(-42.5, -91.5) &&
                        !update.consumed && CGEventGetType(move.value) == kCGEventMouseMoved,
                    "claimed dragged events become cursor moves with exact desktop points");
            Event up(upType, chord, static_cast<int>(i), {333.5, 901.5});
            auto finish = input.handle(upType, up.value, {});
            require(finish.consumed && finish.event && finish.event->kind == Kind::Finish &&
                        finish.event->id == begin.event->id &&
                        finish.event->position == QPointF(333.5, 901.5),
                    "release is exact even after a settings change");
            Event releasedModifier(kCGEventFlagsChanged, 0);
            require(!input.handle(kCGEventFlagsChanged, releasedModifier.value, {}).consumed &&
                        !input.maskedModifiers(),
                    "modifier release is balanced after finish");
            require(!input.handle(upType, up.value, {}).event, "duplicate release has no action");
        }
    }
    detail::MacGlobalMouseInput input;
    Event down(kCGEventLeftMouseDown);
    CGEventSetIntegerValueField(down.value, kCGEventSourceUnixProcessID, 1234);
    require(input.handle(kCGEventLeftMouseDown, down.value, config()).event.has_value(),
            "forwarded session input must be able to start a configured gesture");
    input.reset();
    CGEventSetIntegerValueField(down.value, kCGEventSourceUnixProcessID, 0);
    input.resynchronize({Qt::RightButton}, {.buttons = true});
    require(!input.handle(kCGEventLeftMouseDown, down.value, config()).consumed,
            "existing application drag must not be stolen");
    input.resynchronize({Qt::LeftButton}, {.buttons = true});
    require(!input.handle(kCGEventLeftMouseDown, down.value, config()).consumed,
            "a duplicate press of a button held before tap installation must not start capture");
    input.reset();
    auto begin = input.handle(kCGEventLeftMouseDown, down.value, config());
    require(begin.event.has_value(), "valid native begin");
    Event modifier(kCGEventFlagsChanged,
                   kCGEventFlagMaskCommand | NX_DEVICELCMDKEYMASK | NX_DEVICERCMDKEYMASK);
    const auto rawModifiers = CGEventGetFlags(modifier.value);
    require(!input.handle(kCGEventFlagsChanged, modifier.value, config()).consumed &&
                CGEventGetFlags(modifier.value) == rawModifiers,
            "both modifier sides must retain balanced physical transitions");
    Event scroll(kCGEventScrollWheel, rawModifiers | kCGEventFlagMaskShift);
    require(!input.handle(kCGEventScrollWheel, scroll.value, config()).consumed &&
                CGEventGetFlags(scroll.value) == kCGEventFlagMaskShift,
            "scroll events pass with only owned aggregate and device flags removed");
    Event extra(kCGEventOtherMouseDown, kCGEventFlagMaskCommand, 4);
    require(input.handle(kCGEventOtherMouseDown, extra.value, config()).consumed,
            "extra physical press is swallowed");
    Event escape(kCGEventKeyDown);
    CGEventSetIntegerValueField(escape.value, kCGKeyboardEventKeycode, 53);
    auto cancel = input.handle(kCGEventKeyDown, escape.value, config());
    require(cancel.consumed && cancel.event && cancel.event->kind == Kind::Cancel,
            "Escape cancels an active capture");
    Event unrelatedUp(kCGEventKeyUp);
    CGEventSetIntegerValueField(unrelatedUp.value, kCGKeyboardEventKeycode, 0);
    require(!input.handle(kCGEventKeyUp, unrelatedUp.value, config()).consumed,
            "Escape ownership must never swallow another key's release");
    CGEventSetIntegerValueField(escape.value, kCGKeyboardEventAutorepeat, 1);
    require(input.handle(kCGEventKeyDown, escape.value, config()).consumed,
            "Escape autorepeats stay consumed");
    CGEventSetIntegerValueField(escape.value, kCGKeyboardEventAutorepeat, 0);
    CGEventSetType(escape.value, kCGEventKeyUp);
    require(input.handle(kCGEventKeyUp, escape.value, config()).consumed,
            "Escape release balances the consumed press");
    Event afterCancel(kCGEventRightMouseDown);
    require(input.handle(kCGEventRightMouseDown, afterCancel.value, {}).consumed,
            "additional presses while draining a cancelled gesture must remain owned");
    CGEventSetType(afterCancel.value, kCGEventRightMouseUp);
    require(input.handle(kCGEventRightMouseUp, afterCancel.value, {}).consumed,
            "post-cancellation additional releases remain balanced");
    Event release(kCGEventLeftMouseUp);
    require(input.handle(kCGEventLeftMouseUp, release.value, {}).consumed,
            "cancel drains the initiating release");
    CGEventSetType(extra.value, kCGEventOtherMouseUp);
    require(input.handle(kCGEventOtherMouseUp, extra.value, {}).consumed,
            "cancel also drains additional button releases");
    require(!input.interrupt(), "repeat interruption produces no duplicate terminal event");
    input.reset();
    Event lostDown(kCGEventLeftMouseDown);
    require(input.handle(kCGEventLeftMouseDown, lostDown.value, config()).event.has_value(),
            "gesture before dropped-release recovery");
    static_cast<void>(input.interrupt());
    input.resynchronize({}, {.pointer = true});
    Event freshDown(kCGEventLeftMouseDown);
    require(input.handle(kCGEventLeftMouseDown, freshDown.value, config()).event.has_value(),
            "a release missed during timeout must not poison the next gesture");
    input.reset();
    require(input.beginPreview(Action::ScreenshotCopy, {}).event.has_value(),
            "local button drag starts");
    Event extraDirect(kCGEventRightMouseDown);
    require(input.handle(kCGEventRightMouseDown, extraDirect.value, {}).consumed,
            "additional presses during a local Qt drag are claimed");
    Event move(kCGEventLeftMouseDragged);
    static_cast<void>(input.handle(kCGEventLeftMouseDragged, move.value, {}));
    require(CGEventGetType(move.value) == kCGEventLeftMouseDragged,
            "local Qt presses retain normal drag and release routing");
    require(!input.handle(kCGEventLeftMouseUp, release.value, {}).consumed,
            "local press must get its Qt release");
}

void forwardedSessionInput() {
    for (const auto source : {kCGEventSourceStatePrivate, kCGEventSourceStateCombinedSessionState,
                              kCGEventSourceStateHIDSystemState}) {
        detail::MacGlobalMouseInput input;
        const auto forwarded = [source](Event& event) {
            CGEventSetIntegerValueField(event.value, kCGEventSourceUnixProcessID, 1234);
            CGEventSetIntegerValueField(event.value, kCGEventSourceStateID, source);
        };
        Event down(kCGEventLeftMouseDown);
        forwarded(down);
        const auto begin = input.handle(kCGEventLeftMouseDown, down.value, config());
        require(begin.consumed && begin.event && begin.event->kind == Kind::Begin,
                "forwarded modifier + mouse press starts a gesture regardless of source state");
        Event move(kCGEventLeftMouseDragged, kCGEventFlagMaskCommand, 0, {100, 120});
        forwarded(move);
        const auto update = input.handle(kCGEventLeftMouseDragged, move.value, {});
        require(update.event && update.event->id == begin.event->id && !update.consumed &&
                    CGEventGetType(move.value) == kCGEventMouseMoved &&
                    CGEventGetFlags(move.value) == 0,
                "forwarded drag updates selection and preserves unmodified cursor movement");
        Event up(kCGEventLeftMouseUp, 0, 0, {150, 160});
        forwarded(up);
        const auto finish = input.handle(kCGEventLeftMouseUp, up.value, {});
        require(finish.consumed && finish.event && finish.event->kind == Kind::Finish &&
                    finish.event->id == begin.event->id && !input.active(),
                "forwarded release completes the selection instead of leaving capture active");
        Event escape(kCGEventKeyDown, 0);
        forwarded(escape);
        CGEventSetIntegerValueField(escape.value, kCGKeyboardEventKeycode, 53);
        const auto cancel = input.handle(kCGEventKeyDown, escape.value, {});
        require(cancel.consumed && cancel.event && cancel.event->kind == Kind::Cancel,
                "forwarded Escape can cancel capture still preparing after release");
        input.reset();
        require(input.beginPreview(Action::ScreenshotCopy, {}).event.has_value(),
                "GUI button drag begins before forwarded native input arrives");
        Event directMove(kCGEventLeftMouseDragged, 0, 0, {100, 120});
        forwarded(directMove);
        const auto directUpdate = input.handle(kCGEventLeftMouseDragged, directMove.value, {});
        require(directUpdate.event && directUpdate.event->kind == Kind::Update &&
                    !directUpdate.consumed &&
                    CGEventGetType(directMove.value) == kCGEventLeftMouseDragged,
                "GUI-started drag receives forwarded movement and keeps Qt drag routing");
        const auto directFinish = input.handle(kCGEventLeftMouseUp, up.value, {});
        require(directFinish.event && directFinish.event->kind == Kind::Finish &&
                    !directFinish.consumed && !input.active(),
                "GUI-started drag receives forwarded release and lets Qt balance its press");
        input.reset();
        const auto unmatched = input.handle(kCGEventLeftMouseDown, down.value, {});
        require(!unmatched.consumed && !unmatched.event &&
                    CGEventGetType(down.value) == kCGEventLeftMouseDown &&
                    CGEventGetFlags(down.value) == kCGEventFlagMaskCommand,
                "ordinary screenshot input passes through when global capture is unavailable");
        input.reset();
        const auto recoveryBegin = input.handle(kCGEventLeftMouseDown, down.value, config());
        require(recoveryBegin.event && input.interrupt(),
                "forwarded gesture is cancelled when the session tap is interrupted");
        input.resynchronize({Qt::LeftButton, kCGEventFlagMaskCommand, false}, {.pointer = true});
        const auto recoveryRelease = input.handle(kCGEventLeftMouseUp, up.value, {});
        require(recoveryRelease.consumed && !recoveryRelease.event && !input.active(),
                "combined-session recovery preserves a forwarded press until its release");
        const auto nextBegin = input.handle(kCGEventLeftMouseDown, down.value, config());
        require(nextBegin.event && input.interrupt(),
                "forwarded input remains usable after a recovered release");
        input.resynchronize({}, {.pointer = true});
        const auto afterLostRelease = input.handle(kCGEventLeftMouseDown, down.value, config());
        require(afterLostRelease.event.has_value(),
                "combined-session recovery retires a forwarded release missed during timeout");
    }
}

struct Fixture {
    struct Tap {
        CGEventMask mask = 0;
        CFMachPortRef port = nullptr;
        CGEventRef (*callback)(CGEventTapProxy, CGEventType, CGEventRef, void*) = nullptr;
        void* context = nullptr;
        std::atomic_bool enabled{false};
        std::atomic_bool failEnable{false};
        bool failDisable = false;
        int calls = 0;
        CGEventRef deliver(CGEventRef event) {
            ++calls;
            return callback(nullptr, CGEventGetType(event), event, context);
        }
        ~Tap() {
            if (port)
                CFRelease(port);
        }
        bool listens(CGEventType type) const {
            return enabled && port && CFMachPortIsValid(port) && (mask & CGEventMaskBit(type)) != 0;
        }
        void timeout() {
            enabled = false;
            callback(nullptr, kCGEventTapDisabledByTimeout, nullptr, context);
        }
    };
    Tap buttons, pointer, keyboard;
    std::vector<Tap*> chain;
    std::atomic_bool listen{false}, trusted{false}, creationFails{false};
    std::atomic_int installs{0}, removals{0}, requests{0}, permissionQueries{0};
    std::atomic_uint heldButtons{0};
    std::atomic_bool releaseAfterSample{false};
    bool releaseDuringInstall = false;
    std::atomic_int samples{0}, tapQueries{0}, tapChanges{0};
    std::atomic_bool escapeDown{false};
    std::atomic<CGEventFlags> heldModifiers{kCGEventFlagMaskCommand};
    std::atomic_bool openedListen{false}, sessionActive{true};
    QSemaphore changed, began, failedInstalls;
    std::mutex mutex;
    std::vector<GlobalMouseDragEvent> events;
    CFRunLoopRef loop = nullptr;
    std::unique_ptr<GlobalMouseBackend> backend;

    CGEventRef send(CGEventRef event) {
        const auto type = CGEventGetType(event);
        for (auto* tap : chain) {
            if (tap->listens(type)) {
                event = tap->deliver(event);
                if (!event)
                    break;
            }
        }
        return event;
    }
    Tap& tapFor(CFMachPortRef port) {
        for (auto* tap : {&buttons, &pointer, &keyboard})
            if (tap->port == port)
                return *tap;
        require(false, "unknown tap");
        std::abort();
    }
    Fixture() {
        detail::MacGlobalMouseApi api;
        api.listenAccess = [this] {
            ++permissionQueries;
            return listen.load();
        };
        api.accessibilityAccess = [this] {
            ++permissionQueries;
            return trusted.load();
        };
        api.createTap = [this](CGEventMask mask, CGEventTapCallBack handler, void* receiver) {
            constexpr auto transitions =
                CGEventMaskBit(kCGEventLeftMouseDown) | CGEventMaskBit(kCGEventLeftMouseUp) |
                CGEventMaskBit(kCGEventRightMouseDown) | CGEventMaskBit(kCGEventRightMouseUp) |
                CGEventMaskBit(kCGEventOtherMouseDown) | CGEventMaskBit(kCGEventOtherMouseUp);
            constexpr auto moves = transitions | CGEventMaskBit(kCGEventMouseMoved) |
                                   CGEventMaskBit(kCGEventLeftMouseDragged) |
                                   CGEventMaskBit(kCGEventRightMouseDragged) |
                                   CGEventMaskBit(kCGEventOtherMouseDragged) |
                                   CGEventMaskBit(kCGEventScrollWheel);
            constexpr auto keys = CGEventMaskBit(kCGEventKeyDown) | CGEventMaskBit(kCGEventKeyUp) |
                                  CGEventMaskBit(kCGEventFlagsChanged);
            require(mask == transitions || mask == moves || mask == keys,
                    "use a button gate, an ordered drag stream and a keyboard filter");
            ++installs;
            if (creationFails && mask == moves) {
                failedInstalls.release();
                return static_cast<CFMachPortRef>(nullptr);
            }
            if (releaseDuringInstall && mask == transitions)
                heldButtons = 0;
            auto& tap = mask == transitions ? buttons : mask == moves ? pointer : keyboard;
            if (tap.port) {
                require(!CFMachPortIsValid(tap.port), "cannot replace a live tap");
                CFRelease(tap.port);
            }
            // Match the production kCGHeadInsertEventTap ordering on every install.
            std::erase(chain, &tap);
            chain.insert(chain.begin(), &tap);
            tap.port = CFMachPortCreate(
                nullptr, [](CFMachPortRef, void*, CFIndex, void*) {}, nullptr, nullptr);
            CFRetain(tap.port);
            tap.enabled = true;
            tap.mask = mask;
            tap.callback = handler;
            tap.context = receiver;
            loop = CFRunLoopGetCurrent();
            return tap.port;
        };
        api.enableTap = [this](CFMachPortRef port, bool value) {
            ++tapChanges;
            auto& tap = tapFor(port);
            if (&tap == &buttons && !value)
                ++removals;
            if (!value && tap.failDisable)
                return;
            tap.enabled = value && !tap.failEnable;
        };
        api.tapEnabled = [this](CFMachPortRef port) {
            ++tapQueries;
            return tapFor(port).enabled.load();
        };
        api.inputState = [this] {
            ++samples;
            const auto held =
                releaseAfterSample.exchange(false) ? heldButtons.exchange(0) : heldButtons.load();
            return detail::MacGlobalMouseInputState{Qt::MouseButtons::fromInt(held),
                                                    heldModifiers.load(), escapeDown.load()};
        };
        api.cursor = [] { return std::optional<QPoint>(QPoint(-10, 20)); };
        api.sessionActive = [this] { return sessionActive.load(); };
        api.requestAccess = [this] { ++requests; };
        api.openSettings = [this](bool missingListen) { openedListen = missingListen; };
        backend = detail::createMacGlobalMouseBackend(std::move(api));
        backend->setStateHandler([this](GlobalMousePermissionState) { changed.release(); });
        backend->configure(config());
    }
    ~Fixture() {
        backend->stop();
    }
    void startConfigured() {
        backend->usePermissionSnapshot(true, true);
        start();
        awaitTap(true);
    }
    void start() {
        backend->start(
            [this](GlobalMouseDragEvent event) {
                std::lock_guard lock(mutex);
                events.push_back(event);
                if (event.kind == Kind::Begin)
                    began.release();
            },
            [](quint32) { require(false, "structured states must describe native failures"); });
    }
    void await(Status status) {
        for (int i = 0; i < 20; ++i) {
            if (backend->permissionState().status == status)
                return;
            static_cast<void>(changed.tryAcquire(1, 500));
        }
        require(false, "backend state transition timed out");
    }
    void awaitTap(bool available) {
        for (int i = 0; i < 20; ++i) {
            const auto state = backend->permissionState();
            if (state.status == Status::Ready && state.tapAvailable == available)
                return;
            static_cast<void>(changed.tryAcquire(1, 500));
        }
        require(false, "tap availability transition timed out");
    }
    void onWorker(std::function<void()> scenario) {
        QSemaphore completed;
        auto* done = &completed;
        CFRunLoopPerformBlock(loop, kCFRunLoopCommonModes, ^{
          scenario();
          done->release();
        });
        CFRunLoopWakeUp(loop);
        require(completed.tryAcquire(1, 5000), "worker scenario must complete");
    }
};

void bypassesOrdinaryInput() {
    Fixture f;
    f.startConfigured();
    f.onWorker([&] {
        require(f.buttons.enabled && !f.pointer.enabled && !f.keyboard.enabled,
                "only button transitions may be enabled while waiting");
        Event down(kCGEventLeftMouseDown, 0), up(kCGEventLeftMouseUp, 0);
        Event move(kCGEventMouseMoved), drag(kCGEventLeftMouseDragged);
        Event wheel(kCGEventScrollWheel), key(kCGEventKeyDown);
        for (int i = 0; i < 1000; ++i) {
            f.send(move.value);
            f.send(wheel.value);
        }
        require(f.send(down.value) == down.value, "ordinary press passes through");
        f.send(drag.value);
        f.send(key.value);
        require(f.send(up.value) == up.value && f.buttons.calls == 2 && f.pointer.calls == 0 &&
                    f.keyboard.calls == 0 && f.events.empty(),
                "moving, scrolling and unrelated dragging must not call the gesture filters");
        f.pointer.timeout();
        require(!f.pointer.enabled, "stale disabled notification cannot wake a dormant filter");
    });
}

void releaseRestoresMouseBeforeCaptureIsReady() {
    Fixture f;
    f.backend->configure(config(Qt::LeftButton, GlobalMouseModifier::Shift));
    f.startConfigured();
    f.onWorker([&] {
        constexpr auto held = kCGEventFlagMaskShift | NX_DEVICELSHIFTKEYMASK;
        Event down(kCGEventLeftMouseDown, held);
        Event move(kCGEventMouseMoved, held, 0, {-20.5, 10.5});
        Event up(kCGEventLeftMouseUp, held, 0, {-21.5, 11.5});
        require(!f.send(down.value) && f.pointer.enabled && f.keyboard.enabled,
                "a matching press arms both filters synchronously");
        require(f.send(move.value) && CGEventGetFlags(move.value) == 0 &&
                    f.events.back().kind == Kind::Update,
                "forwarded plain moves track the active drag and hide the activation flags");
        require(!f.send(up.value) && !f.pointer.enabled && f.keyboard.enabled &&
                    f.events.size() == 3 && f.events.back().kind == Kind::Finish &&
                    f.events.back().position == QPointF(-21.5, 11.5),
                "release must disarm tracking before the UI acknowledges the action");
        const int calls = f.pointer.calls;
        Event scroll(kCGEventScrollWheel, held);
        Event next(kCGEventLeftMouseDown, held);
        Event ordinaryDrag(kCGEventLeftMouseDragged, held);
        require(f.send(scroll.value) && CGEventGetFlags(scroll.value) == held &&
                    f.send(next.value) && CGEventGetFlags(next.value) == held &&
                    f.send(ordinaryDrag.value) && f.pointer.calls == calls,
                "Shift-scroll and the next application's drag bypass pending capture");
        Event key(kCGEventKeyDown, held);
        require(f.send(key.value) && CGEventGetFlags(key.value) == 0,
                "held activation keys are still protected during focus handoff");
        Event escape(kCGEventKeyDown, held);
        CGEventSetIntegerValueField(escape.value, kCGKeyboardEventKeycode, 53);
        require(!f.send(escape.value) && f.events.back().kind == Kind::Cancel &&
                    f.events.back().id == f.events.front().id && !f.pointer.enabled,
                "Escape cancels after release without rearming the pointer");
        require(f.send(next.value) && CGEventGetFlags(next.value) == held && f.send(up.value),
                "a duplicate app press and its release must not be stolen after cancellation");
        Event flags(kCGEventFlagsChanged, 0);
        require(f.send(flags.value) && f.keyboard.enabled && !f.backend->heldActivationModifiers(),
                "the held Escape still needs its matching release");
        CGEventSetType(escape.value, kCGEventKeyUp);
        require(!f.send(escape.value) && !f.keyboard.enabled && f.events.size() == 4,
                "draining Escape retires the keyboard filter without a duplicate action");
    });
}

void auxiliaryButtonDrain() {
    for (const bool cancel : {false, true}) {
        Fixture f;
        f.startConfigured();
        f.onWorker([&] {
            Event press(kCGEventLeftMouseDown), up(kCGEventLeftMouseUp, 0);
            Event extra(kCGEventOtherMouseDown, kCGEventFlagMaskCommand, 31);
            Event malformed(kCGEventOtherMouseDown, kCGEventFlagMaskCommand, 32);
            Event drag(kCGEventOtherMouseDragged, 0, 31);
            Event release(kCGEventOtherMouseUp, 0, 31);
            require(!f.send(press.value) && !f.send(extra.value) && f.send(malformed.value),
                    "claim Quartz button 31 but never swallow an unpairable press");
            if (cancel) {
                f.heldModifiers = 0;
                f.heldButtons = quint32{1} << 31;
                f.pointer.timeout();
                require(
                    !f.backend->heldActivationModifiers() && !f.keyboard.enabled,
                    "resynchronization clears stale activation state and retires lost releases");
            } else {
                require(!f.send(up.value), "the initiating release still finishes the gesture");
            }
            require(f.pointer.enabled && f.send(drag.value) &&
                        CGEventGetType(drag.value) == kCGEventMouseMoved,
                    "an outstanding high button still protects its native drag");
            require(!f.send(release.value) && !f.pointer.enabled && f.events.size() == 2 &&
                        f.events.back().kind == (cancel ? Kind::Cancel : Kind::Finish),
                    "the last release disarms tracking without another terminal event");
        });
    }
}

void trackingFailurePreservesClick() {
    for (const bool failPointer : {true, false}) {
        Fixture f;
        f.startConfigured();
        f.onWorker([&] {
            auto& failed = failPointer ? f.pointer : f.keyboard;
            failed.failEnable = true;
            Event press(kCGEventLeftMouseDown);
            require(f.send(press.value) == press.value &&
                        CGEventGetFlags(press.value) == kCGEventFlagMaskCommand &&
                        CGEventGetType(press.value) == kCGEventLeftMouseDown &&
                        !f.pointer.enabled && !f.buttons.enabled && !f.keyboard.enabled &&
                        !f.backend->heldActivationModifiers() && f.events.empty(),
                    "a partial activation must leave the original press untouched");
            failed.failEnable = false;
        });
        f.await(Status::Unavailable);
        f.heldButtons = Qt::LeftButton;
        f.backend->refreshPermission();
        f.awaitTap(true);
        f.onWorker([&] {
            Event down(kCGEventLeftMouseDown), up(kCGEventLeftMouseUp, 0);
            require(f.send(down.value) && f.send(up.value) && f.events.empty(),
                    "after recovery, an existing app drag still owns its release");
            require(!f.send(down.value) && !f.send(up.value) && f.events.size() == 2,
                    "the next real gesture is usable after an activation failure");
        });
    }
}

void listeningFollowsBindings() {
    Fixture f;
    f.backend->configure({{}, true});
    f.backend->usePermissionSnapshot(true, true);
    f.start();
    f.awaitTap(false);
    require(f.installs == 0, "empty bindings must not install a native listener");
    f.backend->configure(config());
    f.awaitTap(true);
    require(f.installs == 3, "adding the first binding installs the listener");
    f.backend->configure({{}, true});
    f.awaitTap(false);
    require(!f.buttons.enabled && f.removals == 1,
            "removing the last binding retires the listener");
    f.backend->refreshPermission();
    f.backend->configure(config());
    f.awaitTap(true);
    quint64 id = 0;
    f.onWorker([&] {
        Event down(kCGEventLeftMouseDown);
        f.send(down.value);
        std::lock_guard lock(f.mutex);
        id = f.events.back().id;
    });
    f.backend->configure({{}, true});
    f.backend->cancel(id);
    f.onWorker([&] {
        require(f.buttons.enabled, "a swallowed press must retain its listener until release");
        Event up(kCGEventLeftMouseUp, 0);
        require(f.send(up.value) == nullptr,
                "clearing bindings must still consume the matching release");
    });
    f.awaitTap(false);

    f.heldButtons = Qt::LeftButton;
    f.backend->beginButtonDrag(Action::ScreenshotCopy);
    f.awaitTap(true);
    f.onWorker([&] {
        {
            std::lock_guard lock(f.mutex);
            require(f.events.back().kind == Kind::Begin,
                    "explicit button drags must start without configured bindings");
            id = f.events.back().id;
        }
        Event up(kCGEventLeftMouseUp, 0);
        require(f.pointer.enabled && f.send(up.value) == up.value && !f.pointer.enabled,
                "explicit button drags preserve the Qt release and immediately stop tracking");
    });
    f.backend->cancel(id);
    f.awaitTap(false);
    require(f.permissionQueries == 0, "idle and temporary listeners use shared permissions");
}

void settingsReleaseBeforeWorkerStartsTracking() {
    Fixture f;
    f.backend->configure({{}, true});
    f.backend->usePermissionSnapshot(true, true);
    f.start();
    f.awaitTap(false);
    f.heldButtons = Qt::LeftButton;
    f.releaseAfterSample = true;
    f.backend->beginButtonDrag(Action::ScreenshotCopy);
    f.awaitTap(true);
    f.onWorker([&] {
        require(!f.pointer.enabled && f.keyboard.enabled && f.events.size() == 2 &&
                    f.events[0].kind == Kind::Begin && f.events[0].fromSettingsButton &&
                    f.events[1].kind == Kind::Finish && f.events[1].id == f.events[0].id,
                "a quick preview finishes once even if Qt already received the release");
        Event up(kCGEventLeftMouseUp, 0);
        require(f.send(up.value) && f.events.size() == 2,
                "an in-flight Qt release stays visible without finishing twice");
        f.backend->cancel(f.events[0].id);
    });
    f.awaitTap(false);
}

void rapidPermissionChanges() {
    QSemaphore revoked, restored;
    Fixture f;
    f.startConfigured();
    f.onWorker([&] {
        Event down(kCGEventLeftMouseDown);
        require(!f.send(down.value), "start a gesture before access changes");
        f.backend->setStateHandler([&](auto value) {
            if (value.status == Status::AccessibilityRequired)
                revoked.release();
            if (value.status == Status::Ready && value.tapAvailable)
                restored.release();
        });
        // Queue both snapshots before the command source can run.
        f.backend->usePermissionSnapshot(true, false);
        f.backend->usePermissionSnapshot(true, true);
    });
    require(revoked.tryAcquire(1, 5000) && restored.tryAcquire(1, 5000),
            "a quick permission restoration must not erase the interruption");
    f.onWorker([&] {
        require(f.events.size() == 2 && f.events.back().kind == Kind::Cancel &&
                    !f.pointer.enabled && !f.keyboard.enabled &&
                    !f.backend->heldActivationModifiers(),
                "the interrupted gesture cancels once and leaves no stale input state");
        Event down(kCGEventLeftMouseDown), up(kCGEventLeftMouseUp);
        require(!f.send(down.value) && !f.send(up.value) && f.events.size() == 4 &&
                    f.events.back().kind == Kind::Finish &&
                    f.events.front().id != f.events.back().id,
                "the next gesture completes under a fresh id");
    });
}

void sharedPermissionSnapshot() {
    Fixture f;
    std::atomic_int refreshes{0};
    f.backend->setPermissionRefreshHandler([&] { ++refreshes; });
    f.backend->usePermissionSnapshot(true, true);
    f.start();
    f.await(Status::Ready);
    require(f.permissionQueries == 0 && f.installs == 3,
            "shared permissions must avoid independent TCC queries");
    for (int i = 0; i < 100; ++i)
        f.backend->usePermissionSnapshot(true, true);
    f.onWorker([&] {
        Event down(kCGEventLeftMouseDown);
        f.send(down.value);
        f.buttons.timeout();
        require(f.buttons.enabled, "cached permissions must preserve timeout recovery");
    });
    require(refreshes == 1 && f.permissionQueries == 0 && f.installs == 3,
            "disabled tap requests central refresh without rebuilding a healthy tap");
    f.backend->usePermissionSnapshot(true, false);
    f.await(Status::AccessibilityRequired);
    require(f.removals > 0 && f.permissionQueries == 0,
            "central revocation retires the tap without new permission probes");
    {
        std::lock_guard lock(f.mutex);
        require(f.events.size() == 2 && f.events.back().kind == Kind::Cancel,
                "permission interruption cancels a gesture once");
    }
    f.backend->usePermissionSnapshot(true, true);
    f.await(Status::Ready);
    f.sessionActive = false;
    f.backend->refreshPermission();
    f.await(Status::Suspended);
    require(f.backend->permissionState().listenGranted &&
                f.backend->permissionState().accessibilityGranted,
            "session suspension must preserve granted permission state");
    f.sessionActive = true;
    f.backend->refreshPermission();
    f.await(Status::Ready);
    require(f.permissionQueries == 0, "session recovery also uses the shared snapshot");
}

void lifecycleAndRecovery() {
    Fixture f;
    f.start();
    f.await(Status::ListenRequired);
    require(f.installs == 0, "missing permission must not install a tap");
    f.backend->requestPermission();
    f.backend->openPermissionSettings();
    require(f.requests == 1 && f.openedListen,
            "permission actions are explicit and correctly targeted");
    f.listen = true;
    f.backend->refreshPermission();
    f.await(Status::AccessibilityRequired);
    f.backend->openPermissionSettings();
    require(!f.openedListen, "Accessibility is the next missing permission");
    f.trusted = true;
    f.creationFails = true;
    f.backend->refreshPermission();
    f.await(Status::Unavailable);
    require(!f.backend->permissionState().tapAvailable, "tap creation failure is not Ready");
    require(!f.keyboard.enabled && !CFMachPortIsValid(f.keyboard.port),
            "a partial installation retires all earlier taps");
    f.creationFails = false;
    f.backend->refreshPermission();
    f.await(Status::Ready);
    f.onWorker([&] {
        Event down(kCGEventLeftMouseDown);
        require(f.send(down.value) == nullptr, "worker tap callback consumes the configured press");
        f.heldButtons = Qt::LeftButton;
        f.buttons.timeout();
        require(f.buttons.enabled, "a null-event timeout notification re-enables the tap");
        f.heldButtons = 0;
        Event release(kCGEventLeftMouseUp);
        require(f.send(release.value) == nullptr,
                "timeout cancellation still drains the swallowed press");
    });
    {
        std::lock_guard lock(f.mutex);
        require(f.events.size() == 2 && f.events[0].kind == Kind::Begin &&
                    f.events[1].kind == Kind::Cancel &&
                    f.events[0].coordinateSpace == GlobalMouseCoordinateSpace::DesktopPoints,
                "timeout cancels once and publishes the explicit coordinate space");
    }
    f.onWorker([&] {
        Event down(kCGEventLeftMouseDown);
        f.send(down.value);
    });
    f.trusted = false;
    f.backend->refreshPermission();
    f.await(Status::AccessibilityRequired);
    require(f.removals > 0, "revocation retires the tap and cancels capture");
    f.trusted = true;
    f.backend->refreshPermission();
    f.await(Status::Ready);
    f.buttons.failEnable = true;
    f.buttons.enabled = false;
    f.backend->refreshPermission();
    f.await(Status::Unavailable);
    f.buttons.failEnable = false;
    f.backend->refreshPermission();
    f.await(Status::Ready);
    f.onWorker([&] { CFMachPortInvalidate(f.pointer.port); });
    f.backend->refreshPermission();
    f.await(Status::Unavailable);
    require(!f.buttons.enabled, "an invalid dormant port cannot be used to claim a press");
    f.backend->refreshPermission();
    f.awaitTap(true);
    f.sessionActive = false;
    f.backend->refreshPermission();
    f.await(Status::Suspended);
    require(!f.buttons.enabled, "session deactivation must retire the tap");
    f.sessionActive = true;
    f.backend->refreshPermission();
    f.await(Status::Ready);
    f.backend->stop();
    const auto stoppedEvents = f.events.size();
    f.start();
    f.await(Status::Ready);
    f.backend->stop();
    require(f.events.size() == stoppedEvents, "restart must not revive stale gestures");
    // Immediate stop while thread startup is pending must not hang or leave a port.
    for (int i = 0; i < 5; ++i) {
        f.start();
        f.backend->stop();
    }
    require(!f.buttons.enabled, "all event tap resources retire on shutdown");
    f.start();
    f.await(Status::Ready);
    f.onWorker([&] { f.backend->stop(); });
    f.await(Status::Unknown);
    f.backend->stop();
    require(!f.buttons.enabled,
            "stopping from a worker callback must not deadlock or retain the tap");
}

void orderedButtonHandoff() {
    Fixture f;
    f.startConfigured();
    f.onWorker([&] {
        Event down(kCGEventLeftMouseDown), up(kCGEventLeftMouseUp, 0);
        Event right(kCGEventRightMouseDown, 0);
        require(!f.send(down.value), "claim the original drag");
        require(f.chain.front() == &f.buttons, "the button tap must arm the first drag");
        // Interleave the ports. Both transitions have crossed the gate when the
        // first one disarms the pointer tap. The foreground owns the second press.
        require(f.buttons.deliver(up.value) && f.buttons.deliver(right.value),
                "delegate both transitions");
        require(!f.pointer.deliver(up.value) && !f.pointer.enabled, "finish the original drag");
        require(f.pointer.deliver(right.value), "pass the queued right press to the foreground");
        Event escape(kCGEventKeyDown, 0);
        CGEventSetIntegerValueField(escape.value, kCGKeyboardEventKeycode, 53);
        require(!f.send(escape.value), "close the pending capture");
        CGEventSetType(escape.value, kCGEventKeyUp);
        require(!f.send(escape.value), "consume the paired Escape release");
        require(f.send(down.value) && f.send(up.value), "never steal a foreground right drag");
        Event rightUp(kCGEventRightMouseUp, 0);
        require(f.send(rightUp.value) && !f.send(down.value) && !f.send(up.value),
                "the next chord works after the foreground drag ends");
    });
}

void pointerLossBalancesReleases() {
    for (const bool invalid : {false, true}) {
        Fixture f;
        f.startConfigured();
        f.onWorker([&] {
            Event press(kCGEventLeftMouseDown), release(kCGEventLeftMouseUp, 0);
            require(!f.send(press.value), "claim the press before losing the pointer port");
            // The release beats the disabled notification, or the port went away entirely.
            f.pointer.enabled = false;
            if (invalid)
                CFMachPortInvalidate(f.pointer.port);
            f.heldModifiers = 0;
            require(!f.send(release.value) && f.events.size() == 2 &&
                        f.events.back().id == f.events.front().id &&
                        f.events.back().kind == Kind::Cancel && !f.pointer.enabled,
                    "a broken pointer stream must cancel once and swallow its release");
        });
        f.awaitTap(true);
        f.onWorker([&] {
            Event down(kCGEventLeftMouseDown), up(kCGEventLeftMouseUp, 0);
            require(!f.send(down.value) && !f.send(up.value) && f.events.size() == 4 &&
                        f.events.back().kind == Kind::Finish,
                    "recover in the original tap order after losing the pointer port");
        });
    }
}

void timeoutBetweenButtonCallbacks() {
    Fixture f;
    f.startConfigured();
    f.onWorker([&] {
        Event down(kCGEventLeftMouseDown), up(kCGEventLeftMouseUp, 0);
        require(!f.send(down.value) && f.buttons.deliver(up.value),
                "the button tap recorded the release before timeout");
        f.heldModifiers = 0;
        f.pointer.timeout();
        require(!f.pointer.enabled && !f.keyboard.enabled && f.events.size() == 2 &&
                    f.events.back().kind == Kind::Cancel,
                "a lost ordered release must retire its semantic ownership");
        require(!f.send(down.value) && !f.send(up.value) && f.events.back().kind == Kind::Finish,
                "after recovery the next physical press can start a gesture");
    });
}

void healthyPointerDrainsQueuedRelease() {
    for (const bool keyboard : {true, false}) {
        Fixture f;
        f.startConfigured();
        f.onWorker([&] {
            Event down(kCGEventLeftMouseDown), up(kCGEventLeftMouseUp, 0);
            require(!f.send(down.value) && f.buttons.deliver(up.value),
                    "the claimed release has crossed the button tap");
            // The session already sees the up. The pointer port still has it queued.
            f.heldButtons = 0;
            f.heldModifiers = 0;
            (keyboard ? f.keyboard : f.buttons).timeout();
            require(f.pointer.enabled && !f.pointer.deliver(up.value) && !f.pointer.enabled,
                    "a different tap's timeout must not leak the queued mouse release");
            require(f.events.size() == 2 && f.events.back().kind == Kind::Cancel &&
                        f.events.back().id == f.events.front().id,
                    "draining the queued release must not finish a cancelled gesture");
            require(!f.send(down.value) && !f.send(up.value) &&
                        f.events.back().kind == Kind::Finish,
                    "the next drag works after the queued release drains");
        });
    }
}

void healthyKeyboardDrainsQueuedEscape() {
    Fixture f;
    f.startConfigured();
    f.onWorker([&] {
        Event down(kCGEventLeftMouseDown), up(kCGEventLeftMouseUp, 0);
        Event escape(kCGEventKeyDown, 0);
        CGEventSetIntegerValueField(escape.value, kCGKeyboardEventKeycode, 53);
        require(!f.send(down.value) && !f.send(escape.value), "Escape cancels the drag");
        f.heldButtons = Qt::LeftButton;
        f.heldModifiers = 0;
        f.escapeDown = false;
        f.pointer.timeout();
        CGEventSetType(escape.value, kCGEventKeyUp);
        require(f.keyboard.enabled && !f.keyboard.deliver(escape.value) && !f.keyboard.enabled,
                "a pointer timeout must preserve the queued Escape release");
        require(!f.send(up.value) && !f.pointer.enabled && f.events.size() == 2,
                "both releases drain without a second cancellation");
    });
}

void keyboardRetryRechecksEscape() {
    for (const bool stillHeld : {false, true}) {
        Fixture f;
        f.startConfigured();
        Event up(kCGEventLeftMouseUp, 0);
        f.onWorker([&] {
            Event down(kCGEventLeftMouseDown), escape(kCGEventKeyDown, 0);
            CGEventSetIntegerValueField(escape.value, kCGKeyboardEventKeycode, 53);
            require(!f.send(down.value) && !f.send(escape.value), "claim Escape during the drag");
            f.heldButtons = Qt::LeftButton;
            f.heldModifiers = 0;
            f.escapeDown = true;
            f.keyboard.failEnable = true;
            f.keyboard.timeout();
            require(!f.keyboard.enabled && f.pointer.enabled &&
                        f.backend->permissionState().status == Status::Unavailable,
                    "failed keyboard recovery leaves the mouse filters running");
            // Finish the outage before the queued retry runs on this same worker.
            if (!stillHeld) {
                f.escapeDown = false;
                CGEventSetType(escape.value, kCGEventKeyUp);
                require(f.send(escape.value), "the disabled filter missed Escape up");
            } else {
                f.heldButtons = 0;
                require(f.buttons.deliver(up.value), "queue a release during keyboard repair");
            }
            f.keyboard.failEnable = false;
        });
        f.awaitTap(true);
        f.onWorker([&] {
            Event escape(kCGEventKeyDown, 0);
            CGEventSetIntegerValueField(escape.value, kCGKeyboardEventKeycode, 53);
            f.heldButtons = 0;
            const auto release = stillHeld ? f.pointer.deliver(up.value) : f.send(up.value);
            require(!release && !f.pointer.enabled, "the old mouse press stays balanced");
            if (stillHeld) {
                f.escapeDown = false;
                CGEventSetType(escape.value, kCGEventKeyUp);
                require(!f.send(escape.value), "a held Escape remains owned across the retry");
                CGEventSetType(escape.value, kCGEventKeyDown);
            }
            require(!f.keyboard.enabled && f.send(escape.value) && f.events.size() == 2,
                    "the next independent Escape belongs to the foreground");
        });
    }
}

void retryAfterActivationFailure() {
    for (const bool edit : {false, true}) {
        std::atomic_int refreshes{0};
        Fixture f;
        f.backend->setPermissionRefreshHandler([&] { ++refreshes; });
        f.startConfigured();
        f.onWorker([&] {
            f.pointer.failEnable = true;
            Event press(kCGEventLeftMouseDown);
            require(f.send(press.value), "pass through an unsuccessful activation");
            f.pointer.failEnable = false;
        });
        f.await(Status::Unavailable);
        require(refreshes == 1, "transport failure requests a single permission refresh");
        if (edit)
            f.backend->configure(config(Qt::RightButton));
        else
            f.backend->usePermissionSnapshot(true, true);
        f.awaitTap(true);
        f.onWorker([&] {
            Event down(edit ? kCGEventRightMouseDown : kCGEventLeftMouseDown);
            Event up(edit ? kCGEventRightMouseUp : kCGEventLeftMouseUp, 0);
            require(f.chain.front() == &f.buttons && !f.send(down.value) && !f.send(up.value) &&
                        f.events.size() == 2 && f.events.back().kind == Kind::Finish,
                    "binding edits and unchanged permission grants each restore recognition");
        });
    }
}

void persistentInstallFailure() {
    std::atomic_int refreshes{0};
    Fixture f;
    f.creationFails = true;
    f.backend->usePermissionSnapshot(true, true);
    f.backend->setPermissionRefreshHandler([&] {
        if (++refreshes == 1)
            f.backend->usePermissionSnapshot(true, true);
    });
    f.start();
    require(f.failedInstalls.tryAcquire(2, 5000), "retry once after receiving the same grants");
    f.onWorker([&] {
        require(refreshes == 1 && f.backend->permissionState().status == Status::Unavailable &&
                    !f.keyboard.enabled && !f.buttons.enabled,
                "a persistent install failure must not start a permission refresh loop");
    });
    f.creationFails = false;
    f.backend->usePermissionSnapshot(true, true);
    f.awaitTap(true);
}

void releaseWhileInstalling() {
    Fixture f;
    f.heldButtons = Qt::RightButton;
    f.releaseDuringInstall = true;
    f.startConfigured();
    f.onWorker([&] {
        Event down(kCGEventLeftMouseDown), up(kCGEventLeftMouseUp, 0);
        require(!f.send(down.value) && !f.send(up.value) && f.events.size() == 2,
                "a release before the button tap opens must not block the next gesture");
    });
}

void failedDisarmPreservesTerminalEvent() {
    for (const bool preview : {false, true}) {
        Fixture f;
        f.startConfigured();
        if (preview) {
            f.heldButtons = Qt::LeftButton;
            f.backend->beginButtonDrag(Action::ScreenshotCopy);
            // A configuration change normally provides a state transition, but
            // this preview reuses a listener. Wait for its actual Begin instead.
            require(f.began.tryAcquire(1, 5000), "preview must reach the worker");
        }
        f.onWorker([&] {
            Event press(kCGEventLeftMouseDown);
            if (!preview)
                require(!f.send(press.value), "claim an ordinary drag");
            require(f.events.size() == 1 && f.events.front().fromSettingsButton == preview,
                    "publish Begin before disarming");
            f.pointer.failDisable = true;
            Event terminal(preview ? kCGEventKeyDown : kCGEventLeftMouseUp, 0);
            if (preview) {
                f.escapeDown = true;
                CGEventSetIntegerValueField(terminal.value, kCGKeyboardEventKeycode, 53);
            }
            require(!f.send(terminal.value) && f.events.size() == 2 &&
                        f.events.back().kind == (preview ? Kind::Cancel : Kind::Finish) &&
                        f.events.back().id == f.events.front().id,
                    "a failed disarm must preserve the terminal event exactly once");
            require(!CFMachPortIsValid(f.pointer.port), "invalidate a port that cannot disarm");
            f.pointer.failDisable = false;
        });
        f.await(Status::Unavailable);
        if (!preview)
            continue;
        f.creationFails = true;
        f.backend->usePermissionSnapshot(true, true);
        require(f.failedInstalls.tryAcquire(1, 5000), "attempt to replace the failed filter");
        f.onWorker([&] {
            Event up(kCGEventKeyUp, 0);
            CGEventSetIntegerValueField(up.value, kCGKeyboardEventKeycode, 53);
            f.escapeDown = false;
            require(!f.send(up.value) && f.events.size() == 2 && !f.keyboard.enabled,
                    "a failed replacement must preserve the healthy tap until the Escape release");
        });
    }
}

void heldEscapeSurvivesRecovery() {
    Fixture f;
    f.startConfigured();
    f.onWorker([&] {
        Event down(kCGEventLeftMouseDown), up(kCGEventLeftMouseUp, 0);
        Event escape(kCGEventKeyDown, 0);
        CGEventSetIntegerValueField(escape.value, kCGKeyboardEventKeycode, 53);
        require(!f.send(down.value) && !f.send(up.value) && !f.send(escape.value),
                "claim Escape while capture is pending");
        f.escapeDown = true;
        f.keyboard.timeout();
        CGEventSetIntegerValueField(escape.value, kCGKeyboardEventAutorepeat, 1);
        require(f.keyboard.enabled && !f.send(escape.value),
                "a held Escape remains owned through a timeout");
        CGEventSetType(escape.value, kCGEventKeyUp);
        CGEventSetIntegerValueField(escape.value, kCGKeyboardEventAutorepeat, 0);
        f.escapeDown = false;
        require(!f.send(escape.value) && !f.keyboard.enabled && f.events.size() == 3,
                "consume the matching release once without another cancellation");
    });
}

void preexistingEscapeStaysWithForeground() {
    Fixture f;
    f.startConfigured();
    f.onWorker([&] {
        Event escape(kCGEventKeyDown, 0);
        CGEventSetIntegerValueField(escape.value, kCGKeyboardEventKeycode, 53);
        require(f.send(escape.value), "the foreground owns the original Escape press");
        Event down(kCGEventLeftMouseDown), up(kCGEventLeftMouseUp, 0);
        require(!f.send(down.value), "claim a drag while Escape is already held");
        CGEventSetIntegerValueField(escape.value, kCGKeyboardEventAutorepeat, 1);
        require(f.send(escape.value), "do not cancel on an unowned repeat");
        CGEventSetType(escape.value, kCGEventKeyUp);
        CGEventSetIntegerValueField(escape.value, kCGKeyboardEventAutorepeat, 0);
        require(f.send(escape.value) && !f.send(up.value) && f.events.size() == 2 &&
                    f.events.back().kind == Kind::Finish,
                "the foreground gets its Escape release and the drag finishes normally");
    });
}

void motionDoesNotQueryNativeState() {
    Fixture f;
    f.startConfigured();
    f.onWorker([&] {
        Event press(kCGEventLeftMouseDown), up(kCGEventLeftMouseUp, 0);
        require(!f.send(press.value), "claim a sustained drag");
        const auto samples = f.samples.load();
        const auto queries = f.tapQueries.load();
        const auto changes = f.tapChanges.load();
        Event move(kCGEventMouseMoved);
        for (int i = 0; i < 1000; ++i)
            f.send(move.value);
        require(f.events.size() == 1001 && f.samples == samples && f.tapQueries == queries &&
                    f.tapChanges == changes && f.permissionQueries == 0,
                "motion must never sample input, check grants or touch Quartz tap controls");
        require(!f.send(up.value), "release the sustained drag");
    });
}

int smoke() {
    auto backend = createGlobalMouseBackend();
    QSemaphore stateChanged;
    backend->setStateHandler([&](GlobalMousePermissionState) { stateChanged.release(); });
    auto startup = config();
    startup.captureAvailable = false;
    backend->configure(startup);
    backend->start([](GlobalMouseDragEvent) {}, [](quint32) {});
    require(stateChanged.tryAcquire(1, 5000), "real native tap must report startup status");
    const auto state = backend->permissionState();
    backend->stop();
    if (state.status == Status::ListenRequired || state.status == Status::AccessibilityRequired) {
        std::cout << globalMousePermissionMessage(state).toStdString() << '\n';
        return 77;
    }
    require(state.status == Status::Ready && state.tapAvailable,
            "real native tap must become ready");
    using mac_mouse_test::Probe;
    if (!Probe::permitted())
        return 77;

    Probe probe;
    require(probe.install(), "the tagged event receiver must be active before posting any input");
    QSemaphore ready, cancelled;
    std::vector<GlobalMouseDragEvent> events;
    auto native = detail::createMacGlobalMouseBackend(probe.api());
    native->configure(config());
    native->setStateHandler([&](auto value) {
        if (value.status == Status::Ready && value.tapAvailable)
            ready.release();
    });
    native->start(
        [&](auto value) {
            events.push_back(value);
            if (value.kind == Kind::Cancel)
                cancelled.release();
        },
        [](quint32) {});
    require(ready.tryAcquire(1, 5000), "real test taps must become ready");

    const auto initial = Probe::activeMask();
    require(initial &&
                *initial ==
                    (CGEventMaskBit(kCGEventLeftMouseDown) | CGEventMaskBit(kCGEventLeftMouseUp) |
                     CGEventMaskBit(kCGEventRightMouseDown) | CGEventMaskBit(kCGEventRightMouseUp) |
                     CGEventMaskBit(kCGEventOtherMouseDown) | CGEventMaskBit(kCGEventOtherMouseUp)),
            "Quartz must enable only the button transitions before a gesture");

    // Post a burst. In particular, never wait for a drag update before posting
    // button-up: separate Quartz ports can deliver these out of order.
    const auto before = probe.received;
    for (auto type : {kCGEventLeftMouseDown, kCGEventLeftMouseDragged, kCGEventLeftMouseUp,
                      kCGEventScrollWheel, kCGEventKeyDown})
        require(probe.post(type, kCGEventFlagMaskCommand), "tagged input requires a live receiver");
    require(probe.waitFor(before + 2) && probe.moves == 2 && probe.scrolls == 1 &&
                (probe.scrollFlags & kCGEventFlagMaskCommand),
            "only cursor movement and unmodified scrolling should pass through");
    require(cancelled.tryAcquire(1, 2000), "Escape must cancel before backend shutdown");
    const auto pendingKeys = Probe::activeMask();
    require(pendingKeys &&
                *pendingKeys == (*initial | CGEventMaskBit(kCGEventFlagsChanged) |
                                 CGEventMaskBit(kCGEventKeyDown) | CGEventMaskBit(kCGEventKeyUp)),
            "Quartz must stop tracking mouse motion while Escape and Command are still held");
    // Quartz may have queued the scroll during the press. Once mouse-up is
    // processed, new pointer input must never reach a gesture callback.
    require(probe.post(kCGEventKeyUp, kCGEventFlagMaskCommand), "post matching Escape release");
    const auto calls = probe.pointerCallbacks.load();
    for (auto type : {kCGEventMouseMoved, kCGEventLeftMouseDragged, kCGEventScrollWheel}) {
        const auto expected = probe.received + 1;
        require(probe.post(type, kCGEventFlagMaskCommand) && probe.waitFor(expected) &&
                    probe.lastType == type && (probe.lastFlags & kCGEventFlagMaskCommand),
                "the receiver must see original mouse types and modifiers after release");
    }
    native->stop();
    require(probe.pointerCallbacks == calls, "ordinary motion must bypass the native filters");
    require(events.size() == 4 && events[0].kind == Kind::Begin && events[1].kind == Kind::Update &&
                events[2].kind == Kind::Finish && events[3].kind == Kind::Cancel &&
                events[0].id == events[3].id,
            "real filters must receive the first drag and allow Escape after mouse-up");
    return 0;
}
} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    if (app.arguments().contains(QStringLiteral("--native-hook-smoke")))
        return smoke();
    forwardedSessionInput();
    inputMappingAndOwnership();
    lifecycleAndRecovery();
    sharedPermissionSnapshot();
    rapidPermissionChanges();
    listeningFollowsBindings();
    settingsReleaseBeforeWorkerStartsTracking();
    bypassesOrdinaryInput();
    releaseRestoresMouseBeforeCaptureIsReady();
    auxiliaryButtonDrain();
    trackingFailurePreservesClick();
    orderedButtonHandoff();
    pointerLossBalancesReleases();
    timeoutBetweenButtonCallbacks();
    healthyPointerDrainsQueuedRelease();
    healthyKeyboardDrainsQueuedEscape();
    keyboardRetryRechecksEscape();
    retryAfterActivationFailure();
    persistentInstallFailure();
    releaseWhileInstalling();
    failedDisarmPreservesTerminalEvent();
    heldEscapeSurvivesRecovery();
    preexistingEscapeStaysWithForeground();
    motionDoesNotQueryNativeState();
    return 0;
}
