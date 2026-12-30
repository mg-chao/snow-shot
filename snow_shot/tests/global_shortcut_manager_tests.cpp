#include "snow_shot/platform/applicationpath.h"
#include "snow_shot/platform/focusedfullscreenwindow.h"
#include "../src/platform/focusedwindowrules_p.h"
#include "snow_shot/presentation/globalshortcutmanager.h"
#include "snow_shot/presentation/focusedinputcontroller.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/cloudsyncconfiguration.h"
#include "snow_shot/storage/settingsadapters.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QHash>
#include <QFile>
#include <QJsonArray>
#include <QPointer>
#include <QProcess>
#include <QProcessEnvironment>
#include <QSignalBlocker>
#include <QTemporaryDir>
#include <QTimer>

#ifdef Q_OS_MACOS
#include "../src/platform/macos/globalshortcutbackend_p.h"
#elif defined(Q_OS_WIN)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dwmapi.h>
#include "../src/platform/windows/globalshortcutbackend_p.h"
#endif

#include <array>
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <utility>

namespace {
using namespace snow_shot::presentation;
using snow_shot::platform::FocusedWindowMonitor;
using snow_shot::platform::FocusedWindowObserver;
using snow_shot::platform::FocusedWindowRules;
using snow_shot::platform::FullscreenWindowFilter;
using snow_shot::platform::WindowMatch;
namespace shortcuts = snow_shot::shortcuts;

WindowMatch windowMatch(bool matched) {
    return matched ? WindowMatch::Matched : WindowMatch::Unmatched;
}

constexpr std::array ALL_ACTIONS{
    GlobalShortcutAction::Screenshot,
    GlobalShortcutAction::ScreenshotDelay,
    GlobalShortcutAction::ScreenshotPinToScreen,
    GlobalShortcutAction::ScreenshotOcr,
    GlobalShortcutAction::ScreenshotOcrCopy,
    GlobalShortcutAction::ScreenshotTranslation,
    GlobalShortcutAction::ScreenshotScrolling,
    GlobalShortcutAction::ScreenshotCopy,
    GlobalShortcutAction::ScreenshotSave,
    GlobalShortcutAction::ScreenshotQuickSave,
    GlobalShortcutAction::ScreenshotPinWindowToScreen,
    GlobalShortcutAction::ScreenshotFullScreen,
    GlobalShortcutAction::ScreenshotFocusedWindow,
    GlobalShortcutAction::ScreenshotRepeatLastCapture,
    GlobalShortcutAction::ScreenRecord,
    GlobalShortcutAction::ScreenRecordCopy,
    GlobalShortcutAction::OpenScreenRecordingFolder,
    GlobalShortcutAction::OpenCaptureHistory,
    GlobalShortcutAction::OpenPinToScreenManagement,
    GlobalShortcutAction::RadialMenu,
    GlobalShortcutAction::GlobalCanvas,
    GlobalShortcutAction::StitchSelectedImages,
    GlobalShortcutAction::SplitSelectedImages,
    GlobalShortcutAction::EditSelectedImages,
    GlobalShortcutAction::CompressSelectedImages,
    GlobalShortcutAction::SwitchWindowGroup,
    GlobalShortcutAction::OpenSettings,
    GlobalShortcutAction::PinClipboardContent,
    GlobalShortcutAction::TranslateSelectedText,
#ifdef Q_OS_WIN
    GlobalShortcutAction::ToggleWindowUnderCursorAlwaysOnTop,
#endif
    GlobalShortcutAction::PinSelectedFiles,
    GlobalShortcutAction::RestoreLastClosedWindows,
    GlobalShortcutAction::HideShowAllWindows,
    GlobalShortcutAction::ToggleGlobalShortcuts,
    GlobalShortcutAction::ToggleGlobalMouse,
    GlobalShortcutAction::ToggleFocusedWindowRules,
};

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

class FakeBackend final : public GlobalShortcutBackend {
  public:
    void setActivationHandler(ActivationHandler value) override {
        handler = std::move(value);
    }

    void setAvailabilityChangedHandler(AvailabilityChangedHandler value) override {
        availabilityHandler = std::move(value);
    }

    GlobalShortcutValidationResult
    validateShortcut(const shortcuts::ShortcutBinding& binding) const override {
        const auto canonical = shortcuts::canonicalBinding(binding);
        return {canonical.portableText, !canonical.portableText.isEmpty(),
                canonical.portableText.isEmpty() ? GlobalShortcutFailureReason::InvalidShortcut
                                                 : GlobalShortcutFailureReason::None,
                canonical};
    }

    GlobalShortcutBackendResult
    registerShortcut(int id, const shortcuts::ShortcutBinding& binding) override {
        ++registerCalls;
        if (const auto failure = failures.constFind(binding.portableText);
            failure != failures.cend()) {
            return *failure;
        }
        registrations.insert(id, binding);
        return {true, GlobalShortcutFailureReason::None, 0};
    }

    void unregisterShortcut(int id) override {
        ++unregisterCalls;
        registrations.remove(id);
    }

    ActivationHandler handler;
    AvailabilityChangedHandler availabilityHandler;
    QHash<int, shortcuts::ShortcutBinding> registrations;
    QHash<QString, GlobalShortcutBackendResult> failures;
    int registerCalls = 0;
    int unregisterCalls = 0;
};

#ifdef Q_OS_WIN
bool activateNativeFixtureWindow(HWND window) {
    const DWORD currentThread = GetCurrentThreadId();
    const DWORD foregroundThread = GetWindowThreadProcessId(GetForegroundWindow(), nullptr);
    const bool attached = foregroundThread != 0 && foregroundThread != currentThread &&
                          AttachThreadInput(currentThread, foregroundThread, TRUE);
    SetForegroundWindow(window);
    if (attached)
        AttachThreadInput(currentThread, foregroundThread, FALSE);
    // Foreground activation across input queues is asynchronous; let the owner process it.
    DWORD_PTR ignored = 0;
    SendMessageTimeoutW(window, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, 2000, &ignored);
    return GetForegroundWindow() == window;
}

int runNativeFullscreenFixture() {
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSW windowClass{};
    windowClass.hInstance = GetModuleHandleW(nullptr);
    windowClass.lpszClassName = L"SnowShotFullscreenGameFixture";
    windowClass.hbrBackground = reinterpret_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    windowClass.lpfnWndProc = [](HWND window, UINT message, WPARAM first,
                                 LPARAM second) -> LRESULT {
        if (message == WM_TIMER || message == WM_CLOSE) {
            DestroyWindow(window);
            return 0;
        }
        if (message == WM_DESTROY) {
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(window, message, first, second);
    };
    if (!RegisterClassW(&windowClass))
        return 1;
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    if (!GetMonitorInfoW(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY), &monitor))
        return 1;
    const RECT frame = monitor.rcMonitor;
    const HWND window =
        CreateWindowExW(0, windowClass.lpszClassName, L"Fullscreen game filter test", WS_POPUP,
                        frame.left, frame.top, frame.right - frame.left, frame.bottom - frame.top,
                        nullptr, nullptr, windowClass.hInstance, nullptr);
    const HWND maximizedWindow = CreateWindowExW(
        0, windowClass.lpszClassName, L"Maximized window filter test", WS_OVERLAPPEDWINDOW,
        frame.left, frame.top, 640, 480, nullptr, nullptr, windowClass.hInstance, nullptr);
    if (!window || !maximizedWindow)
        return 1;
    SetTimer(window, 1, 15000, nullptr);
    ShowWindow(maximizedWindow, SW_SHOWMAXIMIZED);
    ShowWindow(window, SW_SHOW);
    SetWindowPos(window, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    UpdateWindow(window);
    activateNativeFixtureWindow(window);
    DwmFlush();
    std::cout << reinterpret_cast<quintptr>(window) << ' '
              << reinterpret_cast<quintptr>(maximizedWindow) << std::endl;
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return 0;
}

bool nativeInputSuppressionFollowsFocus(HWND fullscreenWindow, HWND maximizedWindow) {
    const snow_shot::storage::GlobalShortcutSettings settings;
    if (!settings.setFocusedWindowRulesEnabled(true) ||
        !settings.setFullscreenWindowFilter(QStringLiteral("all_windows")) ||
        !settings.setWindowDisableScope(
            {QStringLiteral("global_shortcuts"), QStringLiteral("global_mouse")})) {
        return false;
    }

    bool mouseSuppressed = false;
    FocusedWindowMonitor monitor;
    FocusedInputController focus(monitor);
    GlobalShortcutManager manager(std::make_unique<FakeBackend>(), &focus);
    QObject::connect(&focus, &FocusedInputController::mouseSuppressionChanged, &manager,
                     [&](bool active) { mouseSuppressed = active; });
    focus.initialize();
    manager.initialize();
    if (!manager.setShortcuts(GlobalShortcutAction::Screenshot, {QStringLiteral("Ctrl+F10")}))
        return false;

    // Only native events may satisfy this probe, even on a slow machine.
    const QSignalBlocker blockPoll(monitor.findChild<QTimer*>(QStringLiteral("focusedWindowPoll")));
    const auto suppressionMatches = [&](bool expected) {
        if (focus.shortcutsSuppressed() != expected) {
            QEventLoop loop;
            QObject::connect(&focus, &FocusedInputController::shortcutSuppressionChanged, &loop,
                             &QEventLoop::quit);
            QTimer::singleShot(2000, &loop, &QEventLoop::quit);
            loop.exec();
        }
        const auto bindings = manager.state(GlobalShortcutAction::Screenshot).bindings;
        return focus.shortcutsSuppressed() == expected && mouseSuppressed == expected &&
               !bindings.isEmpty() && bindings.first().registered == !expected;
    };
    if (!IsZoomed(maximizedWindow) || !suppressionMatches(true) ||
        !activateNativeFixtureWindow(maximizedWindow) || !suppressionMatches(false) ||
        !activateNativeFixtureWindow(fullscreenWindow) || !suppressionMatches(true))
        return false;

    RECT bounds{};
    if (!GetWindowRect(fullscreenWindow, &bounds))
        return false;
    const auto resize = [&](int inset) {
        return SetWindowPos(fullscreenWindow, nullptr, 0, 0, bounds.right - bounds.left - inset,
                            bounds.bottom - bounds.top - inset,
                            SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOZORDER) &&
               suppressionMatches(inset == 0) && GetForegroundWindow() == fullscreenWindow;
    };
    return resize(100) && resize(0);
}

bool nativeFullscreenGameClassificationProbe() {
    const auto previousDpi =
        SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    QTemporaryDir temporary(QCoreApplication::applicationDirPath() +
                            QStringLiteral("/native-game-filter-XXXXXX"));
    require(temporary.isValid(), "create native fullscreen fixture directory");
    const QString fixturePath = temporary.filePath(QStringLiteral("Fixture.exe"));
    const QString original = QCoreApplication::applicationFilePath();
    require(CreateHardLinkW(reinterpret_cast<const wchar_t*>(fixturePath.utf16()),
                            reinterpret_cast<const wchar_t*>(original.utf16()), nullptr) ||
                QFile::copy(original, fixturePath),
            "copy an isolated native fullscreen fixture executable");
    const HWND previousForeground = GetForegroundWindow();
    QProcess fixture;
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("PATH"), QCoreApplication::applicationDirPath() + u';' +
                                                   environment.value(QStringLiteral("PATH")));
    fixture.setProcessEnvironment(environment);
    fixture.start(fixturePath, {QStringLiteral("--native-fullscreen-fixture-child")});
    bool correct = fixture.waitForReadyRead(5000);
    if (!correct)
        std::cerr << "Fixture startup: " << fixture.errorString().toStdString() << ' '
                  << fixture.readAllStandardError().toStdString() << '\n';
    const auto handles = fixture.readLine().trimmed().split(' ');
    correct = correct && handles.size() == 2;
    const HWND window =
        correct ? reinterpret_cast<HWND>(static_cast<quintptr>(handles[0].toULongLong())) : nullptr;
    const HWND maximizedWindow =
        correct ? reinterpret_cast<HWND>(static_cast<quintptr>(handles[1].toULongLong())) : nullptr;
    correct = correct && IsWindow(window) != 0 && IsWindow(maximizedWindow) != 0;
    if (correct) {
        using snow_shot::platform::applicationPathKey;
        const auto matches = [](const FocusedWindowRules& rules) {
            return snow_shot::platform::createFocusedWindowMatcher()(rules) == WindowMatch::Matched;
        };
        const FocusedWindowRules all{FullscreenWindowFilter::AllWindows, {}};
        const FocusedWindowRules games{FullscreenWindowFilter::GameWindows, {}};
        const FocusedWindowRules listed{FullscreenWindowFilter::None,
                                        {applicationPathKey(fixturePath)}};
        const FocusedWindowRules other{FullscreenWindowFilter::None,
                                       {applicationPathKey(original)}};
        const bool focused = activateNativeFixtureWindow(window);
        const bool fullscreen = matches(all);
        const bool initiallyGame = matches(games);
        correct = focused && fullscreen && !initiallyGame && matches(listed) && !matches(other);
        if (!correct)
            std::cerr << "Fixture admission: focused=" << focused << " fullscreen=" << fullscreen
                      << " game=" << initiallyGame << '\n';
        QFile config(temporary.filePath(QStringLiteral("MicrosoftGame.config")));
        const QByteArray declaration =
            "<Game><ExecutableList><Executable Name=\"Fixture.exe\"/></ExecutableList></Game>";
        const bool written =
            config.open(QIODevice::WriteOnly) && config.write(declaration) == declaration.size();
        config.close();
        const bool declaredGame = matches(games);
        correct = correct && written && declaredGame;
        if (!written || !declaredGame)
            std::cerr << "Declared game: written=" << written << " game=" << declaredGame << '\n';
        correct = config.remove() && correct;
        correct = correct && matches(all) && !matches(games) &&
                  activateNativeFixtureWindow(maximizedWindow) && !matches(all) &&
                  matches(listed) && !matches(other) && activateNativeFixtureWindow(window);
        if (correct && !nativeInputSuppressionFollowsFocus(window, maximizedWindow)) {
            std::cerr << "input suppression must follow native focus and size changes\n";
            correct = false;
        }
        PostMessageW(window, WM_CLOSE, 0, 0);
    }
    if (!fixture.waitForFinished(5000)) {
        fixture.kill();
        fixture.waitForFinished();
        correct = false;
    }
    if (previousForeground && IsWindow(previousForeground))
        activateNativeFixtureWindow(previousForeground);
    if (previousDpi)
        SetThreadDpiAwarenessContext(previousDpi);
    if (!correct)
        std::cerr << "native fullscreen detection must track exact game metadata on the focused "
                     "external window\n";
    return correct;
}
#endif

int registrationId(const FakeBackend& backend, const QString& shortcut) {
    for (auto it = backend.registrations.cbegin(); it != backend.registrations.cend(); ++it) {
        if (it.value().portableText == shortcut) {
            return it.key();
        }
    }
    return 0;
}

void requireDisabled(const GlobalShortcutManager& manager, GlobalShortcutAction action,
                     const shortcuts::ShortcutBindingList& bindings) {
    const auto state = manager.state(action);
    require(state.status == GlobalShortcutStatus::Disabled && state.shortcuts == bindings &&
                state.bindings.size() == bindings.size() &&
                std::all_of(state.bindings.cbegin(), state.bindings.cend(),
                            [](const auto& binding) {
                                return !binding.registered &&
                                       binding.failureReason == GlobalShortcutFailureReason::None &&
                                       binding.nativeErrorCode == 0;
                            }),
            "disabled actions retain configured bindings without claiming native ownership");
}

void clearAll(GlobalShortcutManager& manager) {
    for (const GlobalShortcutAction action : ALL_ACTIONS) {
        require(manager.setShortcuts(action, {}), "clear global shortcut fixture");
    }
}

void remoteBindingsReconcileAsOneConfiguration() {
    constexpr auto first = GlobalShortcutAction::Screenshot;
    constexpr auto second = GlobalShortcutAction::ScreenshotCopy;
    const QString firstKey = QStringLiteral("global_shortcuts/screenshot");
    const QString secondKey = QStringLiteral("global_shortcuts/screenshot_copy");
    const shortcuts::ShortcutBindingList firstBindings{QStringLiteral("Ctrl+Shift+F15")};
    const shortcuts::ShortcutBindingList secondBindings{QStringLiteral("Ctrl+Shift+F16")};
    auto backend = std::make_unique<FakeBackend>();
    auto* native = backend.get();
    GlobalShortcutManager manager(std::move(backend));
    manager.initialize();
    clearAll(manager);
    require(manager.setShortcuts(first, firstBindings) &&
                manager.setShortcuts(second, secondBindings),
            "establish both shortcut owners before a swap");

    auto& store = snow_shot::storage::ApplicationStorage::instance().configuration();
    const auto firstValue = shortcuts::shortcutBindingsToJson(firstBindings);
    const auto secondValue = shortcuts::shortcutBindingsToJson(secondBindings);
    const QMap<QString, QJsonValue> swap{{firstKey, secondValue}, {secondKey, firstValue}};
    require(!snow_shot::storage::cloudSettingShortcutChangesValid(store.snapshot(),
                                                                  {{firstKey, secondValue}}) &&
                snow_shot::storage::cloudSettingShortcutChangesValid(store.snapshot(), swap),
            "shortcut conflict validation uses the final assignment of the whole swap");

    manager.setGlobalShortcutsEnabled(false);
    const int disabledRegistrationCalls = native->registerCalls;
    const auto observeSwap = QObject::connect(
        &manager, &GlobalShortcutManager::stateChanged, &manager,
        [&](GlobalShortcutAction action, const auto&) {
            if (action == first)
                require(manager.state(second).shortcuts == firstBindings,
                        "the first notification must expose both final shortcut owners");
        });
    require(store.setCloudSyncState({}, swap) && native->registerCalls == disabledRegistrationCalls,
            "remote bindings stay unregistered while global shortcuts are disabled");
    QObject::disconnect(observeSwap);
    requireDisabled(manager, first, secondBindings);
    requireDisabled(manager, second, firstBindings);

    native->failures.insert(secondBindings.front().portableText,
                            {false, GlobalShortcutFailureReason::AlreadyInUse, 1});
    manager.setGlobalShortcutsEnabled(true);
    require(manager.state(first).shortcuts == secondBindings &&
                !manager.state(first).bindings.front().registered &&
                store.value(firstKey) == secondValue &&
                manager.state(second).status == GlobalShortcutStatus::Registered,
            "external ownership leaves the cloud binding configured and independent bindings live");
    clearAll(manager);
}

void focusAndBindingChangesReconcileTogether() {
    constexpr auto action = GlobalShortcutAction::ScreenshotDelay;
    const auto enabled = QStringLiteral("global_shortcuts/disable_on_focused_fullscreen_window");
    const auto key = QStringLiteral("global_shortcuts/screenshot_delay");
    const shortcuts::ShortcutBindingList original{QStringLiteral("Ctrl+Shift+F15")};
    const shortcuts::ShortcutBindingList replacement{QStringLiteral("Ctrl+Shift+F16")};
    auto& store = snow_shot::storage::ApplicationStorage::instance().configuration();
    const auto previous = store.value(enabled);
    require(store.setValue(enabled, true), "start with shortcuts suppressed");
    FocusedWindowMonitor monitor(nullptr);
    FocusedInputController focus(monitor, [](const auto&) { return WindowMatch::Matched; });
    auto backend = std::make_unique<FakeBackend>();
    auto* native = backend.get();
    GlobalShortcutManager manager(std::move(backend), &focus);
    focus.initialize();
    manager.initialize();
    clearAll(manager);
    require(manager.setShortcuts(action, original), "assign a suppressed shortcut");
    requireDisabled(manager, action, original);

    QList<GlobalShortcutStatus> transitions;
    QObject::connect(&manager, &GlobalShortcutManager::stateChanged, &manager,
                     [&](GlobalShortcutAction changed, const auto& state) {
                         if (changed == action)
                             transitions.append(state.status);
                     });
    native->registerCalls = native->unregisterCalls = 0;
    require(store.setCloudSyncState({}, {{enabled, false}, {key, QJsonArray{}}}) &&
                transitions == QList{GlobalShortcutStatus::Unset} && !native->registerCalls &&
                !native->unregisterCalls,
            "releasing suppression and clearing a binding must never register the old shortcut");

    require(store.setValues({{enabled, true}, {key, shortcuts::shortcutBindingsToJson(original)}}),
            "restore suppression and the original binding together");
    requireDisabled(manager, action, original);
    transitions.clear();
    const auto replacementKey = replacement.first().portableText;
    native->failures.insert(replacementKey, {false, GlobalShortcutFailureReason::AlreadyInUse, 1});
    require(store.setValues(
                {{enabled, false}, {key, shortcuts::shortcutBindingsToJson(replacement)}}) &&
                transitions == QList{GlobalShortcutStatus::Failed} && native->registerCalls == 1 &&
                !native->unregisterCalls,
            "one explicit mixed edit must attempt only the final binding, exactly once");
    native->failures.clear();
    require(manager.setShortcuts(action, replacement) && native->registerCalls == 2 &&
                registrationId(*native, replacementKey),
            "a subsequent explicit edit of the same binding can retry the failed registration");

    require(store.setValue(enabled, true), "suppress before importing a snapshot");
    auto snapshot = store.snapshot();
    snapshot.insert(enabled, false);
    snapshot.remove(key);
    // The store reports supplied keys and restored defaults separately for a single import.
    const QSet<QString> supplied{enabled};
    transitions.clear();
    native->registerCalls = native->unregisterCalls = 0;
    require(store.applySnapshot(snapshot, 0, &supplied) &&
                transitions == QList{GlobalShortcutStatus::Unset} && !native->registerCalls &&
                !native->unregisterCalls,
            "the two import notifications must expose only the final shortcut assignment");
    require(store.setValue(enabled, previous), "restore focus settings after mixed edits");
}

void screenshotQuickActionShortcutsRegisterActivateAndPersist() {
    const std::array actions{GlobalShortcutAction::ScreenshotScrolling,
                             GlobalShortcutAction::ScreenshotSave,
                             GlobalShortcutAction::ScreenshotQuickSave,
                             GlobalShortcutAction::ScreenshotPinWindowToScreen};
    const std::array bindings{
        shortcuts::ShortcutBindingList{QStringLiteral("Ctrl+Alt+F9"), QStringLiteral("Shift+F9")},
        shortcuts::ShortcutBindingList{QStringLiteral("Ctrl+Alt+F10"), QStringLiteral("Shift+F10")},
        shortcuts::ShortcutBindingList{QStringLiteral("Ctrl+Alt+F11"), QStringLiteral("Shift+F11")},
        shortcuts::ShortcutBindingList{QStringLiteral("Ctrl+Alt+F12"),
                                       QStringLiteral("Shift+F12")}};
    {
        auto backend = std::make_unique<FakeBackend>();
        auto* input = backend.get();
        GlobalShortcutManager manager(std::move(backend));
        manager.initialize();
        clearAll(manager);
        QVector<GlobalShortcutAction> activated;
        QObject::connect(&manager, &GlobalShortcutManager::activated, &manager,
                         [&](GlobalShortcutAction action) { activated.append(action); });
        for (std::size_t i = 0; i < actions.size(); ++i) {
            const auto action = actions[i];
            require(manager.state(action).status == GlobalShortcutStatus::Unset,
                    "optional screenshot hotkeys start unset");
            require(manager.setShortcuts(action, bindings[i]) &&
                        manager.state(action).status == GlobalShortcutStatus::Registered &&
                        manager.state(action).bindings.size() == 2,
                    "both screenshot hotkey bindings register");
            for (auto it = input->registrations.cbegin(); it != input->registrations.cend(); ++it) {
                if (bindings[i].contains(it.value()))
                    input->handler(it.key());
            }
            require(activated.count(action) == 2,
                    "each binding activates its own screenshot action");
        }
        require(!manager.validateShortcut(actions[1], bindings[0].first()).supported,
                "screenshot actions participate in global hotkey conflict detection");
    }
    GlobalShortcutManager restored(std::make_unique<FakeBackend>());
    restored.initialize();
    const snow_shot::storage::GlobalShortcutSettings settings;
    require(settings.bindings(GlobalShortcutAction::ScreenshotScrolling) == bindings[0] &&
                settings.bindings(GlobalShortcutAction::ScreenshotSave) == bindings[1] &&
                settings.bindings(GlobalShortcutAction::ScreenshotQuickSave) == bindings[2] &&
                settings.bindings(GlobalShortcutAction::ScreenshotPinWindowToScreen) == bindings[3],
            "screenshot actions persist under distinct settings keys");
    for (std::size_t i = 0; i < actions.size(); ++i) {
        require(restored.state(actions[i]).shortcuts == bindings[i] &&
                    restored.state(actions[i]).status == GlobalShortcutStatus::Registered,
                "screenshot hotkeys register again after manager reload");
        require(restored.setShortcuts(actions[i], {}) &&
                    restored.state(actions[i]).status == GlobalShortcutStatus::Unset,
                "screenshot hotkeys can be cleared");
    }
}

void switchGroupShortcutPersistsAndReportsBinding() {
    constexpr auto action = GlobalShortcutAction::SwitchWindowGroup;
    const shortcuts::ShortcutBindingList keys{QStringLiteral("Ctrl+Alt+F8"),
                                              QStringLiteral("Shift+F9")};
    {
        auto backend = std::make_unique<FakeBackend>();
        auto* input = backend.get();
        GlobalShortcutManager manager(std::move(backend));
        manager.initialize();
        require(manager.state(action).shortcuts.isEmpty(), "switcher starts unset");
        require(manager.setShortcuts(action, keys), "set both switcher bindings");
        int received = 0;
        int actions = 0;
        QObject::connect(&manager, &GlobalShortcutManager::bindingActivated, &manager,
                         [&](GlobalShortcutAction a, int id) {
                             if (a == action)
                                 received = id;
                         });
        QObject::connect(&manager, &GlobalShortcutManager::activated, &manager,
                         [&](GlobalShortcutAction a) {
                             if (a == action)
                                 ++actions;
                         });
        for (auto it = input->registrations.cbegin(); it != input->registrations.cend(); ++it) {
            if (!keys.contains(it.value()))
                continue;
            input->handler(it.key());
            require(received == it.key(), "exact native binding is delivered");
        }
        require(actions == 2, "legacy activation remains once per press");
    }
    GlobalShortcutManager restored(std::make_unique<FakeBackend>());
    restored.initialize();
    require(restored.state(action).shortcuts == keys, "switcher bindings survive reload");
    require(restored.setShortcuts(action, {}), "clear switcher fixture");
}
#ifdef Q_OS_WIN
UINT observedModifiers = 0;
BOOL WINAPI fakeRegisterGroupShortcut(HWND, int, UINT modifiers, UINT) {
    observedModifiers = modifiers;
    return TRUE;
}
BOOL WINAPI fakeUnregisterGroupShortcut(HWND, int) {
    return TRUE;
}
void nativeGroupKeyStateUsesEveryShortcutKey() {
    QSet<int> down;
    bool available = true;
    WindowsHotKeyInputApi api;
    api.registerHotKey = fakeRegisterGroupShortcut;
    api.unregisterHotKey = fakeUnregisterGroupShortcut;
    api.keyState = [&](int key) { return static_cast<SHORT>(down.contains(key) ? 0x8000 : 0); };
    api.available = [&] { return available; };
    auto backend = createWindowsGlobalShortcutBackend(api);
    require(backend->registrationBatch()
                .add(123, {QStringLiteral("Ctrl+Alt+Shift+Meta+F8")})
                .registered,
            "register injectable shortcut");
    require((observedModifiers & MOD_NOREPEAT) != 0, "held keys do not repeat");
    for (int key : {VK_CONTROL, VK_MENU, VK_SHIFT, VK_LWIN, VK_RWIN, VK_F8}) {
        down = {key};
        require(backend->inputState(123)->anyShortcutKeyDown,
                "each required key alone keeps session alive");
    }
    std::array releaseOrder{VK_SHIFT, VK_CONTROL, VK_MENU, VK_F8};
    std::sort(releaseOrder.begin(), releaseOrder.end());
    do {
        down = {VK_SHIFT, VK_CONTROL, VK_MENU, VK_F8};
        for (int key : releaseOrder) {
            down.remove(key);
            require(backend->inputState(123)->anyShortcutKeyDown == !down.isEmpty(),
                    "every release ordering waits for the final shortcut key");
        }
    } while (std::next_permutation(releaseOrder.begin(), releaseOrder.end()));
    down = {VK_F9};
    require(!backend->inputState(123)->anyShortcutKeyDown, "unrelated key does not delay release");
    require(backend->registrationBatch().add(124, {QStringLiteral("F8")}).registered,
            "modifierless shortcut registers");
    down = {VK_CONTROL};
    require(!backend->inputState(124)->anyShortcutKeyDown,
            "unrelated modifiers do not hold a modifierless shortcut open");
    down = {VK_F8};
    require(backend->inputState(124)->anyShortcutKeyDown, "modifierless key is tracked");
    down = {VK_ESCAPE};
    require(backend->inputState(0)->escapeDown, "Escape observed without registration");
    available = false;
    require(!backend->inputState(123), "unobservable state is not release");
    available = true;
    backend->unregisterShortcut(123);
    require(!backend->inputState(123), "removed registration is unavailable");
}
#endif

void pinnedManagementShortcutCanBeAssignedAndRestored() {
    constexpr auto action = GlobalShortcutAction::OpenPinToScreenManagement;
    const shortcuts::ShortcutBinding binding{QStringLiteral("Ctrl+F8")};
    {
        auto backend = std::make_unique<FakeBackend>();
        auto* input = backend.get();
        GlobalShortcutManager manager(std::move(backend));
        manager.initialize();
        require(manager.state(action).status == GlobalShortcutStatus::Unset &&
                    manager.state(action).shortcuts.isEmpty(),
                "pinned management must have no default global hotkey");
        clearAll(manager);
        require(manager.setShortcuts(action, {binding}) &&
                    manager.state(action).status == GlobalShortcutStatus::Registered &&
                    input->registrations.size() == 1,
                "pinned management must register an assigned global hotkey");
        bool activated = false;
        QObject::connect(&manager, &GlobalShortcutManager::activated, &manager,
                         [&](GlobalShortcutAction received) { activated = received == action; });
        input->handler(input->registrations.constBegin().key());
        require(activated, "pinned management hotkey must dispatch its action");
    }
    auto backend = std::make_unique<FakeBackend>();
    GlobalShortcutManager restored(std::move(backend));
    restored.initialize();
    require(restored.state(action).status == GlobalShortcutStatus::Registered &&
                restored.state(action).shortcuts == shortcuts::ShortcutBindingList{binding},
            "pinned management hotkey must survive manager recreation");
    require(restored.setShortcuts(action, {}), "clear pinned management hotkey fixture");
}

void hideShowAllWindowsShortcutCanBeAssignedAndRestored() {
    constexpr auto action = GlobalShortcutAction::HideShowAllWindows;
    const shortcuts::ShortcutBinding binding{QStringLiteral("Ctrl+Alt+F8")};
    {
        auto backend = std::make_unique<FakeBackend>();
        auto* input = backend.get();
        GlobalShortcutManager manager(std::move(backend));
        manager.initialize();
        require(manager.state(action).status == GlobalShortcutStatus::Unset &&
                    manager.state(action).shortcuts.isEmpty(),
                "hide/show all windows must have no default global hotkey");
        clearAll(manager);
        require(manager.setShortcuts(action, {binding}) &&
                    manager.state(action).status == GlobalShortcutStatus::Registered &&
                    input->registrations.size() == 1,
                "hide/show all windows must register an assigned global hotkey");
        int activations = 0;
        QObject::connect(&manager, &GlobalShortcutManager::activated, &manager,
                         [&](GlobalShortcutAction received) {
                             require(received == action, "hide/show hotkey dispatches its action");
                             ++activations;
                         });
        input->handler(input->registrations.constBegin().key());
        require(activations == 1, "hide/show hotkey activates exactly once");
        require(snow_shot::storage::GlobalShortcutSettings().bindings(
                    GlobalShortcutAction::HideShowAllWindows) ==
                    shortcuts::ShortcutBindingList{binding},
                "hide/show bindings must persist through the typed settings adapter");
    }
    auto backend = std::make_unique<FakeBackend>();
    GlobalShortcutManager restored(std::move(backend));
    restored.initialize();
    require(restored.state(action).status == GlobalShortcutStatus::Registered &&
                restored.state(action).shortcuts == shortcuts::ShortcutBindingList{binding},
            "hide/show all windows hotkey must survive manager recreation");
    require(restored.setShortcuts(action, {}), "clear hide/show all windows hotkey fixture");
}

void hiddenFloatingToolsPreserveGlobalShortcuts() {
    namespace storage = snow_shot::storage;
    const storage::ScreenshotToolbarSettings settings;
    constexpr auto kind = storage::ScreenshotToolbarLayoutKind::FloatingTools;
    const auto original = settings.layout(kind);
    auto hidden = original;
    for (const auto& position : original.positions)
        hidden.hidden.append(position);
    hidden.positions.clear();
    constexpr std::array actions{
        GlobalShortcutAction::Screenshot,
        GlobalShortcutAction::ScreenshotDelay,
        GlobalShortcutAction::ScreenshotPinToScreen,
        GlobalShortcutAction::ScreenshotOcr,
        GlobalShortcutAction::ScreenshotOcrCopy,
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
        GlobalShortcutAction::ScreenshotTranslation,
#endif
        GlobalShortcutAction::ScreenshotScrolling,
        GlobalShortcutAction::ScreenRecord,
    };
    for (const bool initiallyHidden : {false, true}) {
        require(settings.setLayout(kind, initiallyHidden ? hidden : original),
                "configure initial floating layout");
        auto backend = std::make_unique<FakeBackend>();
        auto* input = backend.get();
        GlobalShortcutManager manager(std::move(backend));
        manager.initialize();
        clearAll(manager);
        QHash<int, GlobalShortcutAction> expected;
        for (const auto action : actions) {
            const shortcuts::ShortcutBinding binding{
                QStringLiteral("Ctrl+Alt+F%1").arg(expected.size() + 1)};
            require(manager.setShortcuts(action, {binding}), "configure floating action hotkey");
            for (auto it = input->registrations.cbegin(); it != input->registrations.cend(); ++it) {
                if (it.value() == binding)
                    expected.insert(it.key(), action);
            }
        }
        require(expected.size() == static_cast<qsizetype>(actions.size()),
                "register every floating action with a hotkey");
        const auto registered = input->registrations;
        const int registerCalls = input->registerCalls;
        const int unregisterCalls = input->unregisterCalls;
        int activations = 0;
        GlobalShortcutAction requested = GlobalShortcutAction::Screenshot;
        QObject::connect(&manager, &GlobalShortcutManager::activated, &manager,
                         [&](GlobalShortcutAction action) {
                             require(action == requested,
                                     "hidden floating hotkey dispatches the same action");
                             ++activations;
                         });
        require(settings.setLayout(kind, hidden), "hide all floating toolbar tools");
        const auto saved = settings.layout(kind);
        require(input->registrations == registered && input->registerCalls == registerCalls &&
                    input->unregisterCalls == unregisterCalls,
                "floating visibility changes do not change global registrations");
        const auto activateAll = [&](const storage::ScreenshotToolbarLayout& savedLayout) {
            for (auto it = expected.cbegin(); it != expected.cend(); ++it) {
                requested = it.value();
                const int before = activations;
                input->handler(it.key());
                require(activations == before + 1 && settings.layout(kind) == savedLayout,
                        "each floating action activates once without rewriting its layout");
            }
        };
        activateAll(saved);
        require(settings.setLayout(kind, original), "restore floating toolbar tools");
        activateAll(original);
        require(input->registrations == registered && input->registerCalls == registerCalls &&
                    input->unregisterCalls == unregisterCalls,
                "restoring floating tools preserves their hotkeys");
        clearAll(manager);
    }
}

void globalCanvasShortcutCanBeAssignedAndRestored() {
    constexpr auto action = GlobalShortcutAction::GlobalCanvas;
    const shortcuts::ShortcutBinding binding{QStringLiteral("Ctrl+F8")};
    {
        auto backend = std::make_unique<FakeBackend>();
        auto* input = backend.get();
        GlobalShortcutManager manager(std::move(backend));
        manager.initialize();
        require(manager.state(action).status == GlobalShortcutStatus::Unset &&
                    manager.state(action).shortcuts.isEmpty(),
                "global canvas must have no default global hotkey");
        clearAll(manager);
        require(manager.setShortcuts(action, {binding}) &&
                    manager.state(action).status == GlobalShortcutStatus::Registered &&
                    input->registrations.size() == 1,
                "global canvas must register an assigned global hotkey");
        bool activated = false;
        QObject::connect(&manager, &GlobalShortcutManager::activated, &manager,
                         [&](GlobalShortcutAction received) { activated = received == action; });
        input->handler(input->registrations.constBegin().key());
        require(activated, "global canvas hotkey must dispatch its action");
    }
    auto backend = std::make_unique<FakeBackend>();
    GlobalShortcutManager restored(std::move(backend));
    restored.initialize();
    require(restored.state(action).status == GlobalShortcutStatus::Registered &&
                restored.state(action).shortcuts == shortcuts::ShortcutBindingList{binding},
            "global canvas hotkey must survive manager recreation");
    require(restored.setShortcuts(action, {}), "clear global canvas hotkey fixture");
}

void selectedImagesShortcutsRegisterAndPersist(GlobalShortcutAction action) {
    const shortcuts::ShortcutBindingList bindings{QStringLiteral("Ctrl+Alt+F8"),
                                                  QStringLiteral("Ctrl+Alt+F9")};
    {
        auto backend = std::make_unique<FakeBackend>();
        auto* input = backend.get();
        GlobalShortcutManager manager(std::move(backend));
        manager.initialize();
        require(manager.state(action).status == GlobalShortcutStatus::Unset &&
                    manager.state(action).shortcuts.isEmpty(),
                "selected-image actions start without an assigned shortcut");
        clearAll(manager);
        require(manager.setShortcuts(action, bindings) &&
                    manager.state(action).status == GlobalShortcutStatus::Registered &&
                    input->registrations.size() == 2 &&
                    snow_shot::storage::GlobalShortcutSettings().bindings(action) == bindings,
                "both selected-image shortcuts register and persist under their own key");
        int activations = 0;
        QObject::connect(&manager, &GlobalShortcutManager::activated, &manager,
                         [&](GlobalShortcutAction received) {
                             require(received == action, "image bindings dispatch their action");
                             ++activations;
                         });
        for (const auto& binding : bindings)
            input->handler(registrationId(*input, binding.portableText));
        require(activations == 2 &&
                    !manager.validateShortcut(GlobalShortcutAction::Screenshot, bindings.first())
                         .supported,
                "both image bindings activate and participate in conflict detection");
        manager.setGlobalShortcutsEnabled(false);
        requireDisabled(manager, action, bindings);
        require(input->registrations.isEmpty(), "disabling hotkeys releases image bindings");
        manager.setGlobalShortcutsEnabled(true);
        require(manager.state(action).status == GlobalShortcutStatus::Registered,
                "reenabling hotkeys restores image bindings");
    }
    auto backend = std::make_unique<FakeBackend>();
    GlobalShortcutManager restored(std::move(backend));
    restored.initialize();
    require(restored.state(action).status == GlobalShortcutStatus::Registered &&
                restored.state(action).shortcuts == bindings,
            "image shortcuts survive manager recreation");
    require(restored.setShortcuts(action, {}) &&
                restored.state(action).status == GlobalShortcutStatus::Unset,
            "image shortcuts can be cleared");
}

void globalCanvasFullscreenGateTracksSession() {
    auto backend = std::make_unique<FakeBackend>();
    auto* input = backend.get();
    FocusedWindowMonitor monitor(nullptr);
    FocusedInputController focus(monitor, [](const auto&) { return WindowMatch::Matched; });
    GlobalShortcutManager manager(std::move(backend), &focus);
    focus.initialize();
    manager.initialize();
    clearAll(manager);
    require(manager.setShortcuts(GlobalShortcutAction::GlobalCanvas, {QStringLiteral("Ctrl+F8")}),
            "assign canvas");
    auto& store = snow_shot::storage::ApplicationStorage::instance().configuration();
    const QString key = QStringLiteral("global_shortcuts/disable_on_focused_fullscreen_window");
    const auto previous = store.value(key);
    const int initialId = registrationId(*input, QStringLiteral("Ctrl+F8"));
    require(store.setValue(key, true), "enable fullscreen suppression");
    int activations = 0;
    QObject::connect(&manager, &GlobalShortcutManager::activated, &manager,
                     [&](GlobalShortcutAction) { ++activations; });
    input->handler(initialId);
    require(input->registrations.isEmpty() && activations == 0,
            "canvas creation releases its native shortcut under fullscreen suppression");
    requireDisabled(manager, GlobalShortcutAction::GlobalCanvas, {QStringLiteral("Ctrl+F8")});
    manager.setGlobalCanvasActive(true);
    const int activeId = registrationId(*input, QStringLiteral("Ctrl+F8"));
    require(activeId != 0 && activeId != initialId,
            "an active canvas reacquires its fullscreen-exempt shortcut");
    input->handler(activeId);
    require(activations == 1, "active canvas can toggle over fullscreen windows");
    manager.setGlobalShortcutsEnabled(false);
    input->handler(activeId);
    require(input->registrations.isEmpty() && activations == 1,
            "manual disablement releases even the active canvas shortcut");
    manager.setGlobalShortcutsEnabled(true);
    const int restoredId = registrationId(*input, QStringLiteral("Ctrl+F8"));
    require(restoredId != 0 && restoredId != activeId,
            "re-enabling an active canvas acquires a fresh registration");
    manager.setGlobalCanvasActive(false);
    input->handler(restoredId);
    require(input->registrations.isEmpty() && activations == 1,
            "closing the canvas releases its fullscreen exemption");
    require(store.setValue(key, previous), "restore suppression");
}

void backendAvailabilityInvalidatesOwnershipAndRecovers() {
    auto backend = std::make_unique<FakeBackend>();
    auto* input = backend.get();
    GlobalShortcutManager manager(std::move(backend));
    manager.initialize();
    clearAll(manager);
    const QString binding = QStringLiteral("Ctrl+F12");
    require(manager.setShortcuts(GlobalShortcutAction::Screenshot, {{binding}}),
            "configure availability fixture");
    const int oldId = input->registrations.constBegin().key();
    int activations = 0;
    QObject::connect(&manager, &GlobalShortcutManager::activated, &manager,
                     [&](GlobalShortcutAction) { ++activations; });
    require(static_cast<bool>(input->availabilityHandler),
            "manager must subscribe to backend availability changes");
    input->failures.insert(binding, {false, GlobalShortcutFailureReason::AlreadyInUse, 123});
    input->availabilityHandler({oldId});
    input->handler(oldId);
    require(input->registrations.isEmpty() && activations == 0 &&
                manager.state(GlobalShortcutAction::Screenshot).status ==
                    GlobalShortcutStatus::Failed,
            "invalidated IDs must lose ownership and reject already-queued activation events");
    const int releases = input->unregisterCalls;
    input->failures.clear();
    input->availabilityHandler({});
    require(input->registrations.size() == 1 && input->registrations.constBegin().key() != oldId &&
                manager.state(GlobalShortcutAction::Screenshot).status ==
                    GlobalShortcutStatus::Registered,
            "availability recovery with no active IDs must retry failed bindings");
    const int newId = input->registrations.constBegin().key();
    input->availabilityHandler({oldId});
    input->handler(oldId);
    input->handler(newId);
    require(input->unregisterCalls == releases && activations == 1 &&
                input->registrations.contains(newId),
            "stale invalidations must not remove or activate a replacement registration");
}

void validationCoversSupportedAndRejectedKeys() {
    GlobalShortcutManager manager;
#ifdef Q_OS_MACOS
    constexpr int maximumFunctionKey = 20;
#else
    constexpr int maximumFunctionKey = 24;
#endif
    for (int number = 1; number <= maximumFunctionKey; ++number) {
        const QString shortcut = QStringLiteral("Ctrl+Shift+F%1").arg(number);
        require(manager.validateShortcut(shortcut).supported,
                "supported function key rejected before native registration");
    }
#ifdef Q_OS_MACOS
    for (const QString& shortcut :
         {QStringLiteral("Ctrl+A"), QStringLiteral("Meta+Left"), QStringLiteral("Alt+Delete"),
          QStringLiteral("Shift+Num+1"), QStringLiteral("Ctrl+PgDown")}) {
        require(manager.validateShortcut(shortcut).supported,
                "printable, navigation, editing, or keypad Carbon mapping was rejected");
    }
#endif
    for (const QString& shortcut : {QStringLiteral("Ctrl"), QStringLiteral("Ctrl+K, Ctrl+C"),
                                    QStringLiteral("Num+F12"), QStringLiteral("F25")}) {
        require(!manager.validateShortcut(shortcut).supported,
                "unmappable or multi-stroke shortcut accepted");
    }
#ifdef Q_OS_MACOS
    shortcuts::ShortcutBinding media{QStringLiteral("Volume Up")};
    media.physicalKeys.insert(shortcuts::ShortcutPlatform::MacOS, 72);
    require(!manager.validateShortcut(GlobalShortcutAction::Screenshot, media).supported,
            "physical metadata must not make consumer/media keys registerable");
#endif
}

void fullscreenGameFilterControlsRegistration() {
    auto& store = snow_shot::storage::ApplicationStorage::instance().configuration();
    const QString enabledKey =
        QStringLiteral("global_shortcuts/disable_on_focused_fullscreen_window");
    const QString filterKey = QStringLiteral("global_shortcuts/fullscreen_window_filter");
    const auto previousEnabled = store.value(enabledKey);
    const auto previousFilter = store.value(filterKey);
    require(previousFilter.toString() == QStringLiteral("game_windows"),
            "new configurations default to game windows");
    require(!snow_shot::storage::GlobalShortcutSettings().setFullscreenWindowFilter(
                QStringLiteral("unsupported")) &&
                snow_shot::storage::GlobalShortcutSettings().fullscreenWindowFilter() ==
                    QStringLiteral("game_windows"),
            "the typed filter adapter rejects invalid identifiers");
    bool fullscreen = false;
    bool game = false;
    int allSamples = 0;
    int gameSamples = 0;
    auto native = std::make_unique<FakeBackend>();
    auto* input = native.get();
    FocusedWindowMonitor monitor(nullptr);
    FocusedInputController focus(monitor, [&](const FocusedWindowRules& rules) {
        if (rules.fullscreen == FullscreenWindowFilter::GameWindows) {
            ++gameSamples;
            return windowMatch(fullscreen && game);
        }
        require(rules.fullscreen == FullscreenWindowFilter::AllWindows,
                "a fullscreen rule must be selected before inspecting the window");
        ++allSamples;
        return windowMatch(fullscreen);
    });
    GlobalShortcutManager manager(std::move(native), &focus);
    focus.initialize();
    manager.initialize();
    clearAll(manager);
    require(manager.setShortcuts(GlobalShortcutAction::Screenshot, {QStringLiteral("Ctrl+F10")}) &&
                manager.setShortcuts(GlobalShortcutAction::ToggleGlobalShortcuts,
                                     {QStringLiteral("Ctrl+F11")}) &&
                manager.setShortcuts(GlobalShortcutAction::ToggleFocusedWindowRules,
                                     {QStringLiteral("Ctrl+F12")}),
            "configure filtered fullscreen fixtures");
    int notifications = 0;
    QObject::connect(&focus, &FocusedInputController::shortcutSuppressionChanged, &manager,
                     [&](bool) { ++notifications; });
    for (const QString& filter : {QStringLiteral("all_windows"), QStringLiteral("game_windows")}) {
        for (const bool enabled : {false, true}) {
            for (const bool focusedFullscreen : {false, true}) {
                for (const bool focusedGame : {false, true}) {
                    fullscreen = focusedFullscreen;
                    game = focusedGame;
                    require(store.setValues({{enabledKey, enabled}, {filterKey, filter}}),
                            "set the fullscreen filter matrix");
                    const int previousAllSamples = allSamples;
                    const int previousGameSamples = gameSamples;
                    focus.refresh();
                    const bool suppressed =
                        enabled && fullscreen && (filter == QStringLiteral("all_windows") || game);
                    require(focus.shortcutsSuppressed() == suppressed &&
                                manager.state(GlobalShortcutAction::Screenshot)
                                        .bindings.first()
                                        .registered == !suppressed &&
                                manager.state(GlobalShortcutAction::ToggleGlobalShortcuts)
                                    .bindings.first()
                                    .registered &&
                                manager.state(GlobalShortcutAction::ToggleFocusedWindowRules)
                                    .bindings.first()
                                    .registered,
                            "filtered fullscreen suppresses only regular shortcuts in the matrix");
                    require(allSamples - previousAllSamples ==
                                    (enabled && filter == QStringLiteral("all_windows") ? 1 : 0) &&
                                gameSamples - previousGameSamples ==
                                    (enabled && filter == QStringLiteral("game_windows") ? 1 : 0),
                            "disabled and all-window modes avoid unnecessary game inspection");
                }
            }
        }
    }
    fullscreen = true;
    game = false;
    require(store.setValue(filterKey, QStringLiteral("all_windows")) &&
                focus.shortcutsSuppressed() &&
                store.setValue(filterKey, QStringLiteral("game_windows")) &&
                !focus.shortcutsSuppressed(),
            "changing filters immediately releases and restores non-game fullscreen hotkeys");
    const int oldId =
        input->registrations.key(snow_shot::shortcuts::ShortcutBinding{QStringLiteral("Ctrl+F10")});
    int activations = 0;
    QObject::connect(&manager, &GlobalShortcutManager::activated, &manager,
                     [&](GlobalShortcutAction) { ++activations; });
    game = true;
    input->handler(oldId);
    require(activations == 0 && focus.shortcutsSuppressed(),
            "activation rechecks game identity even before the next timer tick");
    game = false;
    focus.refresh();
    require(!focus.shortcutsSuppressed() && notifications > 0,
            "focus between fullscreen games and non-games updates suppression notifications");
    manager.setGlobalShortcutsEnabled(false);
    game = true;
    focus.refresh();
    game = false;
    focus.refresh();
    require(!manager.state(GlobalShortcutAction::Screenshot).bindings.first().registered,
            "leaving a game preserves manual disablement");
    require(store.setValues({{enabledKey, previousEnabled}, {filterKey, previousFilter}}),
            "restore fullscreen game fixture settings");
}

void specificAppsShareTheWindowRules() {
    using snow_shot::platform::applicationPathKey;
    const snow_shot::storage::GlobalShortcutSettings settings;
    const auto oldFilter = settings.fullscreenWindowFilter();
    const auto oldEnabled = settings.focusedWindowRulesEnabled();
    const auto oldApps = settings.specificApps();
#ifdef Q_OS_WIN
    const QString first = QStringLiteral("C:/Work/Editor.exe");
    const QString second = QStringLiteral("D:/Tools/Editor.exe");
#else
    const QString first = QStringLiteral("/Applications/Editor.app");
    const QString second = QStringLiteral("/Users/Test/Applications/Editor.app");
#endif
    require(settings.setFullscreenWindowFilter(QStringLiteral("none")) &&
                settings.setSpecificApps({first}) && settings.setFocusedWindowRulesEnabled(true),
            "configure an app-only rule before startup");
    auto backend = std::make_unique<FakeBackend>();
    auto* input = backend.get();
    QString focused = applicationPathKey(second);
    bool fullscreen = false;
    int samples = 0;
    struct Observer final : FocusedWindowObserver {
        bool refreshTarget(bool track) override {
            trackGeometry = track;
            return true;
        }
        bool trackGeometry = false;
    };
    QPointer<Observer> observer;
    FocusedWindowMonitor monitor([&] {
        auto source = std::make_unique<Observer>();
        observer = source.get();
        return source;
    });
    FocusedInputController focus(monitor, [&](const FocusedWindowRules& rules) {
        ++samples;
        return windowMatch(rules.appPaths.contains(focused) ||
                           (rules.fullscreen == FullscreenWindowFilter::AllWindows && fullscreen));
    });
    GlobalShortcutManager manager(std::move(backend), &focus);
    focus.initialize();
    manager.initialize();
    clearAll(manager);
    require(manager.setShortcuts(GlobalShortcutAction::Screenshot, {QStringLiteral("Ctrl+F10")}) &&
                observer && !observer->trackGeometry && input->registrations.size() == 1,
            "a different installation of the same name must not match at startup");
    QVector<bool> changes;
    QObject::connect(&focus, &FocusedInputController::shortcutSuppressionChanged, &manager,
                     [&](bool active) { changes.append(active); });
    int activations = 0;
    QObject::connect(&manager, &GlobalShortcutManager::activated, &manager,
                     [&](GlobalShortcutAction) { ++activations; });
    focused = applicationPathKey(first);
    input->handler(input->registrations.cbegin().key());
    require(activations == 0 && changes == QVector<bool>{true} && input->registrations.isEmpty(),
            "a windowed app suppresses activation even before the focus event arrives");
    const int registrations = input->registerCalls;
    require(settings.setSpecificApps({first, second}), "add the second installation");
    focused = applicationPathKey(second);
    observer->foregroundChanged();
    QCoreApplication::processEvents();
    fullscreen = true;
    require(settings.setFullscreenWindowFilter(QStringLiteral("all_windows")) &&
                observer->trackGeometry && settings.setSpecificApps({}) &&
                changes == QVector<bool>{true} && input->registerCalls == registrations,
            "switching between matching apps and fullscreen rules must not re-register inputs");
    const int beforeDisable = samples;
    require(settings.setFullscreenWindowFilter(QStringLiteral("none")) && !observer &&
                changes == QVector<bool>({true, false}) && input->registrations.size() == 1,
            "None with an empty list restores inputs and stops observation");
    focus.refresh();
    require(samples == beforeDisable, "an empty rule set never queries the foreground window");
    require(settings.setFocusedWindowRulesEnabled(oldEnabled) &&
                settings.setSpecificApps(oldApps) && settings.setFullscreenWindowFilter(oldFilter),
            "restore original focused window rules");
}

void unstableFocusCannotAdmitAnActivation() {
    const snow_shot::storage::GlobalShortcutSettings settings;
    const auto oldFilter = settings.fullscreenWindowFilter();
#ifdef Q_OS_WIN
    const QString first = QStringLiteral("C:/A/Editor.exe");
    const QString second = QStringLiteral("C:/B/Editor.exe");
#else
    const QString first = QStringLiteral("/Applications/A.app");
    const QString second = QStringLiteral("/Applications/B.app");
#endif
    require(settings.setFullscreenWindowFilter(QStringLiteral("none")) &&
                settings.setSpecificApps({first, second}) &&
                settings.setFocusedWindowRulesEnabled(true),
            "configure two excluded installations");
    QString current;
    int changesRemaining = 0;
    int samples = 0;
    FocusedWindowMonitor monitor(nullptr);
    FocusedInputController focus(monitor, [&](const FocusedWindowRules& rules) {
        ++samples;
        const auto observed = current;
        return snow_shot::platform::detail::matchesFocusedWindowRules(
            QCoreApplication::applicationPid() + 1, rules, [&] { return observed; },
            [&](auto) {
                if (changesRemaining > 0) {
                    --changesRemaining;
                    current = observed == first ? second : first;
                }
                return true;
            },
            [&] { return observed == current; });
    });
    auto backend = std::make_unique<FakeBackend>();
    auto* input = backend.get();
    GlobalShortcutManager manager(std::move(backend), &focus);
    focus.initialize();
    manager.initialize();
    clearAll(manager);
    require(manager.setShortcuts(GlobalShortcutAction::Screenshot, {QStringLiteral("Ctrl+F10")}),
            "set ordinary shortcut before a focus race");
    int activations = 0;
    QObject::connect(&manager, &GlobalShortcutManager::activated, &manager,
                     [&](auto) { ++activations; });
    const int id = registrationId(*input, QStringLiteral("Ctrl+F10"));
    current = first;
    changesRemaining = 2;
    samples = 0;
    input->handler(id);
    auto* retry = focus.findChild<QTimer*>(QStringLiteral("focusedWindowRefresh"));
    require(samples == 2 && !activations && input->registrations.contains(id) && retry &&
                retry->isActive() && retry->interval() > 0,
            "two unstable samples decline the activation and schedule a bounded retry");
    require(QMetaObject::invokeMethod(retry, "timeout", Qt::DirectConnection) &&
                focus.shortcutsSuppressed() && input->registrations.isEmpty(),
            "the retry samples the new owner without another key press");
    changesRemaining = 2;
    focus.refresh();
    require(focus.shortcutsSuppressed() && input->registrations.isEmpty(),
            "churn must not release existing suppression");
    current.clear();
    focus.refresh();
    const int restored = registrationId(*input, QStringLiteral("Ctrl+F10"));
    current = first;
    changesRemaining = 1;
    samples = 0;
    input->handler(restored);
    require(samples == 2 && !activations && focus.shortcutsSuppressed() &&
                input->registrations.isEmpty() && !retry->isActive(),
            "the second listed owner suppresses activation on a stable immediate retry");
    input->handler(restored);
    require(samples == 2, "a released ID must not inspect the foreground window");
    require(settings.setFocusedWindowRulesEnabled(false) && settings.setSpecificApps({}) &&
                settings.setFullscreenWindowFilter(oldFilter),
            "restore race fixture");
}

void ownFullscreenFocusPreservesAndRestoresShortcuts() {
    auto& store = snow_shot::storage::ApplicationStorage::instance().configuration();
    const QString key = QStringLiteral("global_shortcuts/disable_on_focused_fullscreen_window");
    const auto previousSuppression = store.value(key);
    require(store.setValue(key, true), "enable fullscreen ownership fixture");

    const qint64 ownProcess = QCoreApplication::applicationPid();
    const qint64 externalProcess = ownProcess + 1;
    qint64 frontmostProcess = ownProcess;
    auto native = std::make_unique<FakeBackend>();
    FakeBackend* input = native.get();
    FocusedWindowMonitor monitor(nullptr);
    FocusedInputController focus(monitor, [&](const FocusedWindowRules& rules) {
        return snow_shot::platform::detail::matchesFocusedWindowRules(
            frontmostProcess, rules, [] { return QString(); }, [](auto) { return true; },
            [] { return true; });
    });
    GlobalShortcutManager manager(std::move(native), &focus);
    focus.initialize();
    manager.initialize();
    clearAll(manager);
    require(manager.setShortcuts(GlobalShortcutAction::Screenshot, {QStringLiteral("Ctrl+F10")}),
            "configure fullscreen ownership shortcut");
    require(!focus.shortcutsSuppressed() && input->registrations.size() == 1,
            "starting with an own fullscreen window must keep hotkeys registered");

    frontmostProcess = externalProcess;
    focus.refresh();
    require(focus.shortcutsSuppressed() && input->registrations.isEmpty(),
            "focusing external fullscreen must still release regular hotkeys");

    frontmostProcess = ownProcess;
    focus.refresh();
    require(!focus.shortcutsSuppressed() && input->registrations.size() == 1,
            "focusing own fullscreen must restore hotkeys despite external fullscreen behind it");
    require(store.setValue(key, previousSuppression), "restore fullscreen ownership preference");
}

void deterministicOwnershipPartialFailureAndSuspension() {
    auto native = std::make_unique<FakeBackend>();
    FakeBackend* input = native.get();
    GlobalShortcutManager manager(std::move(native));
    manager.initialize();
    clearAll(manager);
    input->registerCalls = 0;
    input->unregisterCalls = 0;

    const shortcuts::ShortcutBinding shared{QStringLiteral("Ctrl+F12")};
    const shortcuts::ShortcutBindingList secondary{QStringLiteral("Ctrl+F11")};
    require(manager.setShortcuts(GlobalShortcutAction::Screenshot,
                                 {shared, QStringLiteral("Ctrl+F11")}) &&
                manager.setShortcuts(GlobalShortcutAction::ScreenshotCopy, {shared}),
            "configure colliding actions including an owner's secondary binding");
    require(
        manager.state(GlobalShortcutAction::Screenshot).status ==
                GlobalShortcutStatus::Registered &&
            manager.state(GlobalShortcutAction::ScreenshotCopy).status ==
                GlobalShortcutStatus::Failed &&
            manager.state(GlobalShortcutAction::ScreenshotCopy).bindings.first().failureReason ==
                GlobalShortcutFailureReason::AlreadyInUse &&
            manager.state(GlobalShortcutAction::ScreenshotCopy)
                    .bindings.first()
                    .conflictingAction == GlobalShortcutAction::Screenshot &&
            input->registrations.size() == 2,
        "earlier action must deterministically own a duplicate runtime identity");
    const auto conflict = manager.validateShortcut(GlobalShortcutAction::ScreenshotCopy, shared);
    require(manager.validateShortcut(GlobalShortcutAction::Screenshot, shared).supported &&
                !conflict.supported &&
                conflict.conflictOwners == ShortcutConflictOwners{GlobalShortcutAction::Screenshot},
            "validation must identify the current Snow Shot owner");
    const auto transfer = manager.validateShortcut(GlobalShortcutAction::ScreenshotSave, shared);
    require(!transfer.supported && transfer.conflictOwners ==
                                       ShortcutConflictOwners{GlobalShortcutAction::Screenshot,
                                                              GlobalShortcutAction::ScreenshotCopy},
            "reassignment must account for both the native owner and the queued contender");

    const auto transferSuspension = manager.suspendRegistrations();
    require(manager.setShortcuts(GlobalShortcutAction::Screenshot, secondary) &&
                manager.state(GlobalShortcutAction::Screenshot).shortcuts == secondary &&
                manager.validateShortcut(GlobalShortcutAction::ScreenshotCopy, shared).supported &&
                input->registrations.isEmpty(),
            "the next owner can reuse its saved shortcut without resuming native registration");
    const auto projectedConflict =
        manager.validateShortcut(GlobalShortcutAction::ScreenshotSave, shared);
    require(!projectedConflict.supported &&
                projectedConflict.conflictOwners ==
                    ShortcutConflictOwners{GlobalShortcutAction::ScreenshotCopy},
            "a later recorder must see the saved duplicate that will win on resume");
    manager.resumeRegistrations(transferSuspension);
    require(manager.state(GlobalShortcutAction::ScreenshotCopy).status ==
                    GlobalShortcutStatus::Registered &&
                input->registrations.size() == 2,
            "resuming registers the saved duplicate and the original owner's other shortcut");

    input->failures.insert(QStringLiteral("Ctrl+F11"),
                           {false, GlobalShortcutFailureReason::SystemError, -9876});
    require(manager.setShortcuts(GlobalShortcutAction::Screenshot, {}) &&
                manager.setShortcuts(GlobalShortcutAction::ScreenshotCopy, {}) &&
                manager.setShortcuts(GlobalShortcutAction::Screenshot,
                                     {QStringLiteral("Ctrl+F10"), QStringLiteral("Ctrl+F11")}),
            "configure partial registration fixture");
    const auto partial = manager.state(GlobalShortcutAction::Screenshot);
    require(partial.status == GlobalShortcutStatus::PartiallyRegistered &&
                partial.bindings.size() == 2 && partial.bindings.at(0).registered &&
                !partial.bindings.at(1).registered &&
                partial.bindings.at(1).nativeErrorCode == -9876,
            "partial state and signed native errors must be preserved");
    require(!manager.validateShortcut(GlobalShortcutAction::ScreenshotCopy,
                                      shortcuts::ShortcutBinding{QStringLiteral("Ctrl+F10")})
                    .supported &&
                manager
                    .validateShortcut(GlobalShortcutAction::ScreenshotCopy,
                                      shortcuts::ShortcutBinding{QStringLiteral("Ctrl+F11")})
                    .supported,
            "collision validation must reject the registered member and ignore the failed member "
            "of a partially registered action");

    const auto firstSuspension = manager.suspendRegistrations();
    const int unregistered = input->unregisterCalls;
    const auto secondSuspension = manager.suspendRegistrations();
    require(input->registrations.isEmpty() && input->unregisterCalls == unregistered,
            "nested suspension must unregister native bindings only once");
    const int registrationsBeforeDraft = input->registerCalls;
    require(
        manager.setShortcuts(GlobalShortcutAction::Screenshot, secondary) &&
            manager.state(GlobalShortcutAction::Screenshot).status ==
                GlobalShortcutStatus::Failed &&
            manager.setShortcuts(GlobalShortcutAction::Screenshot, {QStringLiteral("Ctrl+F9")}) &&
            input->registerCalls == registrationsBeforeDraft,
        "removing the registered binding must update the remaining failure while suspended");
    manager.resumeRegistrations(firstSuspension);
    require(input->registrations.isEmpty(),
            "resuming an inner token must not end another suspension");
    manager.resumeRegistrations(secondSuspension);
    require(input->registrations.size() == 1 &&
                input->registrations.cbegin()->portableText == QStringLiteral("Ctrl+F9"),
            "final resume must perform one reconciliation of the latest desired bindings");

    int activations = 0;
    QObject::connect(&manager, &GlobalShortcutManager::activated, &manager,
                     [&activations](GlobalShortcutAction action) {
                         if (action == GlobalShortcutAction::Screenshot) {
                             ++activations;
                         }
                     });
    input->handler(input->registrations.cbegin().key());
    require(activations == 1, "registered backend activation must dispatch its action");
}

void toggleShortcutSurvivesGlobalShortcutDisablement() {
    auto native = std::make_unique<FakeBackend>();
    FakeBackend* input = native.get();
    GlobalShortcutManager manager(std::move(native));
    manager.initialize();
    clearAll(manager);
    require(manager.setShortcuts(GlobalShortcutAction::Screenshot, {QStringLiteral("Ctrl+F10")}) &&
                manager.setShortcuts(GlobalShortcutAction::ToggleGlobalShortcuts,
                                     {QStringLiteral("Ctrl+F12")}),
            "configure the toggle and a regular shortcut");

    int screenshotActivations = 0;
    int toggleActivations = 0;
    QObject::connect(&manager, &GlobalShortcutManager::activated, &manager,
                     [&screenshotActivations, &toggleActivations](GlobalShortcutAction action) {
                         if (action == GlobalShortcutAction::Screenshot) {
                             ++screenshotActivations;
                         } else if (action == GlobalShortcutAction::ToggleGlobalShortcuts) {
                             ++toggleActivations;
                         }
                     });
    int enabledNotifications = 0;
    bool lastEnabledState = true;
    QObject::connect(&manager, &GlobalShortcutManager::globalShortcutsEnabledChanged, &manager,
                     [&enabledNotifications, &lastEnabledState](bool enabled) {
                         ++enabledNotifications;
                         lastEnabledState = enabled;
                     });
    int screenshotRegistrationId = 0;
    int toggleRegistrationId = 0;
    for (auto it = input->registrations.cbegin(); it != input->registrations.cend(); ++it) {
        if (it.value().portableText == QStringLiteral("Ctrl+F10")) {
            screenshotRegistrationId = it.key();
        } else if (it.value().portableText == QStringLiteral("Ctrl+F12")) {
            toggleRegistrationId = it.key();
        }
    }
    require(screenshotRegistrationId != 0 && toggleRegistrationId != 0,
            "both bindings must be registered before the disablement check");

    const int releasesBeforeDisable = input->unregisterCalls;
    manager.setGlobalShortcutsEnabled(false);
    const int registrationsWhileDisabled = input->registerCalls;
    manager.setGlobalShortcutsEnabled(false);
    require(enabledNotifications == 1 && !lastEnabledState &&
                input->unregisterCalls == releasesBeforeDisable + 1 &&
                input->registerCalls == registrationsWhileDisabled &&
                !input->registrations.contains(screenshotRegistrationId) &&
                input->registrations.contains(toggleRegistrationId),
            "disablement releases regular hotkeys once and preserves the toggle registration");
    requireDisabled(manager, GlobalShortcutAction::Screenshot, {QStringLiteral("Ctrl+F10")});
    require(manager.state(GlobalShortcutAction::ScreenshotCopy).status ==
                GlobalShortcutStatus::Unset,
            "unconfigured actions remain unset while hotkeys are disabled");
    input->handler(screenshotRegistrationId);
    input->handler(toggleRegistrationId);
    require(screenshotActivations == 0 && toggleActivations == 1,
            "disabled hotkeys must stay silent except for the toggle shortcut");

    manager.setGlobalShortcutsEnabled(true);
    require(enabledNotifications == 2 && lastEnabledState && manager.globalShortcutsEnabled(),
            "re-enabling global hotkeys must announce the restored state");
    const int restoredId = registrationId(*input, QStringLiteral("Ctrl+F10"));
    require(restoredId != 0 && restoredId != screenshotRegistrationId &&
                registrationId(*input, QStringLiteral("Ctrl+F12")) == toggleRegistrationId,
            "regular hotkeys receive fresh IDs without churning the toggle registration");
    input->handler(screenshotRegistrationId);
    require(screenshotActivations == 0, "re-enabling must reject already-queued stale events");
    input->handler(restoredId);
    input->handler(toggleRegistrationId);
    require(screenshotActivations == 1 && toggleActivations == 2,
            "re-enabling global hotkeys must restore every activation");
}

void focusedFullscreenSuppressionPublishesState() {
    auto& store = snow_shot::storage::ApplicationStorage::instance().configuration();
    const QString key = QStringLiteral("global_shortcuts/disable_on_focused_fullscreen_window");
    const auto previousSuppression = store.value(key);
    require(store.setValue(key, true), "enable fullscreen suppression notification fixture");
    bool focusedFullscreen = true;
    FocusedWindowMonitor monitor(nullptr);
    FocusedInputController focus(monitor, [&focusedFullscreen](const auto&) {
        return focusedFullscreen ? WindowMatch::Matched : WindowMatch::Unmatched;
    });
    GlobalShortcutManager manager(std::make_unique<FakeBackend>(), &focus);
    QVector<bool> notifications;
    QObject::connect(&focus, &FocusedInputController::shortcutSuppressionChanged, &manager,
                     [&](bool active) {
                         require(focus.shortcutsSuppressed() == active,
                                 "fullscreen suppression observers see the current state");
                         notifications.append(active);
                     });
    focus.initialize();
    manager.initialize();
    clearAll(manager);
    require(manager.globalShortcutsEnabled() && focus.shortcutsSuppressed() &&
                notifications == QVector<bool>{true},
            "startup fullscreen suppression publishes independently of bindings and manual state");
    focus.refresh();
    focus.refresh();
    manager.setGlobalShortcutsEnabled(false);
    require(notifications == QVector<bool>{true},
            "unchanged focus and manual toggles must not republish fullscreen suppression");

    focusedFullscreen = false;
    focus.refresh();
    require(!manager.globalShortcutsEnabled() && !focus.shortcutsSuppressed() &&
                notifications == QVector<bool>{true, false},
            "leaving fullscreen clears suppression while preserving manual disablement");
    const auto suspension = manager.suspendRegistrations();
    focusedFullscreen = true;
    focus.refresh();
    require(focus.shortcutsSuppressed() && notifications == QVector<bool>{true, false, true},
            "fullscreen suppression remains observable during registration suspension");
    require(store.setValue(key, false), "disable suppression while fullscreen remains focused");
    require(!focus.shortcutsSuppressed() &&
                notifications == QVector<bool>{true, false, true, false},
            "turning off the setting immediately publishes the cleared suppression state");
    require(store.setValue(key, true), "re-enable suppression while fullscreen remains focused");
    manager.resumeRegistrations(suspension);
    manager.setGlobalShortcutsEnabled(true);
    require(focus.shortcutsSuppressed() &&
                notifications == QVector<bool>{true, false, true, false, true},
            "re-enabling suppression publishes once and survives manual and suspension changes");
    focusedFullscreen = false;
    focus.refresh();
    require(!focus.shortcutsSuppressed() &&
                notifications == QVector<bool>{true, false, true, false, true, false},
            "restoring ordinary focus publishes the final suppression transition");
    require(store.setValue(key, previousSuppression),
            "restore suppression notification preference");
}

void fullscreenToggleSurvivesFullscreenSuppression() {
    auto native = std::make_unique<FakeBackend>();
    FakeBackend* input = native.get();
    bool focusedFullscreen = false;
    FocusedWindowMonitor monitor(nullptr);
    FocusedInputController focus(monitor, [&focusedFullscreen](const auto&) {
        return focusedFullscreen ? WindowMatch::Matched : WindowMatch::Unmatched;
    });
    GlobalShortcutManager manager(std::move(native), &focus);
    focus.initialize();
    manager.initialize();
    clearAll(manager);
    require(manager.setShortcuts(GlobalShortcutAction::Screenshot, {QStringLiteral("Ctrl+F10")}) &&
                manager.setShortcuts(GlobalShortcutAction::ToggleFocusedWindowRules,
                                     {QStringLiteral("Ctrl+F11")}),
            "configure the fullscreen toggle and a regular shortcut");

    auto& store = snow_shot::storage::ApplicationStorage::instance().configuration();
    const QString suppressionKey =
        QStringLiteral("global_shortcuts/disable_on_focused_fullscreen_window");
    const auto previousSuppression = store.value(suppressionKey);
    require(store.setValue(suppressionKey, true), "enable fullscreen suppression");

    int screenshotActivations = 0;
    int toggleActivations = 0;
    QObject::connect(&manager, &GlobalShortcutManager::activated, &manager,
                     [&screenshotActivations, &toggleActivations](GlobalShortcutAction action) {
                         if (action == GlobalShortcutAction::Screenshot) {
                             ++screenshotActivations;
                         } else if (action == GlobalShortcutAction::ToggleFocusedWindowRules) {
                             ++toggleActivations;
                         }
                     });
    int screenshotRegistrationId = 0;
    int toggleRegistrationId = 0;
    for (auto it = input->registrations.cbegin(); it != input->registrations.cend(); ++it) {
        if (it.value().portableText == QStringLiteral("Ctrl+F10")) {
            screenshotRegistrationId = it.key();
        } else if (it.value().portableText == QStringLiteral("Ctrl+F11")) {
            toggleRegistrationId = it.key();
        }
    }
    require(screenshotRegistrationId != 0 && toggleRegistrationId != 0,
            "both bindings must be registered before the suppression check");

    const int releasesBeforeFullscreen = input->unregisterCalls;
    focusedFullscreen = true;
    focus.refresh();
    require(!input->registrations.contains(screenshotRegistrationId) &&
                input->registrations.contains(toggleRegistrationId) &&
                input->unregisterCalls == releasesBeforeFullscreen + 1,
            "entering focused fullscreen releases regular hotkeys before any activation");
    requireDisabled(manager, GlobalShortcutAction::Screenshot, {QStringLiteral("Ctrl+F10")});
    const int registerCallsWhileFullscreen = input->registerCalls;
    const int unregisterCallsWhileFullscreen = input->unregisterCalls;
    focus.refresh();
    focus.refresh();
    require(input->registerCalls == registerCallsWhileFullscreen &&
                input->unregisterCalls == unregisterCallsWhileFullscreen,
            "unchanged fullscreen observations must not churn native registrations");
    input->handler(screenshotRegistrationId);
    input->handler(toggleRegistrationId);
    require(screenshotActivations == 0 && toggleActivations == 1,
            "fullscreen suppression must stay silent except for the fullscreen toggle shortcut");

    require(store.setValue(suppressionKey, false), "disable suppression during fullscreen");
    const int preferenceRestoredId = registrationId(*input, QStringLiteral("Ctrl+F10"));
    require(preferenceRestoredId != 0 && preferenceRestoredId != screenshotRegistrationId,
            "disabling fullscreen suppression immediately restores native registration");
    require(store.setValue(suppressionKey, true), "restore suppression during fullscreen");
    require(input->registrations.size() == 1 && input->registrations.contains(toggleRegistrationId),
            "re-enabling fullscreen suppression immediately releases regular registration");
    focusedFullscreen = false;
    focus.refresh();
    const int restoredId = registrationId(*input, QStringLiteral("Ctrl+F10"));
    require(restoredId != 0 && restoredId != preferenceRestoredId &&
                registrationId(*input, QStringLiteral("Ctrl+F11")) == toggleRegistrationId,
            "leaving fullscreen restores a fresh regular registration and preserves the toggle");
    input->handler(screenshotRegistrationId);
    input->handler(preferenceRestoredId);
    require(screenshotActivations == 0, "fullscreen restoration must reject old registration IDs");
    input->handler(restoredId);
    input->handler(toggleRegistrationId);
    require(screenshotActivations == 1 && toggleActivations == 2,
            "leaving fullscreen must restore every activation");

    require(store.setValue(suppressionKey, previousSuppression),
            "restore the fullscreen suppression preference");
}

void gateControlShortcutsSurviveBothShortcutGates() {
    for (const GlobalShortcutAction action : ALL_ACTIONS) {
        const bool expected = action == GlobalShortcutAction::ToggleGlobalShortcuts ||
                              action == GlobalShortcutAction::ToggleFocusedWindowRules;
        require(controlsGlobalShortcutGates(action) == expected,
                "only the hotkey-gate toggles may bypass activation gates");
    }

    auto native = std::make_unique<FakeBackend>();
    FakeBackend* input = native.get();
    bool focusedFullscreen = false;
    FocusedWindowMonitor monitor(nullptr);
    FocusedInputController focus(monitor, [&focusedFullscreen](const auto&) {
        return focusedFullscreen ? WindowMatch::Matched : WindowMatch::Unmatched;
    });
    GlobalShortcutManager manager(std::move(native), &focus);
    focus.initialize();
    manager.initialize();
    clearAll(manager);
    require(manager.setShortcuts(GlobalShortcutAction::Screenshot, {QStringLiteral("Ctrl+F10")}) &&
                manager.setShortcuts(GlobalShortcutAction::ToggleGlobalShortcuts,
                                     {QStringLiteral("Ctrl+F12")}) &&
                manager.setShortcuts(GlobalShortcutAction::ToggleFocusedWindowRules,
                                     {QStringLiteral("Ctrl+F11")}),
            "configure both gate-control shortcuts and a regular shortcut");

    auto& store = snow_shot::storage::ApplicationStorage::instance().configuration();
    const QString suppressionKey =
        QStringLiteral("global_shortcuts/disable_on_focused_fullscreen_window");
    const auto previousSuppression = store.value(suppressionKey);
    require(store.setValue(suppressionKey, true), "enable fullscreen suppression");

    int screenshotActivations = 0;
    int globalToggleActivations = 0;
    int fullscreenToggleActivations = 0;
    QObject::connect(&manager, &GlobalShortcutManager::activated, &manager,
                     [&screenshotActivations, &globalToggleActivations,
                      &fullscreenToggleActivations](GlobalShortcutAction action) {
                         if (action == GlobalShortcutAction::Screenshot) {
                             ++screenshotActivations;
                         } else if (action == GlobalShortcutAction::ToggleGlobalShortcuts) {
                             ++globalToggleActivations;
                         } else if (action == GlobalShortcutAction::ToggleFocusedWindowRules) {
                             ++fullscreenToggleActivations;
                         }
                     });
    int screenshotId = 0;
    int globalToggleId = 0;
    int fullscreenToggleId = 0;
    for (auto it = input->registrations.cbegin(); it != input->registrations.cend(); ++it) {
        if (it.value().portableText == QStringLiteral("Ctrl+F10")) {
            screenshotId = it.key();
        } else if (it.value().portableText == QStringLiteral("Ctrl+F11")) {
            fullscreenToggleId = it.key();
        } else if (it.value().portableText == QStringLiteral("Ctrl+F12")) {
            globalToggleId = it.key();
        }
    }
    require(screenshotId != 0 && globalToggleId != 0 && fullscreenToggleId != 0,
            "all three bindings must be registered before the gate check");

    const auto fireAll = [&]() {
        const int liveScreenshotId = registrationId(*input, QStringLiteral("Ctrl+F10"));
        input->handler(liveScreenshotId != 0 ? liveScreenshotId : screenshotId);
        input->handler(globalToggleId);
        input->handler(fullscreenToggleId);
    };

    manager.setGlobalShortcutsEnabled(false);
    focusedFullscreen = true;
    focus.refresh();
    require(input->registrations.size() == 2 && input->registrations.contains(globalToggleId) &&
                input->registrations.contains(fullscreenToggleId),
            "both gates release regular hotkeys and retain only their control shortcuts");
    fireAll();
    require(screenshotActivations == 0 && globalToggleActivations == 1 &&
                fullscreenToggleActivations == 1,
            "both gate-control shortcuts must stay usable when every hotkey gate is closed");

    manager.setGlobalShortcutsEnabled(true);
    requireDisabled(manager, GlobalShortcutAction::Screenshot, {QStringLiteral("Ctrl+F10")});
    fireAll();
    require(screenshotActivations == 0 && globalToggleActivations == 2 &&
                fullscreenToggleActivations == 2,
            "re-enabling the session gate must not restore regular shortcuts while fullscreen "
            "suppression still applies");

    focusedFullscreen = false;
    manager.setGlobalShortcutsEnabled(false);
    focus.refresh();
    requireDisabled(manager, GlobalShortcutAction::Screenshot, {QStringLiteral("Ctrl+F10")});
    fireAll();
    require(screenshotActivations == 0 && globalToggleActivations == 3 &&
                fullscreenToggleActivations == 3,
            "closing only the session gate must still silence regular shortcuts");

    manager.setGlobalShortcutsEnabled(true);
    require(registrationId(*input, QStringLiteral("Ctrl+F10")) != screenshotId &&
                input->registrations.size() == 3 && input->registrations.contains(globalToggleId) &&
                input->registrations.contains(fullscreenToggleId),
            "opening both gates reacquires regular bindings without churning control shortcuts");
    fireAll();
    require(screenshotActivations == 1 && globalToggleActivations == 4 &&
                fullscreenToggleActivations == 4,
            "opening both gates must restore every activation");

    require(store.setValue(suppressionKey, previousSuppression),
            "restore the fullscreen suppression preference");
}

void shortcutGatesApplyBeforeInitialRegistration() {
    auto& store = snow_shot::storage::ApplicationStorage::instance().configuration();
    const QString suppressionKey =
        QStringLiteral("global_shortcuts/disable_on_focused_fullscreen_window");
    const auto previousSuppression = store.value(suppressionKey);
    require(store.setValue(suppressionKey, true), "enable startup fullscreen suppression");
    {
        auto backend = std::make_unique<FakeBackend>();
        GlobalShortcutManager fixture(std::move(backend));
        fixture.initialize();
        clearAll(fixture);
        require(
            fixture.setShortcuts(GlobalShortcutAction::Screenshot, {QStringLiteral("Ctrl+F10")}) &&
                fixture.setShortcuts(GlobalShortcutAction::ToggleGlobalShortcuts,
                                     {QStringLiteral("Ctrl+F12")}),
            "persist startup hotkey fixtures");
    }

    for (const bool fullscreenAtStartup : {false, true}) {
        auto backend = std::make_unique<FakeBackend>();
        auto* input = backend.get();
        FocusedWindowMonitor monitor(nullptr);
        FocusedInputController focus(monitor, [fullscreenAtStartup](const auto&) {
            return fullscreenAtStartup ? WindowMatch::Matched : WindowMatch::Unmatched;
        });
        GlobalShortcutManager manager(std::move(backend), &focus);
        if (!fullscreenAtStartup) {
            manager.setGlobalShortcutsEnabled(false);
        }
        focus.initialize();
        manager.initialize();
        require(input->registerCalls == 1 && input->unregisterCalls == 0 &&
                    input->registrations.size() == 1 &&
                    registrationId(*input, QStringLiteral("Ctrl+F12")) != 0,
                "startup gates must prevent regular registration and preserve control hotkeys");
        requireDisabled(manager, GlobalShortcutAction::Screenshot, {QStringLiteral("Ctrl+F10")});
        focus.refresh();
        require(input->registerCalls == 1 && input->unregisterCalls == 0,
                "unchanged startup suppression must not churn native registrations");
    }
    require(store.setValue(suppressionKey, previousSuppression),
            "restore startup fullscreen suppression preference");
}

void disabledDuplicateBindingBecomesAvailableToGateControl() {
    auto backend = std::make_unique<FakeBackend>();
    auto* input = backend.get();
    GlobalShortcutManager manager(std::move(backend));
    manager.initialize();
    clearAll(manager);
    const shortcuts::ShortcutBinding shared{QStringLiteral("Ctrl+F10")};
    require(manager.setShortcuts(GlobalShortcutAction::Screenshot, {shared}) &&
                manager.setShortcuts(GlobalShortcutAction::ToggleGlobalShortcuts, {shared}),
            "configure a regular action sharing a gate-control binding");
    const int screenshotId = registrationId(*input, shared.portableText);
    require(screenshotId != 0 &&
                manager.state(GlobalShortcutAction::Screenshot).status ==
                    GlobalShortcutStatus::Registered &&
                manager.state(GlobalShortcutAction::ToggleGlobalShortcuts).status ==
                    GlobalShortcutStatus::Failed,
            "normal action ordering must determine duplicate binding ownership");
    manager.setGlobalShortcutsEnabled(false);
    const int toggleId = registrationId(*input, shared.portableText);
    require(toggleId != 0 && toggleId != screenshotId && input->registrations.size() == 1 &&
                manager.state(GlobalShortcutAction::ToggleGlobalShortcuts).status ==
                    GlobalShortcutStatus::Registered,
            "a disabled regular action must release duplicate ownership for gate control");
    requireDisabled(manager, GlobalShortcutAction::Screenshot, {shared});
    manager.setGlobalShortcutsEnabled(true);
    const int restoredId = registrationId(*input, shared.portableText);
    require(restoredId != 0 && restoredId != toggleId && restoredId != screenshotId &&
                input->registrations.size() == 1 &&
                manager.state(GlobalShortcutAction::Screenshot).status ==
                    GlobalShortcutStatus::Registered &&
                manager.state(GlobalShortcutAction::ToggleGlobalShortcuts).status ==
                    GlobalShortcutStatus::Failed,
            "reopening the gate must restore normal deterministic duplicate precedence");
}

void focusChangesCanTransferAnExemptBinding() {
    const snow_shot::storage::GlobalShortcutSettings settings;
    const bool previous = settings.focusedWindowRulesEnabled();
    require(settings.setFocusedWindowRulesEnabled(true), "enable automatic suppression");
    const shortcuts::ShortcutBinding shared{QStringLiteral("Ctrl+F10")};
    const shortcuts::ShortcutBinding unique{QStringLiteral("Ctrl+F11")};
    constexpr auto ordinary = GlobalShortcutAction::Screenshot;
    for (const auto exempt :
         {GlobalShortcutAction::ToggleGlobalShortcuts,
          GlobalShortcutAction::ToggleFocusedWindowRules, GlobalShortcutAction::GlobalCanvas}) {
        auto result = WindowMatch::Matched;
        int samples = 0;
        FocusedWindowMonitor monitor(nullptr);
        FocusedInputController focus(monitor, [&](const auto&) {
            ++samples;
            return result;
        });
        auto backend = std::make_unique<FakeBackend>();
        auto* native = backend.get();
        GlobalShortcutManager manager(std::move(backend), &focus);
        focus.initialize();
        manager.initialize();
        clearAll(manager);
        manager.setGlobalCanvasActive(exempt == GlobalShortcutAction::GlobalCanvas);
        require(manager.setShortcuts(ordinary, {shared}) &&
                    manager.setShortcuts(exempt, {shared, unique}),
                "configure a shared shortcut and an independent exempt shortcut");
        const int sharedId = registrationId(*native, shared.portableText);
        const int uniqueId = registrationId(*native, unique.portableText);
        require(sharedId && uniqueId &&
                    manager.state(exempt).status == GlobalShortcutStatus::Registered,
                "the exempt action owns both shortcuts during suppression");
        QList<GlobalShortcutAction> fired;
        QObject::connect(&manager, &GlobalShortcutManager::activated, &manager,
                         [&](auto action) { fired.append(action); });
        native->handler(sharedId);
        require(fired == QList{exempt}, "a stable suppressed window permits the exempt owner");
        fired.clear();
        result = WindowMatch::Stale;
        const int before = samples;
        native->handler(uniqueId);
        require(fired == QList{exempt} && samples == before,
                "a shortcut whose owner cannot change needs no foreground query");
        fired.clear();
        native->handler(sharedId);
        require(fired.isEmpty() && native->registrations.contains(sharedId),
                "unstable focus cannot confirm the owner of a shared shortcut");

        result = WindowMatch::Unmatched;
        monitor.foregroundChanged();
        native->handler(sharedId);
        const int restored = registrationId(*native, shared.portableText);
        require(fired.isEmpty() && restored && restored != sharedId &&
                    manager.state(ordinary).status == GlobalShortcutStatus::Registered &&
                    native->registrations.contains(uniqueId),
                "a pending focus change must transfer ownership before dispatching a stale ID");
        native->handler(restored);
        require(fired == QList{ordinary},
                "the restored registration dispatches the regular action");
        clearAll(manager);
    }
    require(settings.setFocusedWindowRulesEnabled(previous), "restore automatic suppression");
}

void focusedFullscreenEventsReleaseAndRestoreShortcuts(const QString& filter) {
    auto backend = std::make_unique<FakeBackend>();
    auto* input = backend.get();
    bool focusedFullscreen = false;
    bool focusedGame = false;
    int samples = 0;
    QPointer<FocusedWindowObserver> observer;
    const auto detect = [&](const FocusedWindowRules& rules) {
        require(observer, "subscribe before sampling the initial window");
        ++samples;
        return windowMatch(focusedFullscreen &&
                           (rules.fullscreen == FullscreenWindowFilter::AllWindows || focusedGame));
    };
    struct CompleteObserver final : FocusedWindowObserver {
        bool refreshTarget(bool) override {
            return true;
        }
    };
    FocusedWindowMonitor monitor([&] {
        auto source = std::make_unique<CompleteObserver>();
        observer = source.get();
        return source;
    });
    FocusedInputController focus(monitor, detect);
    GlobalShortcutManager manager(std::move(backend), &focus);
    focus.initialize();
    manager.initialize();
    clearAll(manager);
    require(manager.setShortcuts(GlobalShortcutAction::Screenshot, {QStringLiteral("Ctrl+F10")}),
            "configure fullscreen observation fixture");
    auto* poll = monitor.findChild<QTimer*>(QStringLiteral("focusedWindowPoll"));
    auto* refresh = focus.findChild<QTimer*>(QStringLiteral("focusedWindowRefresh"));
    require(poll && refresh && !poll->isActive() && !refresh->isActive() && !observer && !samples,
            "disabled monitoring must not subscribe, poll or inspect windows");
    auto& store = snow_shot::storage::ApplicationStorage::instance().configuration();
    const QString suppressionKey =
        QStringLiteral("global_shortcuts/disable_on_focused_fullscreen_window");
    const auto previousSuppression = store.value(suppressionKey);
    const QString filterKey = QStringLiteral("global_shortcuts/fullscreen_window_filter");
    const auto previousFilter = store.value(filterKey);
    require(store.setValues({{suppressionKey, true}, {filterKey, filter}}),
            "enable background fullscreen observation");
    require(observer && samples == 1 && poll->isActive() && !poll->isSingleShot() &&
                poll->interval() == 3000 && refresh->isSingleShot(),
            "subscribe and sample immediately with an independent three-second poll");
    const auto pollId = poll->id();
    QVector<bool> suppressionNotifications;
    QObject::connect(&focus, &FocusedInputController::shortcutSuppressionChanged, &manager,
                     [&](bool active) { suppressionNotifications.append(active); });
    const int oldId = registrationId(*input, QStringLiteral("Ctrl+F10"));

    observer->geometryChanged();
    observer->foregroundChanged();
    observer->foregroundChanged();
    observer->geometryChanged();
    require(samples == 1 && refresh->isActive() && refresh->interval() == 0,
            "defer inspection and prioritize foreground changes over resizes");
    focusedFullscreen = true;
    focusedGame = true;
    QCoreApplication::processEvents();
    require(samples == 2 && !refresh->isActive() && input->registrations.isEmpty() &&
                suppressionNotifications == QVector<bool>{true},
            "one check of the latest window releases hotkeys without a keyboard activation");

    const int registrations = input->registerCalls;
    const int removals = input->unregisterCalls;
    observer->foregroundChanged();
    QCoreApplication::processEvents();
    require(samples == 3 && input->registerCalls == registrations &&
                input->unregisterCalls == removals && suppressionNotifications.size() == 1,
            "unchanged results must not churn native registrations or notifications");

    focusedFullscreen = filter == QStringLiteral("game_windows");
    focusedGame = false;
    observer->geometryChanged();
    observer->geometryChanged();
    require(samples == 3 && refresh->isActive() && refresh->interval() > 0 &&
                QMetaObject::invokeMethod(refresh, "timeout", Qt::DirectConnection),
            "combine a burst of size changes until the window settles");
    const int restoredId = registrationId(*input, QStringLiteral("Ctrl+F10"));
    require(samples == 4 && poll->id() == pollId && restoredId != 0 && restoredId != oldId &&
                suppressionNotifications == QVector<bool>{true, false},
            "a size change restores hotkeys without postponing the fallback");

    int activations = 0;
    QObject::connect(&manager, &GlobalShortcutManager::activated, &manager,
                     [&](GlobalShortcutAction) { ++activations; });
    focusedFullscreen = true;
    focusedGame = true;
    observer->foregroundChanged();
    input->handler(restoredId);
    QCoreApplication::processEvents();
    require(samples == 5 && activations == 0 && input->registrations.isEmpty() &&
                suppressionNotifications == QVector<bool>{true, false, true},
            "activation consumes the pending focus check before dispatching a shortcut");
    focusedFullscreen = false;
    require(QMetaObject::invokeMethod(poll, "timeout", Qt::DirectConnection) && samples == 6 &&
                registrationId(*input, QStringLiteral("Ctrl+F10")) != 0,
            "polling restores unregistered hotkeys when a native event is missed");
    observer->foregroundChanged();
    require(store.setValues({{suppressionKey, previousSuppression}, {filterKey, previousFilter}}),
            "restore background fullscreen observation preference");
    QCoreApplication::processEvents();
    require(!observer && !poll->isActive() && !refresh->isActive() && samples == 6,
            "disabling monitoring destroys the observer and cancels queued work");
}

void fullscreenMonitoringSurvivesUnavailableEvents() {
    const snow_shot::storage::GlobalShortcutSettings settings;
    require(settings.setFocusedWindowRulesEnabled(true),
            "enable fullscreen detection before initialization");
    int subscriptions = 0;
    int samples = 0;
    bool fullscreen = true;
    QPointer<FocusedWindowObserver> observer;
    {
        FocusedWindowMonitor monitor([&]() -> std::unique_ptr<FocusedWindowObserver> {
            if (++subscriptions == 1)
                return nullptr;
            auto source = std::make_unique<FocusedWindowObserver>();
            observer = source.get();
            return source;
        });
        FocusedInputController focus(monitor, [&](const auto&) {
            ++samples;
            return windowMatch(fullscreen);
        });
        GlobalShortcutManager manager(std::make_unique<FakeBackend>(), &focus);
        focus.initialize();
        manager.initialize();
        auto* poll = monitor.findChild<QTimer*>(QStringLiteral("focusedWindowPoll"));
        require(subscriptions == 1 && focus.shortcutsSuppressed() && poll && poll->isActive() &&
                    poll->interval() == 1000,
                "failed subscription must not prevent initial detection or polling");
        fullscreen = false;
        require(QMetaObject::invokeMethod(poll, "timeout", Qt::DirectConnection) &&
                    !focus.shortcutsSuppressed() && subscriptions == 1,
                "polling alone restores inputs without repeated subscription attempts");
        require(settings.setFocusedWindowRulesEnabled(false) &&
                    settings.setFocusedWindowRulesEnabled(true) && observer,
                "re-enabling monitoring must subscribe again");
        observer->foregroundChanged();
        require(settings.setFocusedWindowRulesEnabled(false) && !observer &&
                    settings.setFocusedWindowRulesEnabled(true) && observer,
                "rapid toggles must replace the native subscription");
        const int before = samples;
        QCoreApplication::processEvents();
        require(samples == before, "a queued event from an earlier subscription must be discarded");
        observer->geometryChanged();
    }
    const int before = samples;
    QCoreApplication::processEvents();
    require(!observer && samples == before, "destruction stops observation and pending checks");
    require(settings.setFocusedWindowRulesEnabled(false), "restore fullscreen preference");
}

void disabledShortcutsReconcileEditsAvailabilityAndSuspension() {
    auto backend = std::make_unique<FakeBackend>();
    auto* input = backend.get();
    bool focusedFullscreen = false;
    FocusedWindowMonitor monitor(nullptr);
    FocusedInputController focus(monitor, [&focusedFullscreen](const auto&) {
        return focusedFullscreen ? WindowMatch::Matched : WindowMatch::Unmatched;
    });
    GlobalShortcutManager manager(std::move(backend), &focus);
    focus.initialize();
    manager.initialize();
    clearAll(manager);
    require(manager.setShortcuts(GlobalShortcutAction::Screenshot, {QStringLiteral("Ctrl+F10")}) &&
                manager.setShortcuts(GlobalShortcutAction::ToggleGlobalShortcuts,
                                     {QStringLiteral("Ctrl+F12")}),
            "configure disabled editing fixtures");
    auto& store = snow_shot::storage::ApplicationStorage::instance().configuration();
    const QString suppressionKey =
        QStringLiteral("global_shortcuts/disable_on_focused_fullscreen_window");
    const auto previousSuppression = store.value(suppressionKey);
    require(store.setValue(suppressionKey, true), "enable suspension fullscreen suppression");
    const int oldId = registrationId(*input, QStringLiteral("Ctrl+F10"));
    const int toggleId = registrationId(*input, QStringLiteral("Ctrl+F12"));
    manager.setGlobalShortcutsEnabled(false);
    const int registrationsWhileDisabled = input->registerCalls;
    require(manager.setShortcuts(GlobalShortcutAction::Screenshot, {QStringLiteral("Ctrl+F9")}),
            "edit a disabled hotkey");
    input->failures.insert(QStringLiteral("Ctrl+F9"),
                           {false, GlobalShortcutFailureReason::AlreadyInUse, 1234});
    input->availabilityHandler({});
    require(input->registerCalls == registrationsWhileDisabled &&
                input->registrations.size() == 1 && input->registrations.contains(toggleId),
            "edits and availability refreshes must not acquire disabled regular bindings");
    requireDisabled(manager, GlobalShortcutAction::Screenshot, {QStringLiteral("Ctrl+F9")});

    manager.setGlobalShortcutsEnabled(true);
    const auto conflict = manager.state(GlobalShortcutAction::Screenshot);
    require(conflict.status == GlobalShortcutStatus::Failed && conflict.bindings.size() == 1 &&
                !conflict.bindings.first().registered &&
                conflict.bindings.first().failureReason ==
                    GlobalShortcutFailureReason::AlreadyInUse &&
                conflict.bindings.first().nativeErrorCode == 1234 &&
                input->registrations.size() == 1 && input->registrations.contains(toggleId),
            "a shortcut claimed while disabled must report its current conflict when re-enabled");
    input->failures.clear();
    input->availabilityHandler({});
    const int restoredId = registrationId(*input, QStringLiteral("Ctrl+F9"));
    require(restoredId != 0 && restoredId != oldId &&
                manager.state(GlobalShortcutAction::Screenshot).status ==
                    GlobalShortcutStatus::Registered,
            "availability recovery must acquire the latest edited binding");

    bool suspensionObserved = false;
    QObject::connect(&manager, &GlobalShortcutManager::registrationsSuspended, &manager, [&] {
        const int registrationsBeforeCallback = input->registerCalls;
        manager.setGlobalShortcutsEnabled(false);
        require(manager.setShortcuts(GlobalShortcutAction::Screenshot, {QStringLiteral("Ctrl+F7")}),
                "edit a shortcut from a synchronous suspension listener");
        manager.setGlobalShortcutsEnabled(true);
        require(input->registrations.isEmpty() &&
                    input->registerCalls == registrationsBeforeCallback,
                "synchronous suspension listeners must not reacquire native registrations");
        suspensionObserved = true;
    });
    const auto suspension = manager.suspendRegistrations();
    require(suspensionObserved, "suspension listeners run before suspendRegistrations returns");
    const int registrationsWhileSuspended = input->registerCalls;
    manager.setGlobalShortcutsEnabled(false);
    require(manager.setShortcuts(GlobalShortcutAction::Screenshot, {QStringLiteral("Ctrl+F8")}),
            "edit a suspended and disabled hotkey");
    focusedFullscreen = true;
    focus.refresh();
    input->availabilityHandler({});
    require(input->registrations.isEmpty() && input->registerCalls == registrationsWhileSuspended,
            "gate changes and availability refreshes must respect recorder suspension");
    manager.resumeRegistrations(suspension);
    require(input->registrations.size() == 1 &&
                registrationId(*input, QStringLiteral("Ctrl+F12")) != 0,
            "resuming while disabled restores only control hotkeys");
    requireDisabled(manager, GlobalShortcutAction::Screenshot, {QStringLiteral("Ctrl+F8")});
    manager.setGlobalShortcutsEnabled(true);
    require(input->registrations.size() == 1,
            "manual re-enable must not override focused fullscreen suppression");
    focusedFullscreen = false;
    focus.refresh();
    const int latestId = registrationId(*input, QStringLiteral("Ctrl+F8"));
    require(latestId != 0 && latestId != restoredId && latestId != oldId &&
                input->registrations.size() == 2,
            "leaving fullscreen must register the latest edit after suspension");
    int activations = 0;
    QObject::connect(&manager, &GlobalShortcutManager::activated, &manager,
                     [&](GlobalShortcutAction action) {
                         if (action == GlobalShortcutAction::Screenshot) {
                             ++activations;
                         }
                     });
    input->handler(oldId);
    input->handler(restoredId);
    require(activations == 0, "disabled and suspended registration IDs must remain stale");
    input->handler(latestId);
    require(activations == 1, "the latest restored registration activates normally");
    require(store.setValue(suppressionKey, previousSuppression),
            "restore suspension fullscreen suppression preference");
}

#ifdef Q_OS_MACOS
struct SymbolicHotKeyFixture {
    SInt32 keyCode = kVK_ANSI_1;
    SInt32 modifiers = controlKey;
    bool enabled = false;
};

QList<SymbolicHotKeyFixture> symbolicHotKeys;
OSStatus symbolicLookupStatus = noErr;
OSStatus nativeRegistrationStatus = noErr;
int symbolicLookupCalls = 0;
int nativeRegistrationCalls = 0;
int nativeUnregistrationCalls = 0;
UInt32 lastNativeKey = 0;
UInt32 lastNativeModifiers = 0;
OptionBits lastNativeOptions = 0;

OSStatus copySymbolicHotKeyFixture(CFArrayRef* output) {
    ++symbolicLookupCalls;
    auto array = CFArrayCreateMutable(nullptr, 0, &kCFTypeArrayCallBacks);
    for (const auto& entry : symbolicHotKeys) {
        auto dictionary = CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks,
                                                    &kCFTypeDictionaryValueCallBacks);
        const auto code = CFNumberCreate(nullptr, kCFNumberSInt32Type, &entry.keyCode);
        const auto modifiers = CFNumberCreate(nullptr, kCFNumberSInt32Type, &entry.modifiers);
        CFDictionarySetValue(dictionary, kHISymbolicHotKeyCode, code);
        CFDictionarySetValue(dictionary, kHISymbolicHotKeyModifiers, modifiers);
        CFDictionarySetValue(dictionary, kHISymbolicHotKeyEnabled,
                             entry.enabled ? kCFBooleanTrue : kCFBooleanFalse);
        CFArrayAppendValue(array, dictionary);
        CFRelease(code);
        CFRelease(modifiers);
        CFRelease(dictionary);
    }
    *output = array;
    return symbolicLookupStatus;
}

OSStatus registerHotKeyFixture(UInt32 code, UInt32 modifiers, EventHotKeyID, EventTargetRef,
                               OptionBits options, EventHotKeyRef* output) {
    ++nativeRegistrationCalls;
    lastNativeKey = code;
    lastNativeModifiers = modifiers;
    lastNativeOptions = options;
    if (nativeRegistrationStatus != noErr) {
        return nativeRegistrationStatus;
    }
    for (const auto& entry : symbolicHotKeys) {
        if (static_cast<UInt32>(entry.keyCode) == code &&
            static_cast<UInt32>(entry.modifiers) == modifiers && options == kEventHotKeyExclusive) {
            return eventHotKeyExistsErr;
        }
    }
    *output = reinterpret_cast<EventHotKeyRef>(&nativeRegistrationCalls);
    return noErr;
}

OSStatus unregisterHotKeyFixture(EventHotKeyRef) {
    ++nativeUnregistrationCalls;
    return noErr;
}

void disabledMacOSSystemReservationsRemainUsable() {
    auto backend = createMacOSGlobalShortcutBackend(
        {copySymbolicHotKeyFixture, registerHotKeyFixture, unregisterHotKeyFixture});
    // Qt PortableText Meta represents physical Control on macOS.
    const shortcuts::ShortcutBinding controlOne{QStringLiteral("Meta+1")};
    symbolicHotKeys = {{kVK_ANSI_1, controlKey, false}};
    require(backend->registrationBatch().add(1, controlOne).registered &&
                lastNativeKey == kVK_ANSI_1 && lastNativeModifiers == controlKey &&
                lastNativeOptions == kEventHotKeyNoOptions,
            "disabled Control+1 system reservation must allow normal Carbon registration");
    backend->unregisterShortcut(1);
    require(nativeUnregistrationCalls == 1, "normal Carbon registration must be released");

    symbolicHotKeys.append({kVK_ANSI_1, controlKey, true});
    const int callsBeforeConflict = nativeRegistrationCalls;
    const auto conflict = backend->registrationBatch().add(2, controlOne);
    require(!conflict.registered &&
                conflict.failureReason == GlobalShortcutFailureReason::AlreadyInUse &&
                conflict.nativeErrorCode == eventHotKeyExistsErr &&
                nativeRegistrationCalls == callsBeforeConflict,
            "an enabled system owner must win even if a disabled entry also matches");

    symbolicHotKeys = {{kVK_ANSI_2, controlKey | shiftKey, false}};
    require(backend->registrationBatch().add(3, {QStringLiteral("Meta+Shift+2")}).registered &&
                lastNativeKey == kVK_ANSI_2 && lastNativeModifiers == (controlKey | shiftKey) &&
                lastNativeOptions == kEventHotKeyNoOptions,
            "disabled system reservations must work for other keys and modifier combinations");
    backend->unregisterShortcut(3);

    symbolicHotKeys = {{kVK_ANSI_1, controlKey, true}};
    require(backend->registrationBatch().add(4, {QStringLiteral("Ctrl+1")}).registered &&
                lastNativeModifiers == cmdKey && lastNativeOptions == kEventHotKeyExclusive,
            "Command+1 must remain distinct from the system's Control+1 reservation");
    backend->unregisterShortcut(4);

    symbolicHotKeys.clear();
    require(backend->registrationBatch().add(5, controlOne).registered &&
                lastNativeOptions == kEventHotKeyExclusive,
            "unreserved shortcuts must retain exclusive registration");
    backend->unregisterShortcut(5);
    nativeRegistrationStatus = eventHotKeyExistsErr;
    const auto nativeConflict = backend->registrationBatch().add(6, controlOne);
    require(!nativeConflict.registered &&
                nativeConflict.failureReason == GlobalShortcutFailureReason::AlreadyInUse &&
                nativeConflict.nativeErrorCode == eventHotKeyExistsErr,
            "real native registration conflicts must remain visible");
    nativeRegistrationStatus = noErr;
    symbolicLookupStatus = paramErr;
    const int callsBeforeLookupFailure = nativeRegistrationCalls;
    const auto lookupFailure = backend->registrationBatch().add(7, controlOne);
    require(!lookupFailure.registered &&
                lookupFailure.failureReason == GlobalShortcutFailureReason::SystemError &&
                lookupFailure.nativeErrorCode == paramErr &&
                nativeRegistrationCalls == callsBeforeLookupFailure,
            "failed system lookup must preserve the error without attempting registration");
    symbolicLookupStatus = noErr;
}

void macGroupInputTracksPhysicalKeys() {
    symbolicHotKeys.clear();
    QSet<CGKeyCode> down;
    bool available = true;
    MacOSHotKeyApi api{copySymbolicHotKeyFixture, registerHotKeyFixture, unregisterHotKeyFixture};
    api.keyDown = [&](CGKeyCode key) { return down.contains(key); };
    api.inputAvailable = [&] { return available; };
    auto backend = createMacOSGlobalShortcutBackend(api);
    require(backend->registrationBatch()
                .add(123, {QStringLiteral("Ctrl+Alt+Shift+Meta+F8")})
                .registered,
            "register injected macOS chord");
    for (const CGKeyCode key :
         {CGKeyCode(kVK_Command), CGKeyCode(kVK_RightCommand), CGKeyCode(kVK_Control),
          CGKeyCode(kVK_RightControl), CGKeyCode(kVK_Option), CGKeyCode(kVK_RightOption),
          CGKeyCode(kVK_Shift), CGKeyCode(kVK_RightShift), CGKeyCode(kVK_F8)}) {
        down = {key};
        require(backend->inputState(123)->anyShortcutKeyDown,
                "each macOS chord key delays release");
    }
    down = {CGKeyCode(kVK_F9)};
    require(!backend->inputState(123)->anyShortcutKeyDown,
            "unrelated macOS key does not delay release");
    down = {CGKeyCode(kVK_Escape)};
    require(backend->inputState(0)->escapeDown, "macOS Escape is observable without a binding");
    available = false;
    require(!backend->inputState(123), "unobservable macOS input is not a release");
}

void macOSSystemReservationChangesReconcileLiveBindings() {
    symbolicHotKeys = {{kVK_ANSI_1, controlKey, false}};
    auto backend = createMacOSGlobalShortcutBackend(
        {copySymbolicHotKeyFixture, registerHotKeyFixture, unregisterHotKeyFixture});
    auto* input = backend.get();
    GlobalShortcutManager manager(std::move(backend));
    manager.initialize();
    clearAll(manager);
    const int before = symbolicLookupCalls;
    require(manager.setShortcuts(GlobalShortcutAction::Screenshot,
                                 {{QStringLiteral("Meta+1")}, {QStringLiteral("Ctrl+1")}}),
            "configure a system-reserved binding and an independent binding");
    require(symbolicLookupCalls == before + 1,
            "both bindings share one system reservation snapshot");
    manager.setGlobalShortcutsEnabled(false);
    require(symbolicLookupCalls == before + 1,
            "releasing bindings needs no system reservation query");
    manager.setGlobalShortcutsEnabled(true);
    require(symbolicLookupCalls == before + 2, "restoring the batch takes one fresh snapshot");
    require(manager.state(GlobalShortcutAction::Screenshot).status ==
                GlobalShortcutStatus::Registered,
            "disabled system reservation must initially be usable");
    int stateChanges = 0;
    QObject::connect(&manager, &GlobalShortcutManager::stateChanged, &manager,
                     [&](GlobalShortcutAction action, const GlobalShortcutRegistrationState&) {
                         if (action == GlobalShortcutAction::Screenshot) {
                             ++stateChanges;
                         }
                     });
    const int registrationsBefore = nativeRegistrationCalls;
    const int unregistrationsBefore = nativeUnregistrationCalls;
    symbolicHotKeys.first().enabled = true;
    input->refreshAvailability();
    const auto conflict = manager.state(GlobalShortcutAction::Screenshot);
    require(
        conflict.status == GlobalShortcutStatus::PartiallyRegistered &&
            conflict.bindings.first().failureReason == GlobalShortcutFailureReason::AlreadyInUse &&
            conflict.bindings.first().nativeErrorCode == eventHotKeyExistsErr &&
            conflict.bindings.last().registered && stateChanges == 1 &&
            nativeRegistrationCalls == registrationsBefore &&
            nativeUnregistrationCalls == unregistrationsBefore + 1,
        "enabling a system shortcut must invalidate only its live binding and publish conflict");
    input->refreshAvailability();
    require(stateChanges == 1 && nativeRegistrationCalls == registrationsBefore &&
                nativeUnregistrationCalls == unregistrationsBefore + 1,
            "unchanged reservations must not churn registrations or state notifications");
    symbolicHotKeys.first().enabled = false;
    input->refreshAvailability();
    require(manager.state(GlobalShortcutAction::Screenshot).status ==
                    GlobalShortcutStatus::Registered &&
                stateChanges == 2 && nativeRegistrationCalls == registrationsBefore + 1 &&
                lastNativeOptions == kEventHotKeyNoOptions,
            "disabling the system shortcut must automatically recover the failed binding");
    symbolicHotKeys.clear();
    input->refreshAvailability();
    require(manager.state(GlobalShortcutAction::Screenshot).status ==
                    GlobalShortcutStatus::Registered &&
                stateChanges == 2 && nativeRegistrationCalls == registrationsBefore + 2 &&
                nativeUnregistrationCalls == unregistrationsBefore + 2 &&
                lastNativeOptions == kEventHotKeyExclusive,
            "removing a reservation must restore exclusive ownership without changing UI state");
    symbolicHotKeys = {{kVK_ANSI_1, controlKey, false}};
    input->refreshAvailability();
    require(lastNativeOptions == kEventHotKeyNoOptions &&
                nativeRegistrationCalls == registrationsBefore + 3,
            "new disabled reservations must downgrade only the matching registration");
    const auto suspension = manager.suspendRegistrations();
    const int suspendedCalls = nativeRegistrationCalls;
    symbolicHotKeys.first().enabled = true;
    input->refreshAvailability();
    symbolicHotKeys.first().enabled = false;
    input->refreshAvailability();
    require(nativeRegistrationCalls == suspendedCalls,
            "system changes must not register shortcuts while capture has suspended them");
    manager.resumeRegistrations(suspension);
    require(manager.state(GlobalShortcutAction::Screenshot).status ==
                GlobalShortcutStatus::Registered,
            "resume must use current system reservations");
    symbolicLookupStatus = paramErr;
    input->refreshAvailability();
    const auto failedLookup = manager.state(GlobalShortcutAction::Screenshot);
    require(failedLookup.status == GlobalShortcutStatus::Failed &&
                failedLookup.bindings.first().failureReason ==
                    GlobalShortcutFailureReason::SystemError &&
                failedLookup.bindings.first().nativeErrorCode == paramErr,
            "reservation lookup errors must not leave stale success states");
    symbolicLookupStatus = noErr;
    input->refreshAvailability();
    require(manager.state(GlobalShortcutAction::Screenshot).status ==
                GlobalShortcutStatus::Registered,
            "successful lookup after an error must recover live bindings");
    // Equivalent ordering and duplicate entries must not trigger a reconcile.
    const int callsBeforeEquivalent = nativeRegistrationCalls;
    const int releasesBeforeEquivalent = nativeUnregistrationCalls;
    symbolicHotKeys.append(symbolicHotKeys.first());
    input->refreshAvailability();
    require(nativeRegistrationCalls == callsBeforeEquivalent &&
                nativeUnregistrationCalls == releasesBeforeEquivalent,
            "equivalent reservation snapshots must not churn native registrations");

    // Registration itself may observe an enabled owner between polling ticks.
    require(manager.setShortcuts(GlobalShortcutAction::Screenshot, {}), "remove live bindings");
    symbolicHotKeys = {{kVK_ANSI_1, controlKey, true}};
    require(manager.setShortcuts(GlobalShortcutAction::Screenshot, {{QStringLiteral("Meta+1")}}) &&
                manager.state(GlobalShortcutAction::Screenshot).status ==
                    GlobalShortcutStatus::Failed,
            "an explicit edit must read current reservations before the next timer tick");
    symbolicHotKeys.first().enabled = false;
    input->refreshAvailability();
    require(
        manager.state(GlobalShortcutAction::Screenshot).status == GlobalShortcutStatus::Registered,
        "a failed edit between ticks must recover even when settings revert to the last snapshot");
    symbolicHotKeys.clear();
}
#endif

void nativeRegistrationProbe() {
#ifdef Q_OS_MACOS
    bool focusedFullscreen = false;
    FocusedWindowMonitor monitor(nullptr);
    FocusedInputController focus(monitor, [&focusedFullscreen](const auto&) {
        return focusedFullscreen ? WindowMatch::Matched : WindowMatch::Unmatched;
    });
    GlobalShortcutManager manager(nullptr, &focus);
    focus.initialize();
    manager.initialize();
    clearAll(manager);
    EventHotKeyRef probe = nullptr;
    const EventHotKeyID id{0x53536854, 0x6A01}; // "SShT"
    const OSStatus probeStatus = RegisterEventHotKey(
        90, cmdKey | shiftKey, id, GetApplicationEventTarget(), kEventHotKeyExclusive, &probe);
    require(probeStatus == noErr && probe != nullptr,
            "permission-free Carbon hotkey probe must register");
    require(
        manager.setShortcuts(GlobalShortcutAction::Screenshot, {QStringLiteral("Ctrl+Shift+F20")}),
        "persist native conflict probe binding");
    const auto conflict = manager.state(GlobalShortcutAction::Screenshot).bindings.first();
    require(!conflict.registered &&
                conflict.failureReason == GlobalShortcutFailureReason::AlreadyInUse &&
                conflict.nativeErrorCode == static_cast<qint64>(eventHotKeyExistsErr),
            "Carbon exclusive conflict and signed OSStatus must be reported");
    require(UnregisterEventHotKey(probe) == noErr, "release direct Carbon probe");
    require(manager.setShortcuts(GlobalShortcutAction::Screenshot, {}) &&
                manager.setShortcuts(GlobalShortcutAction::Screenshot,
                                     {QStringLiteral("Ctrl+Shift+F20")}) &&
                manager.state(GlobalShortcutAction::Screenshot).status ==
                    GlobalShortcutStatus::Registered,
            "Carbon binding must unregister and re-register after a conflict disappears");
    for (const bool fullscreenSuppression : {false, true}) {
        auto& store = snow_shot::storage::ApplicationStorage::instance().configuration();
        const QString suppressionKey =
            QStringLiteral("global_shortcuts/disable_on_focused_fullscreen_window");
        const auto previousSuppression = store.value(suppressionKey);
        if (fullscreenSuppression) {
            require(store.setValue(suppressionKey, true), "enable native fullscreen suppression");
            focusedFullscreen = true;
            focus.refresh();
        } else {
            manager.setGlobalShortcutsEnabled(false);
        }
        probe = nullptr;
        require(RegisterEventHotKey(90, cmdKey | shiftKey, id, GetApplicationEventTarget(),
                                    kEventHotKeyExclusive, &probe) == noErr &&
                    probe != nullptr,
                "disabled Carbon shortcuts must be claimable by another native owner");
        require(UnregisterEventHotKey(probe) == noErr, "release disabled Carbon probe");
        if (fullscreenSuppression) {
            focusedFullscreen = false;
            focus.refresh();
        } else {
            manager.setGlobalShortcutsEnabled(true);
        }
        require(manager.state(GlobalShortcutAction::Screenshot).status ==
                    GlobalShortcutStatus::Registered,
                "Carbon shortcuts must reacquire ownership when their gate reopens");
        require(store.setValue(suppressionKey, previousSuppression),
                "restore native fullscreen suppression preference");
    }
#elif defined(Q_OS_WIN)
    bool focusedFullscreen = false;
    FocusedWindowMonitor monitor(nullptr);
    FocusedInputController focus(monitor, [&focusedFullscreen](const auto&) {
        return focusedFullscreen ? WindowMatch::Matched : WindowMatch::Unmatched;
    });
    GlobalShortcutManager manager(nullptr, &focus);
    focus.initialize();
    manager.initialize();
    clearAll(manager);
    constexpr int probeId = 0x6A01;
    const bool available =
        RegisterHotKey(nullptr, probeId, MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, VK_F20) != FALSE;
    if (!available) {
        std::cout << "Windows native lifecycle probe skipped: shortcut unavailable (error "
                  << GetLastError() << ")\n";
        return;
    }
    require(
        manager.setShortcuts(GlobalShortcutAction::Screenshot, {QStringLiteral("Ctrl+Shift+F20")}),
        "persist Windows native probe binding");
    const auto result = manager.state(GlobalShortcutAction::Screenshot).bindings.first();
    require(!result.registered && result.failureReason == GlobalShortcutFailureReason::AlreadyInUse,
            "Windows native registration must observe the direct probe");
    require(UnregisterHotKey(nullptr, probeId) != FALSE, "release Windows direct probe");
    require(manager.setShortcuts(GlobalShortcutAction::Screenshot, {}) &&
                manager.setShortcuts(GlobalShortcutAction::Screenshot,
                                     {QStringLiteral("Ctrl+Shift+F20")}) &&
                manager.state(GlobalShortcutAction::Screenshot).status ==
                    GlobalShortcutStatus::Registered,
            "Windows binding must recover after releasing a conflicting native owner");
    for (const bool fullscreenSuppression : {false, true}) {
        auto& store = snow_shot::storage::ApplicationStorage::instance().configuration();
        const QString suppressionKey =
            QStringLiteral("global_shortcuts/disable_on_focused_fullscreen_window");
        const auto previousSuppression = store.value(suppressionKey);
        if (fullscreenSuppression) {
            require(store.setValue(suppressionKey, true), "enable native fullscreen suppression");
            focusedFullscreen = true;
            focus.refresh();
        } else {
            manager.setGlobalShortcutsEnabled(false);
        }
        require(RegisterHotKey(nullptr, probeId, MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, VK_F20) !=
                    FALSE,
                "disabled Windows shortcuts must be claimable by another native owner");
        require(UnregisterHotKey(nullptr, probeId) != FALSE, "release disabled Windows probe");
        if (fullscreenSuppression) {
            focusedFullscreen = false;
            focus.refresh();
        } else {
            manager.setGlobalShortcutsEnabled(true);
        }
        require(manager.state(GlobalShortcutAction::Screenshot).status ==
                    GlobalShortcutStatus::Registered,
                "Windows shortcuts must reacquire ownership when their gate reopens");
        require(store.setValue(suppressionKey, previousSuppression),
                "restore native fullscreen suppression preference");
    }
#endif
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
#ifdef Q_OS_WIN
    if (application.arguments().contains(QStringLiteral("--native-fullscreen-fixture-child")))
        return runNativeFullscreenFixture();
#endif
    QTemporaryDir temporary;
    require(temporary.isValid(), "test storage directory must be available");
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    require(storage
                .initialize({.executableDirectory = temporary.filePath(QStringLiteral("bin")),
                             .appDataDirectory = temporary.path()})
                .success,
            "initialize shortcut test storage");
#ifdef Q_OS_WIN
    if (application.arguments().contains(QStringLiteral("--native-fullscreen-game-smoke"))) {
        const bool success = nativeFullscreenGameClassificationProbe();
        storage.shutdown();
        return success ? 0 : 1;
    }
#endif
    fullscreenGameFilterControlsRegistration();
    specificAppsShareTheWindowRules();
    unstableFocusCannotAdmitAnActivation();
    require(snow_shot::storage::GlobalShortcutSettings().setFullscreenWindowFilter(
                QStringLiteral("all_windows")),
            "legacy fullscreen fixtures explicitly test all-window suppression");
    validationCoversSupportedAndRejectedKeys();
    if (application.arguments().contains(QStringLiteral("--hidden-tools-only"))) {
        hiddenFloatingToolsPreserveGlobalShortcuts();
        storage.shutdown();
        return 0;
    }
    screenshotQuickActionShortcutsRegisterActivateAndPersist();
    remoteBindingsReconcileAsOneConfiguration();
    focusAndBindingChangesReconcileTogether();
    switchGroupShortcutPersistsAndReportsBinding();
#ifdef Q_OS_WIN
    nativeGroupKeyStateUsesEveryShortcutKey();
#endif
    pinnedManagementShortcutCanBeAssignedAndRestored();
    hideShowAllWindowsShortcutCanBeAssignedAndRestored();
    globalCanvasShortcutCanBeAssignedAndRestored();
    selectedImagesShortcutsRegisterAndPersist(GlobalShortcutAction::StitchSelectedImages);
    selectedImagesShortcutsRegisterAndPersist(GlobalShortcutAction::SplitSelectedImages);
    selectedImagesShortcutsRegisterAndPersist(GlobalShortcutAction::EditSelectedImages);
    selectedImagesShortcutsRegisterAndPersist(GlobalShortcutAction::CompressSelectedImages);
    globalCanvasFullscreenGateTracksSession();
    backendAvailabilityInvalidatesOwnershipAndRecovers();
#ifdef Q_OS_MACOS
    disabledMacOSSystemReservationsRemainUsable();
    macOSSystemReservationChangesReconcileLiveBindings();
    macGroupInputTracksPhysicalKeys();
#endif
    ownFullscreenFocusPreservesAndRestoresShortcuts();
    deterministicOwnershipPartialFailureAndSuspension();
    toggleShortcutSurvivesGlobalShortcutDisablement();
    focusedFullscreenSuppressionPublishesState();
    fullscreenToggleSurvivesFullscreenSuppression();
    gateControlShortcutsSurviveBothShortcutGates();
    shortcutGatesApplyBeforeInitialRegistration();
    disabledDuplicateBindingBecomesAvailableToGateControl();
    focusChangesCanTransferAnExemptBinding();
    focusedFullscreenEventsReleaseAndRestoreShortcuts(QStringLiteral("all_windows"));
    focusedFullscreenEventsReleaseAndRestoreShortcuts(QStringLiteral("game_windows"));
    fullscreenMonitoringSurvivesUnavailableEvents();
    disabledShortcutsReconcileEditsAvailabilityAndSuspension();
    if (application.arguments().contains(QStringLiteral("--native-registration-smoke"))) {
        nativeRegistrationProbe();
    }
    storage.shutdown();
    return 0;
}
