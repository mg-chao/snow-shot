// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/platform/focusedwindowmonitor.h"
#include "../src/platform/focusedwindowrules_p.h"

#include <QCoreApplication>
#include <QPointer>
#include <array>
#include <cstdlib>
#include <iostream>
#include <utility>

#ifdef Q_OS_WIN
#include "../src/platform/windows/focusedfullscreenwindow_p.h"
#include "../src/platform/windows/focusedwindowobserver_p.h"
#elif defined(Q_OS_MACOS)
#import <AppKit/AppKit.h>
#endif

namespace {
using snow_shot::platform::FocusedWindowMonitor;
using snow_shot::platform::FocusedWindowObserver;
using snow_shot::platform::FocusedWindowRules;
using snow_shot::platform::FullscreenWindowFilter;
using snow_shot::platform::WindowMatch;

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

void focusedWindowRulesUseOneExternalWindow() {
    using snow_shot::platform::applicationPathKey;
    using snow_shot::platform::detail::matchesFocusedWindowRules;
    using Filter = FullscreenWindowFilter;
    const auto own = QCoreApplication::applicationPid();
    const auto external = own + 1;
#ifdef Q_OS_WIN
    const QString chosen = QStringLiteral("C:/Work/Editor.exe");
    const QString running = QStringLiteral("c:\\Work\\EDITOR.EXE");
    const QString moved = QStringLiteral("D:/Work/Editor.exe");
#else
    const QString chosen = QStringLiteral("/Applications/Editor.app");
    const QString running = chosen;
    const QString moved = QStringLiteral("/Volumes/Work/Editor.app");
#endif
    const QSet<QString> apps{applicationPathKey(chosen)};
    int pathReads = 0;
    int windowChecks = 0;
    int focusChecks = 0;
    Filter requested = Filter::None;
    bool visible = true;
    bool stillFocused = true;
    const auto probe = [&](qint64 process, const QString& path, const FocusedWindowRules& rules) {
        pathReads = windowChecks = focusChecks = 0;
        return matchesFocusedWindowRules(
            process, rules,
            [&] {
                ++pathReads;
                return path;
            },
            [&](Filter required) {
                ++windowChecks;
                requested = required;
                return visible;
            },
            [&] {
                ++focusChecks;
                return stillFocused;
            });
    };
    for (const auto filter : {Filter::None, Filter::AllWindows, Filter::GameWindows}) {
        const FocusedWindowRules rules{filter, apps};
        require(probe(external, running, rules) == WindowMatch::Matched && pathReads == 1 &&
                    windowChecks == 1 && requested == Filter::None && focusChecks == 1,
                "listed applications require visibility and stable focus only");
        for (const auto& path : {moved, QString()}) {
            const bool matched = probe(external, path, rules) == WindowMatch::Matched;
            require(pathReads == 1 && matched == (filter != Filter::None) &&
                        (matched ? windowChecks == 1 && requested == filter && focusChecks == 1
                                 : windowChecks == 0 && focusChecks == 1),
                    "moved or inaccessible applications qualify only under the fullscreen rule");
        }
        const bool fullscreen = probe(external, running, {filter, {}}) == WindowMatch::Matched;
        require(pathReads == 0 && fullscreen == (filter != Filter::None) &&
                    (fullscreen ? requested == filter : windowChecks == 0),
                "an empty application list never needs the application path");
        stillFocused = false;
        require(probe(external, running, rules) == WindowMatch::Stale && focusChecks == 1 &&
                    probe(external, moved, rules) == WindowMatch::Stale,
                "discard matches if focus changed before completing either check");
        stillFocused = true;
        visible = false;
        require(probe(external, running, rules) == WindowMatch::Unmatched && windowChecks == 1 &&
                    focusChecks == 1,
                "a listed application without a visible window cannot suppress input");
        visible = true;
        for (const auto process : {own, qint64(0)})
            require(probe(process, running, rules) == WindowMatch::Unmatched && pathReads == 0 &&
                        windowChecks == 0,
                    "ignore Snow Shot and absent foreground processes before native lookups");
    }
}

void fullscreenBoundsRespectTheTargetDisplay() {
    using snow_shot::platform::focusedWindowCoversDisplay;
    const QRectF first(0, 0, 1728, 1117);
    const QRectF second(1728, 0, 1920, 1080);
    require(focusedWindowCoversDisplay(second, second) &&
                !focusedWindowCoversDisplay(second, first),
            "monitor-scoped fullscreen detection ignores another monitor");
    require(!focusedWindowCoversDisplay({0, 0, 1728, 1069}, first),
            "a maximized window excluding the taskbar is not fullscreen");
    require(focusedWindowCoversDisplay({1727.5, 0.5, 1920, 1079}, second) &&
                !focusedWindowCoversDisplay({0, 0, 1726, 1117}, first),
            "fullscreen detection accepts at most one point of edge rounding");
    require(!focusedWindowCoversDisplay({}, first) && !focusedWindowCoversDisplay(first, {}),
            "missing bounds cannot be fullscreen");
}

void foregroundAndToolbarShareNativeObservation() {
    using Watch = snow_shot::platform::FocusedWindowWatch;
    struct Observer final : FocusedWindowObserver {
        bool covered = false;
        bool geometry = false;
        bool refreshTarget(bool track) override {
            geometry = track;
            return covered;
        }
    };
    int subscriptions = 0;
    QPointer<Observer> observer;
    FocusedWindowMonitor monitor([&] {
        ++subscriptions;
        auto source = std::make_unique<Observer>();
        observer = source.get();
        return source;
    });
    Watch apps(monitor);
    Watch toolbar(monitor);
    int appsChecked = 0;
    int screensChecked = 0;
    QObject::connect(&apps, &Watch::refreshRequested, [&] { ++appsChecked; });
    QObject::connect(&toolbar, &Watch::refreshRequested, [&] { ++screensChecked; });
    apps.setMode(Watch::Mode::Foreground);
    auto* poll = monitor.findChild<QTimer*>(QStringLiteral("focusedWindowPoll"));
    require(observer && !observer->geometry && poll && poll->interval() == 1000,
            "partial native event coverage retains a one-second fallback");
    toolbar.setMode(Watch::Mode::Geometry);
    require(subscriptions == 1 && observer->geometry, "one subscription serves both consumers");
    observer->geometryChanged();
    require(!apps.findChild<QTimer*>()->isActive() && toolbar.findChild<QTimer*>()->isActive(),
            "application-only rules ignore geometry changes");
    observer->foregroundChanged();
    apps.consumePending();
    QCoreApplication::processEvents();
    require(appsChecked == 0 && screensChecked == 1,
            "a synchronous shortcut check cannot consume the toolbar refresh");
    observer->covered = true;
    require(QMetaObject::invokeMethod(poll, "timeout", Qt::DirectConnection) && appsChecked == 1 &&
                screensChecked == 2 && poll->interval() == 3000,
            "restored native coverage switches to the slower watchdog");
    toolbar.setMode(Watch::Mode::Off);
    require(observer && !observer->geometry && poll->isActive(), "release unused geometry hooks");
    apps.setMode(Watch::Mode::Off);
    require(!observer && !poll->isActive(), "the last subscriber releases the native observer");
}

#ifdef Q_OS_WIN
void windowsFocusedWindowEventsFollowTheForegroundThread() {
    using namespace snow_shot::platform::windows::detail;
    struct Hook {
        DWORD event = 0;
        DWORD thread = 0;
        WINEVENTPROC callback = nullptr;
        bool removed = false;

        HWINEVENTHOOK handle() {
            return reinterpret_cast<HWINEVENTHOOK>(this);
        }
        void send(HWND window, LONG object = OBJID_WINDOW, LONG child = CHILDID_SELF) {
            callback(handle(), event, window, object, child, thread, 0);
        }
    };
    // The Win32 functions have no context parameter.
    static struct {
        HWND window = nullptr;
        DWORD process = 0;
        DWORD thread = 0;
        bool failNextHook = false;
        std::array<Hook, 3> hooks;
        size_t installed = 0;
    } desktop;
    desktop = {};
    FocusedWindowApi api;
    api.foregroundWindow = [] { return desktop.window; };
    api.windowThreadProcessId = [](HWND window, DWORD* process) {
        require(window == desktop.window, "query the current foreground window");
        *process = desktop.process;
        return desktop.thread;
    };
    api.setWinEventHook = [](DWORD first, DWORD last, HMODULE module, WINEVENTPROC callback,
                             DWORD process, DWORD thread, DWORD flags) {
        require(first == last && !module && !process && flags == WINEVENT_OUTOFCONTEXT &&
                    desktop.installed < desktop.hooks.size(),
                "subscribe to individual out-of-context events without skipping own focus");
        if (std::exchange(desktop.failNextHook, false))
            return static_cast<HWINEVENTHOOK>(nullptr);
        auto& hook = desktop.hooks[desktop.installed++];
        hook = {first, thread, callback};
        return hook.handle();
    };
    api.unhookWinEvent = [](HWINEVENTHOOK handle) -> BOOL {
        auto* hook = reinterpret_cast<Hook*>(handle);
        require(!hook->removed, "each hook must be released exactly once");
        hook->removed = true;
        return TRUE;
    };

    int focusChanges = 0;
    int geometryChanges = 0;
    desktop.failNextHook = true;
    auto observer = observeFocusedWindow(api);
    require(desktop.installed == 0, "simulate an unavailable foreground hook");
    desktop.failNextHook = true;
    require(!observer->refreshTarget(false), "report lost foreground coverage to the watchdog");
    QObject::connect(observer.get(), &FocusedWindowObserver::foregroundChanged,
                     [&] { ++focusChanges; });
    QObject::connect(observer.get(), &FocusedWindowObserver::geometryChanged,
                     [&] { ++geometryChanges; });
    auto& [focus, geometry, replacement] = desktop.hooks;
    observer->refreshTarget(true);
    require(desktop.installed == 1 && focus.event == EVENT_SYSTEM_FOREGROUND && !focus.thread,
            "a missing foreground window must not install a desktop-wide location hook");

    const auto first = reinterpret_cast<HWND>(&focus);
    const auto second = reinterpret_cast<HWND>(&geometry);
    desktop.window = first;
    desktop.thread = 42;
    desktop.process = GetCurrentProcessId() + 1;
    observer->refreshTarget(false);
    require(desktop.installed == 1, "app-only matching needs no position hook");
    desktop.failNextHook = true;
    require(!observer->refreshTarget(true) && desktop.installed == 1,
            "report a failed geometry hook even with foreground notifications");
    require(observer->refreshTarget(true), "recover a failed hook on the same foreground thread");
    require(desktop.installed == 2 && geometry.event == EVENT_OBJECT_LOCATIONCHANGE &&
                geometry.thread == desktop.thread,
            "track location changes only on the current external window's thread");
    geometry.send(first, OBJID_CARET);
    geometry.send(first, OBJID_WINDOW, 1);
    geometry.send(second);
    require(geometryChanges == 0, "ignore carets, child objects and background windows");
    desktop.window = second;
    observer->refreshTarget(true);
    geometry.send(first);
    geometry.send(second);
    require(geometryChanges == 1 && desktop.installed == 2,
            "switch targets on the same thread without reinstalling the hook");
    ++desktop.thread;
    observer->refreshTarget(true);
    require(geometry.removed && desktop.installed == 3 && replacement.thread == desktop.thread,
            "a missed foreground change must retarget the location hook on the next sample");
    desktop.process = GetCurrentProcessId();
    focus.send(second);
    observer->refreshTarget(true);
    require(focusChanges == 1 && replacement.removed && !focus.removed,
            "returning to Snow Shot preserves focus events and stops tracking geometry");
    observer.reset();
    require(focus.removed, "release the foreground hook on teardown");
}

void windowsFullscreenMatchesMonitorBounds() {
    using snow_shot::platform::windows::detail::FullscreenWindowQueries;
    using snow_shot::platform::windows::detail::matchesFullscreenWindow;

    for (const RECT& monitor : {RECT{0, 0, 1920, 1080}, RECT{-2560, -320, 0, 1120}}) {
        RECT window = monitor;
        bool windowAvailable = true;
        bool visibleFrameAvailable = false;
        int visibleFrameQueries = 0;
        const FullscreenWindowQueries queries{
            .windowBounds =
                [&](RECT& bounds) {
                    bounds = window;
                    return windowAvailable;
                },
            .visibleFrameBounds =
                [&](RECT& bounds) {
                    ++visibleFrameQueries;
                    bounds = monitor;
                    return visibleFrameAvailable;
                },
        };
        const auto matches = [&](LONG_PTR style) {
            return matchesFullscreenWindow(style, monitor, false, queries);
        };

        require(matches(WS_POPUP) && visibleFrameQueries == 0,
                "use matching window bounds without requesting the visible frame");
        require(matches(WS_POPUP | WS_MAXIMIZE), "allow a maximized borderless fullscreen window");
        require(!matches(WS_BORDER | WS_MAXIMIZE),
                "reject a maximized bordered window even when it fills the monitor");

        window = {monitor.left - 2, monitor.top + 2, monitor.right + 2, monitor.bottom - 2};
        require(matches(WS_POPUP), "allow a two-pixel difference on all four monitor edges");
        for (const auto edge : {&RECT::left, &RECT::top, &RECT::right, &RECT::bottom}) {
            window = monitor;
            window.*edge += 3;
            require(!matches(WS_POPUP), "reject any edge outside the two-pixel tolerance");
        }
        window = {monitor.left, monitor.top, monitor.right, monitor.bottom - 40};
        require(!matches(WS_POPUP), "reject a window that only fills the monitor work area");

        visibleFrameAvailable = true;
        window = {monitor.left - 8, monitor.top, monitor.right + 8, monitor.bottom + 8};
        require(matches(WS_POPUP), "use the visible frame when resize borders extend beyond it");
        windowAvailable = false;
        require(matches(WS_POPUP),
                "use the visible frame when the window rectangle is unavailable");
        visibleFrameAvailable = false;
        require(!matches(WS_POPUP), "require at least one available rectangle to match");
    }
}

void windowsFullscreenGameFallbackFollowsWindowFilter() {
    using snow_shot::platform::windows::detail::FullscreenWindowQueries;
    using snow_shot::platform::windows::detail::matchesFullscreenWindow;

    constexpr RECT monitor{0, 0, 1920, 1080};
    RECT window = monitor;
    bool knownGame = false;
    HRESULT result = S_OK;
    QUERY_USER_NOTIFICATION_STATE state = QUNS_RUNNING_D3D_FULL_SCREEN;
    int gameQueries = 0;
    int shellQueries = 0;
    const FullscreenWindowQueries queries{
        .windowBounds =
            [&](RECT& bounds) {
                bounds = window;
                return true;
            },
        .visibleFrameBounds = [](RECT&) { return false; },
        .isKnownGame =
            [&] {
                ++gameQueries;
                return knownGame;
            },
        .notificationState =
            [&](QUERY_USER_NOTIFICATION_STATE* queriedState) {
                ++shellQueries;
                *queriedState = state;
                return result;
            },
    };
    const auto matches = [&](bool gamesOnly, LONG_PTR style = WS_POPUP) {
        gameQueries = 0;
        shellQueries = 0;
        return matchesFullscreenWindow(style, monitor, gamesOnly, queries);
    };

    window.bottom -= 3;
    require(!matches(true) && gameQueries == 0 && shellQueries == 0,
            "require fullscreen geometry before checking any game signals");
    window = monitor;
    require(!matches(true, WS_BORDER | WS_MAXIMIZE) && gameQueries == 0 && shellQueries == 0,
            "the exclusive Direct3D state cannot admit a regular maximized window");
    require(matches(false) && gameQueries == 0 && shellQueries == 0,
            "all-window fullscreen mode skips both game checks");

    knownGame = true;
    state = QUNS_ACCEPTS_NOTIFICATIONS;
    require(matches(true) && gameQueries == 1 && shellQueries == 0,
            "a known borderless game does not need the exclusive Direct3D signal");

    knownGame = false;
    for (const auto otherState : {QUNS_ACCEPTS_NOTIFICATIONS, QUNS_BUSY, QUNS_PRESENTATION_MODE}) {
        state = otherState;
        require(!matches(true) && gameQueries == 1 && shellQueries == 1,
                "only exclusive Direct3D is sufficient when the game is unknown");
    }
    state = QUNS_RUNNING_D3D_FULL_SCREEN;
    result = E_FAIL;
    require(!matches(true) && gameQueries == 1 && shellQueries == 1,
            "a failed shell query cannot identify a game");
    result = S_OK;
    require(matches(true) && gameQueries == 1 && shellQueries == 1,
            "the exclusive Direct3D state identifies an otherwise unknown fullscreen game");
}

#elif defined(Q_OS_MACOS)
void macOSFocusedWindowNotifications() {
    @autoreleasepool {
        auto* workspace = NSWorkspace.sharedWorkspace;
        auto* center = workspace.notificationCenter;
        int changes = 0;
        auto observer = snow_shot::platform::createFocusedWindowObserver();
        QObject::connect(observer.get(), &FocusedWindowObserver::foregroundChanged,
                         [&] { ++changes; });
        [center postNotificationName:NSWorkspaceDidDeactivateApplicationNotification
                              object:workspace];
        [center postNotificationName:NSWorkspaceActiveSpaceDidChangeNotification object:nil];
        require(changes == 0, "ignore unrelated notifications and other senders");
        [center postNotificationName:NSWorkspaceDidActivateApplicationNotification
                              object:workspace];
        require(changes == 1, "observe activation through the shared workspace");
        [center postNotificationName:NSWorkspaceActiveSpaceDidChangeNotification object:workspace];
        require(changes == 2, "a fullscreen Space can change without app activation");
        observer.reset();
        [center postNotificationName:NSWorkspaceDidActivateApplicationNotification
                              object:workspace];
        [center postNotificationName:NSWorkspaceActiveSpaceDidChangeNotification object:workspace];
        require(changes == 2, "stop delivering workspace events after teardown");
    }
}

#endif
} // namespace

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    focusedWindowRulesUseOneExternalWindow();
    fullscreenBoundsRespectTheTargetDisplay();
    foregroundAndToolbarShareNativeObservation();
#ifdef Q_OS_WIN
    windowsFocusedWindowEventsFollowTheForegroundThread();
    windowsFullscreenMatchesMonitorBounds();
    windowsFullscreenGameFallbackFollowsWindowFilter();
#elif defined(Q_OS_MACOS)
    macOSFocusedWindowNotifications();
#endif
    return EXIT_SUCCESS;
}
