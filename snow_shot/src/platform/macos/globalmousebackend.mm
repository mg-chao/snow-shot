#include "snow_shot/platform/applicationqos.h"
#include "globalmousetaps_p.h"

#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>

#include <QDesktopServices>
#include <QGuiApplication>
#include <QMutex>
#include <QMutexLocker>
#include <QThread>
#include <QUrl>
#include <atomic>
#include <deque>
#include <utility>
#include <vector>

namespace snow_shot::presentation {
namespace {
using Status = GlobalMousePermissionState::Status;
using TapSource = detail::MacGlobalMouseTapSet::Source;
constexpr auto sessionInputState = kCGEventSourceStateCombinedSessionState;

detail::MacGlobalMouseApi nativeApi() {
    return {
        [] { return CGPreflightListenEventAccess(); },
        [] { return AXIsProcessTrusted(); },
        [](CGEventMask mask, CGEventTapCallBack callback, void* context) {
            return CGEventTapCreate(kCGSessionEventTap, kCGHeadInsertEventTap,
                                    kCGEventTapOptionDefault, mask, callback, context);
        },
        [](CFMachPortRef tap, bool enabled) { CGEventTapEnable(tap, enabled); },
        [](CFMachPortRef tap) { return CGEventTapIsEnabled(tap); },
        [] {
            // Keep recovery in the same input domain as the session tap. This
            // includes HID devices and input posted by remote/accessibility tools.
            detail::MacGlobalMouseInputState state;
            for (unsigned i = 0; i < detail::macMouseButtonCount; ++i) {
                if (CGEventSourceButtonState(sessionInputState, static_cast<CGMouseButton>(i))) {
                    state.buttons |= static_cast<Qt::MouseButton>(quint32{1} << i);
                }
            }
            state.modifierFlags = CGEventSourceFlagsState(sessionInputState);
            state.escapeDown = CGEventSourceKeyState(sessionInputState, 53);
            return state;
        },
        []() -> std::optional<QPointF> {
            CGEventRef event = CGEventCreate(nullptr);
            if (!event)
                return std::nullopt;
            const CGPoint point = CGEventGetLocation(event);
            CFRelease(event);
            return QPointF(point.x, point.y);
        },
        [] {
            // Request one missing permission at a time, only after a user action.
            if (!CGPreflightListenEventAccess()) {
                static_cast<void>(CGRequestListenEventAccess());
            } else if (!AXIsProcessTrusted()) {
                const void* keys[] = {kAXTrustedCheckOptionPrompt};
                const void* values[] = {kCFBooleanTrue};
                CFDictionaryRef options = CFDictionaryCreate(kCFAllocatorDefault, keys, values, 1,
                                                             &kCFTypeDictionaryKeyCallBacks,
                                                             &kCFTypeDictionaryValueCallBacks);
                static_cast<void>(AXIsProcessTrustedWithOptions(options));
                if (options)
                    CFRelease(options);
            }
        },
        [](bool listen) {
            QDesktopServices::openUrl(
                QUrl(listen ? QStringLiteral("x-apple.systempreferences:com.apple.preference."
                                             "security?Privacy_ListenEvent")
                            : QStringLiteral("x-apple.systempreferences:com.apple.preference."
                                             "security?Privacy_Accessibility")));
        },
        [] {
            CFDictionaryRef session = CGSessionCopyCurrentDictionary();
            if (!session)
                return false;
            const bool active =
                CFDictionaryGetValue(session, kCGSessionOnConsoleKey) == kCFBooleanTrue;
            CFRelease(session);
            return active;
        }};
}

class MacOSGlobalMouseBackend final : public QObject, public GlobalMouseBackend {
  public:
    explicit MacOSGlobalMouseBackend(detail::MacGlobalMouseApi native, bool observeSession)
        : api(std::move(native)), nativeSession(observeSession) {
        if (!nativeSession)
            return;
        auto* workspaceCenter = NSWorkspace.sharedWorkspace.notificationCenter;
        for (NSNotificationName name :
             {NSWorkspaceWillSleepNotification, NSWorkspaceSessionDidResignActiveNotification,
              NSWorkspaceDidWakeNotification, NSWorkspaceSessionDidBecomeActiveNotification}) {
            const bool inactive = name == NSWorkspaceWillSleepNotification ||
                                  name == NSWorkspaceSessionDidResignActiveNotification;
            observers.push_back([workspaceCenter
                addObserverForName:name
                            object:nil
                             queue:NSOperationQueue.mainQueue
                        usingBlock:^(NSNotification*) {
                          QMetaObject::invokeMethod(
                              this, [this, inactive] { sessionChanged(inactive); },
                              Qt::QueuedConnection);
                        }]);
        }
        displayObserver = [NSNotificationCenter.defaultCenter
            addObserverForName:NSApplicationDidChangeScreenParametersNotification
                        object:nil
                         queue:NSOperationQueue.mainQueue
                    usingBlock:^(NSNotification*) {
                      QMetaObject::invokeMethod(
                          this,
                          [this] {
                              submit([this] {
                                  interrupt();
                                  updateSubscriptions();
                              });
                          },
                          Qt::QueuedConnection);
                    }];
    }
    ~MacOSGlobalMouseBackend() override {
        for (id observer : observers)
            [NSWorkspace.sharedWorkspace.notificationCenter removeObserver:observer];
        if (displayObserver)
            [NSNotificationCenter.defaultCenter removeObserver:displayObserver];
        stop();
    }

    void setStateHandler(StateHandler handler) override {
        QMutexLocker lock(&mutex);
        stateHandler = std::move(handler);
    }
    GlobalMousePermissionState permissionState() const override {
        QMutexLocker lock(&mutex);
        return state;
    }
    void start(Handler handler, FailureHandler failure) override {
        if (thread && thread->isRunning())
            return;
        if (thread) {
            thread->wait();
            thread.reset();
        }
        onEvent = std::move(handler);
        Q_UNUSED(failure);
        if (nativeSession && QGuiApplication::platformName() != u"cocoa") {
            publish({Status::Unavailable});
            return;
        }
        stopping = false;
        thread.reset(QThread::create([this] { run(); }));
        snow_shot::platform::configureApplicationQoSThread(thread.get());
        thread->start();
    }
    void stop() override {
        stopping = true;
        {
            QMutexLocker lock(&mutex);
            wakeLocked();
        }
        if (thread && QThread::currentThread() == thread.get())
            return;
        if (thread) {
            thread->wait();
            thread.reset();
        }
        QMutexLocker lock(&mutex);
        commands.clear();
        onEvent = {};
    }
    bool shortcutKeyDown(quint32 position) const override {
        const auto key = static_cast<CGKeyCode>(position);
        return CGEventSourceKeyState(sessionInputState, key) ||
               (key == 36 && CGEventSourceKeyState(sessionInputState, 76)); // Both Enter keys.
    }

    void configure(const GlobalMouseConfiguration& value) override {
        QMutexLocker lock(&mutex);
        desired = value;
        configurationPending = true;
        wakeLocked();
    }
    void cancel(quint64 id) override {
        submit([this, id] {
            input.cancel(id);
            updateSubscriptions();
        });
    }
    void beginButtonDrag(settings::SettingsGlobalMouseAction action) override {
        // Sample at the GUI press, not after queued work may see a release.
        if (!thread || !thread->isRunning() || !api.inputState().buttons.testFlag(Qt::LeftButton)) {
            return;
        }
        const auto startPosition = api.cursor();
        if (!startPosition)
            return;
        submit([this, action, startPosition] {
            if (!configuration.allows(action))
                return;
            reconcile(true);
            if (!taps.installed() || failed)
                return;
            const auto begin = input.beginPreview(action, *startPosition);
            if (!begin.event || !dispatch(begin))
                return;
            // Qt may have already delivered the real up before the worker armed.
            if (!api.inputState().buttons.testFlag(Qt::LeftButton))
                dispatch(input.finishPreview(api.cursor().value_or(*startPosition)));
        });
    }
    void setPermissionRefreshHandler(std::function<void()> handler) override {
        QMutexLocker lock(&mutex);
        permissionRefreshHandler = std::move(handler);
    }
    void usePermissionSnapshot(bool listen, bool accessibility) override {
        const int value = (listen ? 1 : 0) | (accessibility ? 2 : 0);
        // Preserve a revocation even if access is restored before the worker wakes.
        if (sharedPermissions.exchange(value) != value ||
            permissionState().status == Status::Unavailable)
            submit([this, value] { reconcile(false, value); });
    }
    void refreshPermission() override {
        refreshSharedPermissions();
        submit([this] { reconcile(); });
    }
    void requestPermission() override {
        api.requestAccess();
        refreshPermission();
    }
    void openPermissionSettings() override {
        api.openSettings(!api.listenAccess());
    }

  private:
    void emitEvent(const std::optional<GlobalMouseDragEvent>& event) {
        if (event && onEvent) {
            auto translated = *event;
            translated.coordinateSpace = GlobalMouseCoordinateSpace::DesktopPoints;
            onEvent(translated);
        }
    }

    void interrupt() {
        emitEvent(input.interrupt());
    }

    void retire() {
        taps.close();
        input.reset();
        beginActivationHold({});
        failed = false;
    }

    void unavailable() {
        // Give the central permission service one chance to refresh and retry
        // this failure. A persistent failure must never create a refresh loop.
        const bool firstFailure = !std::exchange(failed, true);
        taps.retain(input.subscriptions(false));
        beginActivationHold(input.maskedModifiers());
        publish({Status::Unavailable, true, true, false});
        if (firstFailure)
            refreshSharedPermissions();
    }

    void updateSubscriptions() {
        const auto wanted = input.subscriptions(!failed && !configuration.bindings.isEmpty());
        if (wanted == taps.subscriptions())
            return;
        if (failed) {
            taps.retain(wanted);
        } else if (!taps.installed()) {
            // A late UI acknowledgement cannot install listeners without permission.
            return;
        } else if (!taps.apply(wanted)) {
            unavailable();
        } else if (!wanted.buttons) {
            publish({Status::Ready, true, true, false});
        }
    }

    // A new claim is conditional on arming both filters. All other results
    // belong to a published gesture and must survive any cleanup failure.
    bool dispatch(const GlobalMouseInputResult& result) {
        const bool begin = result.event && result.event->kind == GlobalMouseDragEvent::Kind::Begin;
        if (begin) {
            if (!taps.apply(input.subscriptions(true))) {
                input.rejectBegin();
                unavailable();
                return false;
            }
        } else {
            updateSubscriptions();
        }
        const auto held = input.maskedModifiers();
        if (held != heldActivationModifiers())
            beginActivationHold(held);
        emitEvent(result.event);
        return true;
    }

    bool synchronizeTaps(bool listenForPress, detail::MacMouseStreams interrupted) {
        if (interrupted.any()) {
            // Restore delivery before sampling so a release during repair is
            // either in the snapshot or queued on the repaired stream.
            const bool restored = taps.apply(input.subscriptions(listenForPress));
            input.resynchronize(api.inputState(), interrupted);
            beginActivationHold(input.maskedModifiers());
            if (!restored)
                return false;
        }
        // Retiring missed releases may have made some filters unnecessary.
        const auto wanted = input.subscriptions(listenForPress);
        return wanted == taps.subscriptions() || taps.apply(wanted);
    }

    void recover(TapSource source) {
        if (!synchronizeTaps(!configuration.bindings.isEmpty(), taps.interruptions(source))) {
            unavailable();
        } else {
            refreshSharedPermissions();
        }
        // Resolve grants and port replacement after returning to Quartz.
        submit([this] { reconcile(); });
    }

    CGEventRef process(TapSource source, CGEventType type, CGEventRef event) {
        if (stopping)
            return event;
        if (type == kCGEventTapDisabledByTimeout || type == kCGEventTapDisabledByUserInput) {
            interrupt();
            recover(source);
            return event;
        }
        if (!event)
            return event;

        using Delivery = detail::MacGlobalMouseInput::ButtonDelivery;
        if (source == TapSource::Buttons && taps.subscriptions().pointer) {
            if (taps.canForwardButtons()) {
                // The downstream callback can arrive after tracking is disarmed.
                // Always remember this physical transition here, exactly once.
                input.recordButton(type, event);
                return event;
            }
            // The downstream port vanished. Balance the transition before a
            // session sample can retire its ownership. Never finish a lost drag.
            interrupt();
            const auto result = input.handle(type, event, {});
            recover(TapSource::Pointer);
            return result.consumed ? nullptr : event;
        }

        const auto delivery = source == TapSource::Pointer ? Delivery::Ordered : Delivery::Direct;
        static const GlobalMouseConfiguration disabled;
        const auto result = input.handle(type, event, failed ? disabled : configuration, delivery);
        return dispatch(result) && result.consumed ? nullptr : event;
    }

    void refreshSharedPermissions() {
        std::function<void()> refresh;
        {
            QMutexLocker lock(&mutex);
            refresh = permissionRefreshHandler;
        }
        if (sharedPermissions >= 0 && refresh)
            refresh();
    }

    void sessionChanged(bool inactive) {
        refreshSharedPermissions();
        submit([this, inactive] {
            suspended = inactive;
            reconcile();
        });
    }

    void reconcile(bool preview = false, std::optional<int> snapshot = std::nullopt) {
        const int cached = snapshot.value_or(sharedPermissions.load());
        const bool listen = cached >= 0 ? (cached & 1) != 0 : api.listenAccess();
        const bool accessibility = cached >= 0 ? (cached & 2) != 0 : api.accessibilityAccess();
        const bool inactive = suspended || (api.sessionActive && !api.sessionActive());
        if (inactive || !listen || !accessibility) {
            interrupt();
            retire();
            publish({inactive  ? Status::Suspended
                     : !listen ? Status::ListenRequired
                               : Status::AccessibilityRequired,
                     listen, accessibility, false});
            return;
        }
        const bool listenForPress = preview || !configuration.bindings.isEmpty();
        const auto wanted = input.subscriptions(listenForPress);
        const auto interrupted = wanted.buttons ? taps.interruptions() : detail::MacMouseStreams{};
        if (wanted.buttons && !taps.installed()) {
            if (!taps.install(wanted)) {
                unavailable();
                return;
            }
        } else if (interrupted.any()) {
            interrupt();
        }
        if (!synchronizeTaps(listenForPress, interrupted)) {
            unavailable();
            return;
        }
        failed = false;
        publish({Status::Ready, true, true, taps.subscriptions().buttons});
    }

    void publish(GlobalMousePermissionState value) {
        StateHandler handler;
        {
            QMutexLocker lock(&mutex);
            if (state == value)
                return;
            state = value;
            handler = stateHandler;
        }
        if (handler)
            handler(value);
    }

    void wakeLocked() {
        if (loop) {
            CFRunLoopSourceSignal(commandWake);
            CFRunLoopWakeUp(loop);
        }
    }

    void submit(std::function<void()> command) {
        QMutexLocker lock(&mutex);
        if (stopping)
            return;
        commands.push_back(std::move(command));
        wakeLocked();
    }

    void drainCommands() {
        if (stopping) {
            CFRunLoopStop(CFRunLoopGetCurrent());
            return;
        }
        std::deque<std::function<void()>> batch;
        bool refreshListener = false;
        {
            QMutexLocker lock(&mutex);
            if (configurationPending) {
                const bool wasEmpty = configuration.bindings.isEmpty();
                configuration = desired;
                configurationPending = false;
                refreshListener = failed || wasEmpty != configuration.bindings.isEmpty();
            }
            batch.swap(commands);
        }
        if (refreshListener)
            reconcile();
        for (auto& command : batch) {
            if (stopping)
                break;
            command();
        }
        if (stopping)
            CFRunLoopStop(CFRunLoopGetCurrent());
    }

    void run() {
        @autoreleasepool {
            CFRunLoopSourceContext context{};
            context.info = this;
            context.perform = [](void* data) {
                @autoreleasepool {
                    static_cast<MacOSGlobalMouseBackend*>(data)->drainCommands();
                }
            };
            const auto source = CFRunLoopSourceCreate(nullptr, 0, &context);
            if (!source) {
                publish({Status::Unavailable});
                return;
            }
            const auto current = CFRunLoopGetCurrent();
            CFRunLoopAddSource(current, source, kCFRunLoopCommonModes);
            {
                QMutexLocker lock(&mutex);
                loop = current;
                commandWake = source;
                configuration = desired;
                configurationPending = false;
                if (!commands.empty())
                    CFRunLoopSourceSignal(source);
            }
            suspended = false;
            if (!stopping)
                reconcile();
            // The command source handles configuration, permissions and stop.
            // Ordinary input never returns through a command or polling loop.
            if (!stopping)
                CFRunLoopRun();
            interrupt();
            retire();
            publish({Status::Unknown});
            {
                QMutexLocker lock(&mutex);
                loop = nullptr;
                commandWake = nullptr;
                commands.clear();
            }
            CFRunLoopRemoveSource(current, source, kCFRunLoopCommonModes);
            CFRelease(source);
        }
    }

    detail::MacGlobalMouseApi api;
    const bool nativeSession;
    std::vector<id> observers;
    id displayObserver = nil;
    mutable QMutex mutex;
    GlobalMousePermissionState state;
    StateHandler stateHandler;
    std::function<void()> permissionRefreshHandler;
    std::atomic_int sharedPermissions{-1};
    GlobalMouseConfiguration desired;
    bool configurationPending = false;
    std::deque<std::function<void()>> commands;
    CFRunLoopRef loop = nullptr;              // Protected by mutex, valid until the worker exits.
    CFRunLoopSourceRef commandWake = nullptr; // Protected by mutex.
    std::unique_ptr<QThread> thread;
    std::atomic_bool stopping{true};
    Handler onEvent;

    // Everything below is confined to the event-tap thread.
    GlobalMouseConfiguration configuration;
    detail::MacGlobalMouseInput input;
    bool suspended = false;
    bool failed = false;
    detail::MacGlobalMouseTapSet taps{api,
                                      [this](TapSource source, CGEventType type, CGEventRef event) {
                                          return process(source, type, event);
                                      }};
};
} // namespace

detail::MacGlobalMouseApi detail::nativeMacGlobalMouseApi() {
    return nativeApi();
}

std::unique_ptr<GlobalMouseBackend> detail::createMacGlobalMouseBackend(MacGlobalMouseApi api) {
    return std::make_unique<MacOSGlobalMouseBackend>(std::move(api), false);
}
std::unique_ptr<GlobalMouseBackend> createMacOSGlobalMouseBackend() {
    return std::make_unique<MacOSGlobalMouseBackend>(nativeApi(), true);
}
} // namespace snow_shot::presentation
