#include "snow_shot/presentation/globalmousemanager.h"
#include "snow_shot/platform/applicationpath.h"
#include "snow_shot/presentation/globalshortcutmanager.h"
#include "snow_shot/presentation/focusedinputcontroller.h"
#include "snow_shot/presentation/screenshotglobalmousedrag.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/settingsadapters.h"

#include <QApplication>
#include <QHash>
#include <QJsonObject>
#include <QJsonArray>
#include <QPointer>
#include <QTemporaryDir>
#include <QTimer>
#include <array>
#include <atomic>
#include <cstdlib>
#include <iostream>

#ifdef Q_OS_WIN
void globalMouseNativeActivationKeyTests();
void globalMouseNativePerformanceTests();
void globalMouseNativeStopFromWorkerThreadTests();
#endif

namespace {
using namespace snow_shot::presentation;
using Action = settings::SettingsGlobalMouseAction;
using InputKind = GlobalMouseInput::Kind;
using EventKind = GlobalMouseDragEvent::Kind;

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

GlobalMouseConfiguration configured(Qt::MouseButton button = Qt::LeftButton) {
    return {{{Action::ScreenshotCopy, GlobalMouseModifier::Control, button}}, true};
}

void everyCombinationMatchesExactlyAndLatchesItsAction() {
    GlobalMouseGesture empty;
    require(!empty.handle({InputKind::Release, {}, Qt::NoButton}, {}).consumed,
            "an unrecognized release must never acquire button ownership");
#ifdef Q_OS_MACOS
    const std::array keys{QStringLiteral("command"), QStringLiteral("control"),
                          QStringLiteral("option"), QStringLiteral("shift")};
#else
    const std::array keys{QStringLiteral("windows"), QStringLiteral("ctrl"), QStringLiteral("alt"),
                          QStringLiteral("shift")};
#endif
    const std::array buttons{QStringLiteral("left_drag"), QStringLiteral("right_drag"),
                             QStringLiteral("wheel_drag"), QStringLiteral("side_button_1_drag"),
                             QStringLiteral("side_button_2_drag")};
    const std::array actions{Action::ScreenshotCopy,        Action::ScreenshotPinToScreen,
                             Action::ScreenshotOcr,         Action::ScreenshotOcrCopy,
                             Action::ScreenshotTranslation, Action::ScreenshotQuickSave,
                             Action::ScreenshotSave,        Action::ScreenRecording};
    for (const auto& key : keys) {
        for (const auto& button : buttons) {
            for (const auto action : actions) {
                const auto binding = globalMouseBinding(action, {{key}, button});
                require(binding.has_value(), "every settings option must have a native binding");
                GlobalMouseConfiguration config{{*binding}, true};
                GlobalMouseGesture gesture;
                GlobalMouseInput press{
                    InputKind::Press, {-200, 50}, binding->button, binding->modifiers};
                auto extra = press;
                extra.modifiers |= binding->modifiers == GlobalMouseModifier::Control
                                       ? GlobalMouseModifier::Shift
                                       : GlobalMouseModifier::Control;
                require(!gesture.handle(extra, config).event, "extra modifiers must not activate");
                extra.modifiers = {};
                require(!gesture.handle(extra, config).event,
                        "a bare mouse press must pass through");
                const auto begin = gesture.handle(press, config);
                require(begin.consumed && begin.event && begin.event->kind == EventKind::Begin &&
                            begin.event->position == press.position &&
                            begin.event->action == action,
                        "the press must latch its coordinates and action");
                require(begin.activationModifiers == binding->modifiers,
                        "the initiating physical modifiers must be latched for native ownership");
                config.bindings.clear();
                config.captureAvailable = false;
                auto move = gesture.handle({InputKind::Move, {70, 80}}, config);
                require(
                    move.event && move.event->id == begin.event->id &&
                        move.event->kind == EventKind::Update && !move.consumed,
                    "modifier release and configuration changes must preserve the drag and cursor");
                auto finish =
                    gesture.handle({InputKind::Release, {72, 83}, binding->button}, config);
                require(finish.consumed && finish.event &&
                            finish.event->kind == EventKind::Finish &&
                            finish.event->id == begin.event->id && finish.event->action == action &&
                            finish.event->position == QPoint(72, 83),
                        "initiating release must carry the final position and original action");
                require(
                    !gesture.handle({InputKind::Release, {72, 83}, binding->button}, config).event,
                    "duplicate releases must never execute twice");
                auto cancel = gesture.handle({InputKind::Cancel, {}, Qt::NoButton}, config);
                require(cancel.event && cancel.event->id == begin.event->id,
                        "Escape must cancel a released gesture still awaiting capture readiness");
            }
        }
    }
    require(!globalMouseBinding(Action::ScreenshotCopy, {}), "unset combinations must not bind");
    require(!globalMouseBinding(Action::ScreenshotCopy, {{QStringLiteral("bad")}, buttons[0]}),
            "invalid modifiers must not bind");
    require(!globalMouseBinding(Action::ScreenshotCopy, {{keys[0]}, QStringLiteral("bad")}),
            "invalid buttons must not bind");
}

void multipleKeysMustBeHeldTogetherOnlyAtActivation() {
#ifdef Q_OS_MACOS
    const std::array keys{QStringLiteral("control"), QStringLiteral("shift"),
                          QStringLiteral("option"), QStringLiteral("command")};
#else
    const std::array keys{QStringLiteral("ctrl"), QStringLiteral("shift"), QStringLiteral("alt"),
                          QStringLiteral("windows")};
#endif
    const std::array modifiers{GlobalMouseModifier::Control, GlobalMouseModifier::Shift,
                               GlobalMouseModifier::Alt,
#ifdef Q_OS_MACOS
                               GlobalMouseModifier::Command};
#else
                               GlobalMouseModifier::Super};
#endif
    for (int configuredMask = 1; configuredMask < 16; ++configuredMask) {
        QStringList selected;
        for (int bit = 0; bit < 4; ++bit) {
            if ((configuredMask & (1 << bit)) != 0) {
                selected.push_back(keys.at(static_cast<std::size_t>(bit)));
            }
        }
        const auto binding = globalMouseBinding(Action::ScreenshotTranslation,
                                                {selected, QStringLiteral("left_drag")});
        require(binding.has_value(), "every nonempty key subset must bind");
        const GlobalMouseConfiguration config{{*binding}, true};
        for (int heldMask = 0; heldMask < 16; ++heldMask) {
            GlobalMouseGesture gesture;
            GlobalMouseModifiers held;
            for (int bit = 0; bit < 4; ++bit) {
                if ((heldMask & (1 << bit)) != 0) {
                    held |= modifiers.at(static_cast<std::size_t>(bit));
                }
            }
            const auto result =
                gesture.handle({InputKind::Press, {20, 30}, Qt::LeftButton, held}, config);
            require(result.event.has_value() == (configuredMask == heldMask),
                    "only the complete simultaneous configured chord may activate");
            if (result.event) {
                const auto move = gesture.handle({InputKind::Move, {50, 70}}, {});
                const auto finish =
                    gesture.handle({InputKind::Release, {60, 80}, Qt::LeftButton}, {});
                require(
                    move.event && finish.event && finish.event->id == result.event->id &&
                        finish.event->action == Action::ScreenshotTranslation,
                    "activation must latch the action despite key release and settings changes");
            }
        }
    }
}

void directButtonDragPreservesQtInputAndLatchesAction() {
    GlobalMouseGesture gesture;
    const auto begin = gesture.beginButtonDrag(Action::ScreenshotOcr, {-20, 30});
    require(begin.event && begin.event->fromSettingsButton,
            "direct presses carry their admission origin");
    require(begin.event && !begin.consumed && begin.activationModifiers == GlobalMouseModifiers{} &&
                begin.event->action == Action::ScreenshotOcr &&
                begin.event->position == QPoint(-20, 30),
            "direct drags must start without activation keys and preserve the Qt press");
    require(!gesture.beginButtonDrag(Action::ScreenshotCopy, {}).event,
            "another action must not replace a pending drag");
    require(gesture.handle({InputKind::Press, {20, 35}, Qt::RightButton}, {}).consumed,
            "a secondary press during the preview belongs to the gesture");
    require(!gesture.handle({InputKind::Press, {20, 40}, Qt::LeftButton}, {}).consumed,
            "a repeated preview press must keep Qt ownership");
    require(gesture.handle({InputKind::Move, {50, 80}}, {}).event.has_value(),
            "direct drag movement must survive disabled global capture settings");
    const auto finish = gesture.handle({InputKind::Release, {60, 90}, Qt::LeftButton}, {});
    require(finish.event && finish.event->kind == EventKind::Finish && !finish.consumed &&
                finish.event->id == begin.event->id &&
                finish.event->action == Action::ScreenshotOcr,
            "the original action must finish once and forward its balanced Qt release");
    require(!gesture.handle({InputKind::Release, {60, 90}, Qt::LeftButton}, {}).event,
            "duplicate local releases must not execute twice");
    gesture.cancel(begin.event->id);
    const auto extra = gesture.handle({InputKind::Release, {}, Qt::RightButton}, {});
    require(extra.consumed && !extra.event, "the secondary release drains after the preview");
    const auto next = gesture.beginButtonDrag(Action::ScreenshotPinToScreen, {});
    require(next.event.has_value(), "a completed local drag must allow another gesture");
    gesture.cancel(next.event->id);
    require(!gesture.handle({InputKind::Release, {}, Qt::LeftButton}, {}).consumed,
            "cancelled local drags must still forward the Qt release");
}

void suppressionAndCancellationPreserveInputPairs() {
    auto config = configured();
    GlobalMouseGesture gesture;
    const GlobalMouseInput press{
        InputKind::Press, {10, 10}, Qt::LeftButton, GlobalMouseModifier::Control};
    config.captureAvailable = false;
    require(!gesture.handle(press, config).consumed, "busy capture must leave desktop input alone");
    config.captureAvailable = true;
    config.bindings.push_back(
        {Action::ScreenshotPinToScreen, GlobalMouseModifier::Control, Qt::LeftButton});
    require(!gesture.handle(press, config).event, "ambiguous persisted bindings must fail closed");
    config.bindings.removeLast();
    auto injected = press;
    injected.injected = true;
    require(!gesture.handle(injected, config).event, "injected input must not start a capture");
    auto chord = press;
    chord.heldButtons = Qt::RightButton;
    require(!gesture.handle(chord, config).consumed,
            "global mouse must not take over another application drag already in progress");
    const auto begin = gesture.handle(press, config);
    require(begin.event.has_value(), "valid gesture must start");
    const auto repeated = gesture.handle(press, config);
    require(repeated.consumed && !repeated.event, "a claimed repeat must never start a new drag");
    require(gesture.handle({InputKind::Press, {}, Qt::BackButton}, config).consumed,
            "additional button presses must be swallowed during the drag");
    require(!gesture.handle({InputKind::Release, {}, Qt::BackButton}, config).event,
            "another button cannot finish the drag");
    gesture.cancel(begin.event->id + 1);
    require(gesture.active(), "stale cancellation must not touch the active gesture");
    gesture.cancel(begin.event->id);
    require(!gesture.active(), "cancellation must stop drag notifications");
    const auto release = gesture.handle({InputKind::Release, {}, Qt::LeftButton}, config);
    require(release.consumed && !release.event, "cancel must drain the swallowed initiating press");
    require(gesture.handle(press, config).event.has_value(),
            "a fresh gesture must work after cancellation");
}

void selectionRetainsThePhysicalAnchorUntilReady() {
    ScreenshotGlobalMouseDrag drag;
    drag.begin(1, {-100, 50}, GlobalMouseCoordinateSpace::DesktopPoints);
    require(drag.coordinateSpace() == GlobalMouseCoordinateSpace::DesktopPoints,
            "macOS desktop coordinates must retain their unit while capture is pending");
    drag.reset();
    require(drag.coordinateSpace() == GlobalMouseCoordinateSpace::PhysicalPixels,
            "reset must discard the previous coordinate space");
    drag.begin(42, {-500, -300});
    require(drag.update(42, {800, 600}) && !drag.ready(), "early moves must be buffered");
    require(drag.update(42, {750, 550}, true), "early release must be buffered");
    require(!drag.update(42, {900, 900}) && !drag.update(41, {0, 0}, true),
            "late moves and stale events must not change the release point");
    drag.setReady();
    require(drag.start() == QPoint(-500, -300) && drag.end() == QPoint(750, 550) && drag.released(),
            "capture readiness must preserve the original anchor and final release");
    const QRectF bounds(-600, -400, 2400, 1600);
    for (const QPointF end :
         {QPointF(-550, -350), QPointF(-450, -350), QPointF(-550, -250), QPointF(-450, -250)}) {
        const QRectF selection = ScreenshotGlobalMouseDrag::selection(drag.start(), end, bounds);
        require(selection.size() == QSizeF(50, 50),
                "all drag directions must normalize consistently");
    }
    require(ScreenshotGlobalMouseDrag::selection({0, 0}, {1, 1}, bounds).size() == QSizeF(1, 1),
            "one physical pixel in both dimensions is usable");
    require(ScreenshotGlobalMouseDrag::selection({0, 0}, {0, 30}, bounds).isEmpty() &&
                ScreenshotGlobalMouseDrag::selection({0, 0}, {30, 0}, bounds).isEmpty() &&
                ScreenshotGlobalMouseDrag::selection({0, 0}, {0, 0}, bounds).isEmpty(),
            "empty and single-axis gestures must not expand to a usable selection");
    require(ScreenshotGlobalMouseDrag::selection({-900, -900}, {9000, 9000}, bounds) == bounds,
            "selection endpoints must stay within the captured desktop");
    drag.reset();
    drag.setReady();
    require(!drag.active() && !drag.update(42, {0, 0}, true),
            "cancelled sessions cannot be revived");
}

class FakeBackend final : public GlobalMouseBackend {
  public:
    void start(Handler callback, FailureHandler error) override {
        handler = std::move(callback);
        failure = std::move(error);
        ++starts;
    }
    void stop() override {
        ++stops;
    }
    void configure(const GlobalMouseConfiguration& value) override {
        ++configurations;
        configuration = value;
    }
    void cancel(quint64 id) override {
        cancelled = id;
    }
    void beginButtonDrag(Action action) override {
        buttonAction = action;
        ++buttonDrags;
    }
    bool shortcutKeyDown(quint32) const override {
        return false;
    }
    void setStateHandler(StateHandler value) override {
        stateHandler = std::move(value);
    }
    StateHandler stateHandler;
    Action buttonAction = Action::ScreenshotCopy;
    int buttonDrags = 0;
    Handler handler;
    FailureHandler failure;
    GlobalMouseConfiguration configuration;
    int configurations = 0;
    quint64 cancelled = 0;
    int starts = 0;
    int stops = 0;
};

class FakeShortcutBackend final : public GlobalShortcutBackend {
  public:
    void setActivationHandler(ActivationHandler value) override {
        handler = std::move(value);
    }
    GlobalShortcutValidationResult
    validateShortcut(const snow_shot::shortcuts::ShortcutBinding& shortcut) const override {
        return {shortcut.portableText, true, GlobalShortcutFailureReason::None, shortcut};
    }
    GlobalShortcutBackendResult
    registerShortcut(int id, const snow_shot::shortcuts::ShortcutBinding& shortcut) override {
        registrations.insert(id, shortcut);
        return {true};
    }
    void unregisterShortcut(int id) override {
        registrations.remove(id);
    }

    ActivationHandler handler;
    QHash<int, snow_shot::shortcuts::ShortcutBinding> registrations;
};

void fullscreenSuppressionRespectsInputScope() {
    QTemporaryDir temporary;
    require(temporary.isValid(), "test storage directory must be available");
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    static_cast<void>(
        storage.initialize({temporary.filePath(QStringLiteral("bin")), temporary.path()}));
    require(storage.isInitialized(), "test storage must initialize");
    auto& store = storage.configuration();
    const snow_shot::storage::GlobalShortcutSettings settings;
    require(settings.setFullscreenWindowFilter(QStringLiteral("all_windows")),
            "test all-window hotkey suppression");
    const QString fullscreenKey =
        QStringLiteral("global_shortcuts/disable_on_focused_fullscreen_window");
    require(store.setValue(fullscreenKey, true), "initial fullscreen suppression must persist");
    require(
        store.setValue(QStringLiteral("global_mouse/screenshot_copy"),
                       QJsonObject{{QStringLiteral("activation_key"),
                                    QJsonArray{globalMouseActivationKeys().at(0)}},
                                   {QStringLiteral("mouse_button"), QStringLiteral("left_drag")}}),
        "configure a mouse binding independently of platform defaults");
    {
        bool fullscreen = true;
        bool fullscreenGame = false;
        QString focusedApp;
        int samples = 0;
        bool stale = false;
        auto shortcutBackend = std::make_unique<FakeShortcutBackend>();
        auto* shortcutInput = shortcutBackend.get();
        QPointer<snow_shot::platform::FocusedWindowObserver> observer;
        snow_shot::platform::FocusedWindowMonitor monitor([&] {
            auto source = std::make_unique<snow_shot::platform::FocusedWindowObserver>();
            observer = source.get();
            return source;
        });
        FocusedInputController focus(
            monitor, [&](const snow_shot::platform::FocusedWindowRules& rules) {
                using snow_shot::platform::FullscreenWindowFilter;
                using snow_shot::platform::WindowMatch;
                ++samples;
                if (stale)
                    return WindowMatch::Stale;
                const bool matched =
                    rules.appPaths.contains(focusedApp) ||
                    (fullscreen &&
                     (rules.fullscreen == FullscreenWindowFilter::AllWindows ||
                      (rules.fullscreen == FullscreenWindowFilter::GameWindows && fullscreenGame)));
                return matched ? WindowMatch::Matched : WindowMatch::Unmatched;
            });
        GlobalShortcutManager shortcuts(std::move(shortcutBackend), &focus);
        auto mouseBackend = std::make_unique<FakeBackend>();
        auto* mouseInput = mouseBackend.get();
        GlobalMouseManager mouse(std::move(mouseBackend), &focus);
        focus.initialize();
        const snow_shot::shortcuts::ShortcutBinding screenshotKey{QStringLiteral("Ctrl+F9")};
        require(shortcuts.setShortcuts(GlobalShortcutAction::Screenshot, {screenshotKey}),
                "configure a screenshot hotkey while fullscreen is focused");
        require(!shortcutInput->registrations.values().contains(screenshotKey),
                "initial fullscreen suppression must leave the screenshot hotkey unregistered");
        int shortcutActivations = 0;
        QObject::connect(&shortcuts, &GlobalShortcutManager::activated, &shortcuts,
                         [&shortcutActivations](GlobalShortcutAction action) {
                             shortcutActivations += action == GlobalShortcutAction::Screenshot;
                         });
        mouse.setCaptureAvailable(true);
        mouse.initialize();
        const GlobalMouseInput press{InputKind::Press,
                                     {10, 20},
                                     Qt::LeftButton,
#ifdef Q_OS_MACOS
                                     GlobalMouseModifier::Command};
#else
                                     GlobalMouseModifier::Super};
#endif
        const auto requireMouseActivation = [&](bool enabled) {
            GlobalMouseGesture gesture;
            const auto result = gesture.handle(press, mouseInput->configuration);
            require(result.consumed == enabled && result.event.has_value() == enabled &&
                        (!result.event || result.event->action == Action::ScreenshotCopy),
                    "configured mouse gestures respect the effective mouse pause");
        };
        requireMouseActivation(true);
        int lastScreenshotRegistrationId = 0;
        for (const bool enabled : {false, true}) {
            shortcuts.setGlobalShortcutsEnabled(enabled);
            for (const bool suppressFullscreen : {false, true}) {
                require(store.setValue(fullscreenKey, suppressFullscreen),
                        "fullscreen suppression changes must persist");
                for (const bool focusedFullscreen : {false, true}) {
                    fullscreen = focusedFullscreen;
                    focus.refresh();
                    const bool expectedRegistered = enabled && !(suppressFullscreen && fullscreen);
                    const int registrationId = shortcutInput->registrations.key(screenshotKey);
                    require((registrationId != 0) == expectedRegistered,
                            "hotkey suppression must release and restore the native binding");
                    const int previousActivations = shortcutActivations;
                    if (registrationId != 0) {
                        if (lastScreenshotRegistrationId != 0 &&
                            lastScreenshotRegistrationId != registrationId) {
                            shortcutInput->handler(lastScreenshotRegistrationId);
                            require(shortcutActivations == previousActivations,
                                    "restoring a hotkey must not reactivate its released ID");
                        }
                        shortcutInput->handler(registrationId);
                        lastScreenshotRegistrationId = registrationId;
                    } else {
                        shortcutInput->handler(lastScreenshotRegistrationId);
                    }
                    require(shortcutActivations - previousActivations ==
                                static_cast<int>(expectedRegistered),
                            "global hotkeys must obey manual and fullscreen suppression");
                    requireMouseActivation(true);
                }
            }
        }
        require(store.setValue(fullscreenKey, true), "enable automatic disabling");
        const auto shortcutsScope = QStringLiteral("global_shortcuts");
        const auto mouseScope = QStringLiteral("global_mouse");
        auto* poll = monitor.findChild<QTimer*>(QStringLiteral("focusedWindowPoll"));
        for (const auto& scope :
             {QStringList{}, QStringList{shortcutsScope}, QStringList{mouseScope},
              QStringList{shortcutsScope, mouseScope}}) {
            require(settings.setWindowDisableScope(scope), "change the scope in fullscreen");
            require(poll && poll->isActive() == !scope.isEmpty() &&
                        observer.isNull() == scope.isEmpty(),
                    "either selected input requires observation and an empty scope stops it");
            if (observer) {
                fullscreen = false;
                observer->foregroundChanged();
                QCoreApplication::processEvents();
                requireMouseActivation(true);
                require(shortcutInput->registrations.values().contains(screenshotKey),
                        "leaving fullscreen restores both inputs");
                fullscreen = true;
                observer->foregroundChanged();
                QCoreApplication::processEvents();
            }
            require(shortcutInput->registrations.values().contains(screenshotKey) ==
                        !scope.contains(shortcutsScope),
                    "global shortcut registration follows the selected fullscreen scope");
            requireMouseActivation(!scope.contains(mouseScope));
        }
        mouse.beginButtonDrag(Action::ScreenshotCopy);
        require(mouseInput->buttonDrags == 1, "fullscreen pause allows settings-button drags");
        require(settings.setFullscreenWindowFilter(QStringLiteral("game_windows")),
                "switch to game-only filtering while the same window is focused");
        requireMouseActivation(true);
        require(shortcutInput->registrations.values().contains(screenshotKey),
                "the game filter restores shortcuts for a non-game window");

#ifdef Q_OS_WIN
        const QString editor = QStringLiteral("C:/Work/Editor.exe");
#else
        const QString editor = QStringLiteral("/Applications/Editor.app");
#endif
        focusedApp = snow_shot::platform::applicationPathKey(editor);
        fullscreen = false;
        require(settings.setFullscreenWindowFilter(QStringLiteral("none")) && !observer &&
                    !poll->isActive(),
                "no active rules release the observer and stop polling");
        require(settings.setSpecificApps({editor}) && observer && poll->isActive(),
                "adding an app activates monitoring without a fullscreen filter");
        for (const auto& scope : {QStringList{mouseScope}, QStringList{shortcutsScope},
                                  QStringList{shortcutsScope, mouseScope}}) {
            require(settings.setWindowDisableScope(scope), "update the shared app scope");
            requireMouseActivation(!scope.contains(mouseScope));
            require(shortcutInput->registrations.values().contains(screenshotKey) ==
                        !scope.contains(shortcutsScope),
                    "a listed windowed app disables only the chosen inputs");
        }
        int begins = 0;
        const auto connection = QObject::connect(&mouse, &GlobalMouseManager::dragEvent, &mouse,
                                                 [&](const GlobalMouseDragEvent& event) {
                                                     if (event.kind == EventKind::Begin)
                                                         ++begins;
                                                 });
        for (const auto& scope :
             {QStringList{mouseScope}, QStringList{shortcutsScope, mouseScope}}) {
            require(settings.setWindowDisableScope(scope), "configure the mouse race scope");
            focusedApp.clear();
            observer->foregroundChanged();
            QCoreApplication::processEvents();
            requireMouseActivation(true);
            if (!scope.contains(shortcutsScope)) {
                const int before = samples;
                shortcutInput->handler(shortcutInput->registrations.key(screenshotKey));
                require(samples == before,
                        "mouse-only rules do not inspect on keyboard activation");
            }
            // A worker may still be using a copy made before the focus notification.
            const auto previous = mouseInput->configuration;
            GlobalMouseGesture gesture;
            focusedApp = snow_shot::platform::applicationPathKey(editor);
            observer->foregroundChanged();
            const auto denied = gesture.handle(press, previous);
            require(!denied.consumed && !denied.event,
                    "a pending focus check cannot swallow a new press");
            QCoreApplication::processEvents();
            require(!gesture.handle(press, previous).consumed && begins == 0,
                    "old worker configurations stay gated while the application is listed");
            focusedApp.clear();
            focus.refresh();
            const auto queued = gesture.handle(press, mouseInput->configuration);
            require(queued.consumed && queued.event, "a confirmed non-match can begin a gesture");
            mouseInput->cancelled = 0;
            mouseInput->handler(*queued.event);
            focusedApp = snow_shot::platform::applicationPathKey(editor);
            QCoreApplication::processEvents();
            require(!begins && mouseInput->cancelled == queued.event->id,
                    "a queued begin checks for an unannounced focus change before delivery");
            gesture.cancel(queued.event->id);
            require(
                gesture.handle({InputKind::Release, {10, 20}, Qt::LeftButton}, previous).consumed,
                "declining a queued begin still drains its matching release");
        }
        focusedApp.clear();
        focus.refresh();
        stale = true;
        focus.refresh();
        requireMouseActivation(false);
        stale = false;
        focus.refresh();
        requireMouseActivation(true);
        QObject::disconnect(connection);
        require(settings.setSpecificApps({}) && !observer && !poll->isActive() &&
                    shortcutInput->registrations.values().contains(screenshotKey),
                "removing the last matching app immediately restores shortcuts");
        requireMouseActivation(true);
        focusedApp.clear();
        fullscreen = true;
        require(settings.setFullscreenWindowFilter(QStringLiteral("game_windows")) && observer,
                "restoring a fullscreen filter resumes observation");

        GlobalMouseGesture inProgress;
        require(inProgress.handle(press, mouseInput->configuration).event.has_value(),
                "begin a gesture before entering a matching fullscreen window");
        fullscreenGame = true;
        observer->foregroundChanged();
        QCoreApplication::processEvents();
        requireMouseActivation(false);
        const auto finished = inProgress.handle({InputKind::Release, {15, 25}, Qt::LeftButton},
                                                mouseInput->configuration);
        require(finished.consumed && finished.event && finished.event->kind == EventKind::Finish,
                "the mouse pause lets an in-flight gesture finish its claimed input pair");
        mouse.setGlobalMouseEnabled(false);
        mouse.setGlobalMouseEnabled(true);
        requireMouseActivation(false);
        mouse.setGlobalMouseEnabled(false);
        fullscreenGame = false;
        observer->foregroundChanged();
        QCoreApplication::processEvents();
        requireMouseActivation(false);
        mouse.beginButtonDrag(Action::ScreenshotCopy);
        require(mouseInput->buttonDrags == 2, "manual pause allows settings-button drags");
        mouse.setGlobalMouseEnabled(true);
        requireMouseActivation(true);
        fullscreenGame = true;
        focus.refresh();
        requireMouseActivation(false);
        const int before = mouseInput->configurations;
        const auto copyKey = QStringLiteral("global_mouse/screenshot_copy");
        const auto copy = store.value(copyKey);
        require(store.setCloudSyncState({}, {{fullscreenKey, false}, {copyKey, QJsonObject{}}}) &&
                    mouseInput->configurations == before + 1,
                "releasing suppression must apply the final mouse bindings in one update");
        requireMouseActivation(false);
        require(store.setValue(copyKey, copy), "restore the mouse binding");
        requireMouseActivation(true);
        mouse.setCaptureAvailable(false);
        GlobalMouseGesture gesture;
        require(!gesture
                     .handle({InputKind::Press,
                              {},
                              Qt::LeftButton,
#ifdef Q_OS_MACOS
                              GlobalMouseModifier::Command},
#else
                              GlobalMouseModifier::Super},
#endif
                             mouseInput->configuration)
                     .event,
                "busy capture must still block mouse activation");
    }
    storage.shutdown();
}

void importedGlobalMouseConflictsUseActionPriority() {
    QTemporaryDir temporary;
    require(temporary.isValid(), "gesture conflict test requires temporary storage");
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    static_cast<void>(
        storage.initialize({temporary.filePath(QStringLiteral("bin")), temporary.path()}));
    require(storage.isInitialized(), "gesture conflict storage must initialize");
    auto& store = storage.configuration();
    const auto copy = QStringLiteral("global_mouse/screenshot_copy");
    const auto recording = QStringLiteral("global_mouse/screen_recording");
    const QJsonObject shared{{QStringLiteral("activation_key"), QStringLiteral("shift")},
                             {QStringLiteral("mouse_button"), QStringLiteral("left_drag")}};
    require(store.setValue(recording, shared), "assign a gesture to screen recording");
    auto backend = std::make_unique<FakeBackend>();
    auto* input = backend.get();
    GlobalMouseManager manager(std::move(backend));
    manager.setCaptureAvailable(true);
    manager.initialize();
    const auto requireOwner = [input](Action expected) {
        GlobalMouseGesture gesture;
        const auto press =
            gesture.handle({InputKind::Press, {}, Qt::LeftButton, GlobalMouseModifier::Shift},
                           input->configuration);
        require(press.event && press.event->action == expected,
                "only the first configured action may handle a shared gesture");
    };
    requireOwner(Action::ScreenRecording);
    require(!store.setValue(copy, shared, snow_shot::storage::ConfigurationWriteOrigin::Reset),
            "a rejected reset must not take the recording gesture");
    requireOwner(Action::ScreenRecording);
    require(store.applySnapshot({{copy, shared}, {recording, shared}}),
            "import a profile with two actions sharing the same gesture");
    requireOwner(Action::ScreenshotCopy);
    require(store.setValue(copy, QJsonObject{}) && store.value(recording) == shared,
            "clearing the winner must preserve the other binding");
    requireOwner(Action::ScreenRecording);
    manager.shutdown();
    storage.shutdown();
}

void managerLoadsLiveSettingsAndCoalescesOnlyMovement() {
    QTemporaryDir temporary;
    require(temporary.isValid(), "test storage directory must be available");
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    static_cast<void>(
        storage.initialize({temporary.filePath(QStringLiteral("bin")), temporary.path()}));
    require(storage.isInitialized(), "test storage must initialize");
    auto backend = std::make_unique<FakeBackend>();
    auto* input = backend.get();
    GlobalMouseManager manager(std::move(backend));
    manager.setCaptureAvailable(true);
    manager.initialize();
    manager.initialize();
#ifdef Q_OS_MACOS
    require(input->starts == 1 && input->configuration.bindings.isEmpty(),
            "macOS initialization must be idempotent with no default mouse bindings");
#else
    require(input->starts == 1 && input->configuration.bindings.size() == 3,
            "initialization must be idempotent and load three default bindings");
    const std::array defaultActions{Action::ScreenshotCopy, Action::ScreenshotPinToScreen,
                                    Action::ScreenshotOcr};
    const std::array defaultButtons{Qt::LeftButton, Qt::MiddleButton, Qt::RightButton};
    for (qsizetype index = 0; index < 3; ++index) {
        const auto& binding = input->configuration.bindings[index];
        require(binding.action == defaultActions.at(static_cast<std::size_t>(index)) &&
                    binding.modifiers == GlobalMouseModifier::Super &&
                    binding.button == defaultButtons.at(static_cast<std::size_t>(index)),
                "default bindings must reach the backend as Windows plus left, middle, and right");
    }
#endif
    for (const auto* key : {"global_mouse/screenshot_copy", "global_mouse/screenshot_fixed",
                            "global_mouse/screenshot_ocr"}) {
        require(storage.configuration().setValue(QString::fromLatin1(key), QJsonObject{}),
                "explicitly clearing a default must be accepted");
    }
    manager.beginButtonDrag(Action::Screenshot);
    require(input->buttonDrags == 1 && input->buttonAction == Action::Screenshot,
            "direct button drags must work with unset bindings");
    manager.setCaptureAvailable(false);
    manager.beginButtonDrag(Action::ScreenshotPinToScreen);
    require(input->buttonDrags == 1, "busy capture must reject a direct button drag");
    manager.setRadialMenuAvailable(true);
    manager.beginButtonDrag(Action::RadialMenu);
    require(input->buttonDrags == 2 && input->buttonAction == Action::RadialMenu,
            "the settings radial gesture works while capture is busy");
    const GlobalMouseConfiguration radialOnly{
        {{Action::RadialMenu, GlobalMouseModifier::Shift, Qt::RightButton},
         {Action::Screenshot, GlobalMouseModifier::Shift, Qt::LeftButton}},
        false,
        true};
    GlobalMouseGesture gesture;
    require(!gesture.handle({InputKind::Press, {}, Qt::LeftButton, GlobalMouseModifier::Shift},
                            radialOnly)
                    .consumed &&
                gesture
                    .handle({InputKind::Press, {}, Qt::RightButton, GlobalMouseModifier::Shift},
                            radialOnly)
                    .consumed,
            "capture availability gates only screenshot gestures");
    manager.setRadialMenuAvailable(false);
    manager.setCaptureAvailable(true);
    auto& store = storage.configuration();
    require(store.setValue(
                QStringLiteral("global_mouse/screenshot"),
                QJsonObject{{QStringLiteral("activation_key"), QStringLiteral("shift")},
                            {QStringLiteral("mouse_button"), QStringLiteral("left_drag")}}) &&
                input->configuration.bindings.size() == 1 &&
                input->configuration.bindings.first().action == Action::Screenshot,
            "plain screenshot bindings must reach the native backend immediately");
    require(store.setValue(QStringLiteral("global_mouse/screenshot"), QJsonObject{}),
            "plain screenshot bindings must be clearable");
    require(store.setValue(
                QStringLiteral("global_mouse/screenshot_ocr_copy"),
                QJsonObject{{QStringLiteral("activation_key"), QStringLiteral("shift")},
                            {QStringLiteral("mouse_button"), QStringLiteral("right_drag")}}) &&
                input->configuration.bindings.size() == 1 &&
                input->configuration.bindings.first().action == Action::ScreenshotOcrCopy,
            "copy after recognition bindings must reach the native backend immediately");
    require(store.setValue(QStringLiteral("global_mouse/screenshot_ocr_copy"), QJsonObject{}),
            "copy after recognition bindings must be clearable");
    require(
        store.setValue(QStringLiteral("global_mouse/screenshot_quick_save"),
                       QJsonObject{{QStringLiteral("activation_key"), QStringLiteral("shift")},
                                   {QStringLiteral("mouse_button"), QStringLiteral("wheel_drag")}}),
        "test combination must persist");
    require(input->configuration.bindings.size() == 1 &&
                input->configuration.bindings[0].action == Action::ScreenshotQuickSave,
            "committed settings must update the backend immediately");
    require(
        store.setValue(QStringLiteral("global_mouse/screenshot_quick_save"),
                       QJsonObject{{QStringLiteral("activation_key"),
#ifdef Q_OS_MACOS
                                    QJsonArray{QStringLiteral("control"), QStringLiteral("shift")}},
#else
                                    QJsonArray{QStringLiteral("ctrl"), QStringLiteral("shift")}},
#endif
                                   {QStringLiteral("mouse_button"), QStringLiteral("wheel_drag")}}),
        "multiple activation keys must persist");
    require(input->configuration.bindings[0].modifiers ==
#ifdef Q_OS_MACOS
                (GlobalMouseModifier::Control | GlobalMouseModifier::Shift),
#else
                (GlobalMouseModifier::Control | GlobalMouseModifier::Shift),
#endif
            "all persisted activation keys must reach the native backend");
    require(store.setValue(
                QStringLiteral("global_mouse/screen_recording"),
#ifdef Q_OS_MACOS
                QJsonObject {
                    {QStringLiteral("activation_key"), QJsonArray{QStringLiteral("option")}},
#else
                QJsonObject{{QStringLiteral("activation_key"), QJsonArray{QStringLiteral("alt")}},
#endif
                        {
                        QStringLiteral("mouse_button"), QStringLiteral("left_drag")
                    }
                }),
            "screen recording combination must persist");
    require(input->configuration.bindings.size() == 2 &&
                input->configuration.bindings.last().action == Action::ScreenRecording &&
                input->configuration.bindings.last().modifiers == GlobalMouseModifier::Alt &&
                input->configuration.bindings.last().button == Qt::LeftButton,
            "screen recording settings must reach the native backend immediately");
    manager.setCaptureAvailable(false);
    require(!input->configuration.captureAvailable,
            "capture availability must reach the native backend");
    QVector<GlobalMouseDragEvent> delivered;
    QObject::connect(&manager, &GlobalMouseManager::dragEvent, &manager,
                     [&delivered](const auto& event) { delivered.push_back(event); });
    int failures = 0;
    QObject::connect(&manager, &GlobalMouseManager::operationFailed, &manager,
                     [&failures](const QString&) { ++failures; });
    input->handler({EventKind::Begin, 7, Action::ScreenshotQuickSave, {10, 20}});
    for (int i = 0; i < 1000; ++i) {
        input->handler({EventKind::Update, 7, Action::ScreenshotQuickSave, QPoint(i, 25)});
    }
    input->handler({EventKind::Finish, 7, Action::ScreenshotQuickSave, {1100, 30}});
    input->failure(123);
    QCoreApplication::processEvents();
    require(delivered.size() == 2 && delivered[0].position == QPoint(10, 20) &&
                delivered[1].kind == EventKind::Finish && delivered[1].position == QPoint(1100, 30),
            "the exact release must supersede movement not yet presented");
    require(failures == 1, "backend failure must notify the application");
    manager.cancelGesture(7);
    require(input->cancelled == 7, "capture cancellation must reach native gesture ownership");
    require(store.setValue(QStringLiteral("global_mouse/screenshot_quick_save"), QJsonObject{}),
            "reset must persist");
    require(store.setValue(QStringLiteral("global_mouse/screen_recording"), QJsonObject{}),
            "screen recording reset must persist");
    require(input->configuration.bindings.isEmpty(), "reset must remove runtime bindings");
    input->handler({EventKind::Begin, 8, Action::ScreenshotCopy, {}});
    manager.shutdown();
    QCoreApplication::processEvents();
    require(input->stops == 1 && delivered.size() == 2, "shutdown must discard queued input");
    storage.shutdown();
}

void verifyQueuedScreenshotInput(GlobalMouseManager& manager, FakeBackend& input) {
    QVector<GlobalMouseDragEvent> delivered;
    int requests = 0;
    QObject observer;
    QObject::connect(&manager, &GlobalMouseManager::dragEvent, &observer,
                     [&](const auto& event) { delivered.push_back(event); });
    QObject::connect(&manager, &GlobalMouseManager::dragUpdatePending, &observer,
                     [&] { ++requests; });
    const auto drain = [&] { QCoreApplication::sendPostedEvents(&manager); };
    input.handler({EventKind::Begin, 41, Action::ScreenshotCopy, {}});
    input.handler({EventKind::Cancel, 41, Action::ScreenshotCopy, {}});
    input.handler({EventKind::Begin, 42, Action::ScreenshotCopy, {1, 2}});
    input.handler({EventKind::Finish, 42, Action::ScreenshotCopy, {7, 8}});
    drain();
    require(delivered.size() == 2 && delivered.front().kind == EventKind::Begin &&
                delivered.front().id == 42 && delivered.back().kind == EventKind::Finish &&
                delivered.back().position == QPoint(7, 8),
            "a canceled press must leave its queued wake available for the next short drag");
    manager.cancelGesture(42);
    delivered.clear();
    for (bool released : {false, true}) {
        input.handler({EventKind::Begin, 43, Action::ScreenshotCopy, {1, 2}});
        input.handler({EventKind::Update, 43, Action::ScreenshotCopy, {3, 4}});
        if (released)
            input.handler({EventKind::Finish, 43, Action::ScreenshotCopy, {5, 6}});
        input.handler({EventKind::Cancel, 43, Action::ScreenshotCopy, {}});
        drain();
        require(delivered.isEmpty() && requests == 0,
                "Escape before delivery must skip the entire unstarted capture");
    }
    // Post ordinary work first to exercise the priority of the actual Qt wake.
    // Release replaces an unread move while its wake is already queued.
    qsizetype deliveredAtOrdinaryWork = -1;
    const auto queueWork = [&] {
        QMetaObject::invokeMethod(
            &manager, [&] { deliveredAtOrdinaryWork = delivered.size(); }, Qt::QueuedConnection);
    };
    queueWork();
    input.handler({EventKind::Begin, 44, Action::ScreenshotCopy, {1, 2}});
    drain();
    require(deliveredAtOrdinaryWork == 1 && delivered.front().kind == EventKind::Begin,
            "capture admission must precede ordinary queued work");
    queueWork();
    input.handler({EventKind::Update, 44, Action::ScreenshotCopy, {3, 4}});
    input.handler({EventKind::Finish, 44, Action::ScreenshotCopy, {5, 6}});
    drain();
    require(deliveredAtOrdinaryWork == 2 && delivered.size() == 2 &&
                delivered.back().kind == EventKind::Finish &&
                delivered.back().position == QPoint(5, 6) && requests == 0,
            "an unread move must retain priority and deliver the exact release");
    manager.cancelGesture(44);
}

void verifyMixedGesturePriority(GlobalMouseManager& manager, FakeBackend& input) {
    const GlobalMouseConfiguration bindings{
        {{Action::RadialMenu, {}, Qt::LeftButton}, {Action::ScreenshotCopy, {}, Qt::RightButton}},
        true,
        true};
    GlobalMouseGesture gesture;
    const auto send = [&](InputKind kind, Qt::MouseButton button) {
        const auto result = gesture.handle({kind, {10, 12}, button}, bindings);
        if (result.event)
            input.handler(*result.event);
    };
    const auto cancel = [&](Qt::MouseButton button) {
        send(InputKind::Press, button);
        send(InputKind::Cancel, Qt::NoButton);
        send(InputKind::Release, button);
    };
    QVector<GlobalMouseDragEvent> delivered;
    QObject observer;
    QObject::connect(&manager, &GlobalMouseManager::dragEvent, &observer,
                     [&](const auto& event) { delivered.push_back(event); });
    qsizetype beforeWork = -1;
    const auto queueWork = [&] {
        delivered.clear();
        beforeWork = -1;
        QMetaObject::invokeMethod(
            &manager, [&] { beforeWork = delivered.size(); }, Qt::QueuedConnection);
    };
    const auto drain = [&] { QCoreApplication::sendPostedEvents(&manager); };

    queueWork();
    cancel(Qt::LeftButton);
    send(InputKind::Press, Qt::RightButton);
    send(InputKind::Release, Qt::RightButton);
    drain();
    require(beforeWork == 4 && delivered.size() == 4 && delivered[0].action == Action::RadialMenu &&
                delivered[0].kind == EventKind::Begin && delivered[1].kind == EventKind::Cancel &&
                delivered[1].id == delivered[0].id &&
                delivered[2].action == Action::ScreenshotCopy &&
                delivered[2].kind == EventKind::Begin && delivered[3].kind == EventKind::Finish &&
                delivered[3].id == delivered[2].id,
            "a capture must promote the ordered batch without passing an earlier menu cancel");
    gesture.cancel(delivered.last().id);
    manager.cancelGesture(delivered.last().id);

    queueWork();
    cancel(Qt::RightButton);
    send(InputKind::Press, Qt::LeftButton);
    send(InputKind::Release, Qt::LeftButton);
    drain();
    require(beforeWork == 0 && delivered.size() == 2 &&
                delivered.front().action == Action::RadialMenu &&
                delivered.front().kind == EventKind::Begin &&
                delivered.last().kind == EventKind::Finish,
            "a canceled capture's high-priority wake must leave a later menu at normal priority");
    gesture.cancel(delivered.last().id);
    manager.cancelGesture(delivered.last().id);

    queueWork();
    cancel(Qt::LeftButton);
    cancel(Qt::RightButton);
    drain();
    require(beforeWork == 0 && delivered.size() == 2 &&
                delivered.front().action == Action::RadialMenu &&
                delivered.last().kind == EventKind::Cancel,
            "canceling a promotion must restore the original menu wake without duplicate delivery");

    // A capture that has already started still needs its high-priority Cancel.
    // Once consumed, any following menu must wait for ordinary work again.
    send(InputKind::Press, Qt::RightButton);
    drain();
    const quint64 captureId = delivered.last().id;
    queueWork();
    send(InputKind::Cancel, Qt::NoButton);
    send(InputKind::Release, Qt::RightButton);
    send(InputKind::Press, Qt::LeftButton);
    drain();
    drain(); // The first dispatch can post a new normal-priority wake.
    require(beforeWork == 1 && delivered.size() == 2 && delivered.front().id == captureId &&
                delivered.front().kind == EventKind::Cancel &&
                delivered.last().action == Action::RadialMenu &&
                delivered.last().kind == EventKind::Begin,
            "an admitted cancellation must not lend its priority to the next menu");
    manager.cancelGesture(delivered.last().id);
}

void managerPacesSustainedMovementAndDeliversTerminalEventsImmediately() {
    QTemporaryDir temporary;
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    static_cast<void>(
        storage.initialize({temporary.filePath(QStringLiteral("bin")), temporary.path()}));
    require(storage.isInitialized(), "paced delivery test storage must initialize");
    {
        auto backend = std::make_unique<FakeBackend>();
        auto* input = backend.get();
        GlobalMouseManager manager(std::move(backend));
        manager.initialize();
        verifyQueuedScreenshotInput(manager, *input);
        verifyMixedGesturePriority(manager, *input);
        QVector<GlobalMouseDragEvent> delivered;
        int requests = 0;
        QObject::connect(&manager, &GlobalMouseManager::dragEvent, &manager,
                         [&](const auto& event) { delivered.push_back(event); });
        QObject::connect(&manager, &GlobalMouseManager::dragUpdatePending, &manager,
                         [&](quint64, QPointF) { ++requests; });
        const auto drain = [&] { QCoreApplication::sendPostedEvents(&manager); };
        input->handler({EventKind::Begin, 42, Action::RadialMenu, {0, 0}});
        drain();
        input->handler({EventKind::Update, 42, Action::RadialMenu, {20, 20}});
        input->handler({EventKind::Update, 42, Action::RadialMenu, {50, 20}});
        drain();
        require(delivered.size() == 2 && delivered.back().position == QPoint(50, 20) &&
                    requests == 0,
                "radial hover coalesces without waiting for a screenshot presenter");
        input->handler({EventKind::Finish, 42, Action::RadialMenu, {70, 30}});
        drain();
        require(delivered.back().kind == EventKind::Finish &&
                    delivered.back().position == QPoint(70, 30),
                "radial release delivers the native endpoint");
        manager.cancelGesture(42);
        delivered.clear();
        input->handler({EventKind::Begin, 1, Action::ScreenshotCopy, {10, 20}});
        drain();
        for (int frame = 0; frame < 3; ++frame) {
            for (int x = 0; x < 1000; ++x) {
                input->handler({EventKind::Update, 1, Action::ScreenshotCopy, QPoint(x, frame)});
                drain();
            }
            require(delivered.size() == frame + 1 && requests == frame + 1,
                    "an input burst should request exactly one presenter frame");
            manager.deliverPendingDrag(1);
            require(delivered.back().position == QPoint(999, frame),
                    "the display deadline should consume the newest native position");
        }
        input->handler({EventKind::Update, 1, Action::ScreenshotCopy, {1001, 4}});
        drain();
        input->handler({EventKind::Finish, 1, Action::ScreenshotCopy, {1002, 5}});
        manager.deliverPendingDrag(1);
        drain();
        require(delivered.size() == 5 && delivered.back().kind == EventKind::Finish &&
                    delivered.back().position == QPoint(1002, 5),
                "release must supersede pending movement and bypass the frame");
        input->handler({EventKind::Cancel, 1, Action::ScreenshotCopy, {}});
        drain();
        require(delivered.size() == 6 && delivered.back().kind == EventKind::Cancel,
                "release remains cancellable until the capture acknowledges it");
        manager.cancelGesture(1);
        input->handler({EventKind::Cancel, 1, Action::ScreenshotCopy, {}});
        drain();
        require(delivered.size() == 6, "stale cancellation after acknowledgement");
        input->handler({EventKind::Begin, 2, Action::ScreenshotCopy, {}});
        drain();
        input->handler({EventKind::Update, 2, Action::ScreenshotCopy, {5, 5}});
        input->handler({EventKind::Cancel, 2, Action::ScreenshotCopy, {}});
        drain();
        require(delivered.size() == 8 && delivered.back().kind == EventKind::Cancel,
                "cancel must supersede unread movement");
        input->handler({EventKind::Begin, 3, Action::ScreenshotCopy, {}});
        drain();
        input->handler({EventKind::Update, 3, Action::ScreenshotCopy, {7, 7}});
        manager.cancelGesture(3);
        drain();
        manager.deliverPendingDrag(3);
        require(delivered.back().kind == EventKind::Begin, "cancel must discard unread motion");

        for (const auto kind : {EventKind::Update, EventKind::Finish, EventKind::Cancel}) {
            input->handler({EventKind::Begin, 10, Action::ScreenshotCopy, {1, 1}});
            drain();
            input->handler({EventKind::Update, 10, Action::ScreenshotCopy, {40, 30}});
            if (kind != EventKind::Update)
                input->handler({EventKind::Finish, 10, Action::ScreenshotCopy, {42, 32}});
            if (kind == EventKind::Cancel)
                input->handler({EventKind::Cancel, 10, Action::ScreenshotCopy, {}});
            const auto beforeReveal = delivered.size();
            manager.deliverPendingDrag(10, true);
            drain();
            require(delivered.size() == beforeReveal + 1 && delivered.back().kind == kind &&
                        (kind != EventKind::Finish || delivered.back().position == QPoint(42, 32)),
                    "reveal must drain the ordered endpoint or cancellation exactly once");
            manager.cancelGesture(10);
        }
        const auto oldHandler = input->handler;
        const auto oldFailure = input->failure;
        int failures = 0;
        QObject::connect(&manager, &GlobalMouseManager::operationFailed, &manager,
                         [&failures](const QString&) { ++failures; });
        oldHandler({EventKind::Begin, 4, Action::ScreenshotCopy, {}});
        oldFailure(1);
        manager.shutdown();
        manager.initialize();
        const auto count = delivered.size();
        oldHandler({EventKind::Update, 4, Action::ScreenshotCopy, {9, 9}});
        input->handler({EventKind::Begin, 5, Action::ScreenshotCopy, {11, 11}});
        drain();
        require(delivered.size() == count + 1 && delivered.back().id == 5 && failures == 0,
                "restart must reject stale input and failure callbacks without losing new input");

        QObject::connect(&manager, &GlobalMouseManager::dragEvent, &manager,
                         [&](const auto& event) {
                             if (event.id == 6 && event.kind == EventKind::Begin) {
                                 manager.shutdown();
                                 manager.initialize();
                             }
                         });
        input->handler({EventKind::Begin, 6, Action::ScreenshotCopy, {}});
        input->handler({EventKind::Finish, 6, Action::ScreenshotCopy, {20, 20}});
        drain();
        require(delivered.back().id == 6 && delivered.back().kind == EventKind::Cancel,
                "reentrant restart must stop delivery of the old gesture");
        input->handler({EventKind::Begin, 7, Action::ScreenshotCopy, {}});
        drain();
        input->handler({EventKind::Update, 7, Action::ScreenshotCopy, {1, 1}});
        manager.deliverPendingDrag(7);
        const int beforeWake = requests;
        drain();
        require(requests == beforeWake && delivered.back().position == QPoint(1, 1),
                "sampling before the queued wake must retire that wake");
        input->handler({EventKind::Finish, 7, Action::ScreenshotCopy, {4, 4}});
        drain();
        const auto countAfterRelease = delivered.size();
        input->handler({EventKind::Update, 7, Action::ScreenshotCopy, {5, 5}});
        drain();
        manager.deliverPendingDrag(7);
        input->handler({EventKind::Cancel, 7, Action::ScreenshotCopy, {}});
        manager.cancelGesture(7);
        drain();
        require(delivered.size() == countAfterRelease && requests == beforeWake,
                "completed gestures must discard stale movement and cancellation");
    }
    storage.shutdown();
}
void managerPermissionCallbacksAreRestartSafe() {
    QTemporaryDir temporary;
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    static_cast<void>(
        storage.initialize({temporary.filePath(QStringLiteral("bin")), temporary.path()}));
    auto backend = std::make_unique<FakeBackend>();
    auto* input = backend.get();
    GlobalMouseManager manager(std::move(backend));
    int failures = 0;
    QObject::connect(&manager, &GlobalMouseManager::operationFailed, &manager,
                     [&](const QString& message) {
                         require(!message.isEmpty(), "permission failure is actionable");
                         ++failures;
                     });
    manager.initialize();
    const auto stale = input->stateHandler;
    input->stateHandler({GlobalMousePermissionState::Status::ListenRequired});
    QCoreApplication::processEvents();
    require(failures == 1 && manager.permissionState().status ==
                                 GlobalMousePermissionState::Status::ListenRequired,
            "startup permission failure must reach both settings and tray subscribers");
    manager.shutdown();
    manager.initialize();
    stale({GlobalMousePermissionState::Status::Unavailable});
    QCoreApplication::processEvents();
    require(failures == 1 &&
                manager.permissionState().status == GlobalMousePermissionState::Status::Ready,
            "stale permission callbacks must not overwrite a restarted backend");
    manager.shutdown();
    storage.shutdown();
}

} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    if (app.arguments().contains(QStringLiteral("--native-hook-smoke"))) {
#ifdef Q_OS_WIN
        require(QGuiApplication::platformName() == QStringLiteral("windows"),
                "native smoke test requires the Windows platform");
        auto backend = createGlobalMouseBackend();
        backend->configure({});
        std::atomic_int failures = 0;
        for (int iteration = 0; iteration < 2; ++iteration) {
            backend->start([](const GlobalMouseDragEvent&) {},
                           [&failures](quint32) { ++failures; });
            backend->stop();
        }
        require(failures == 0, "Windows hooks must install and shut down cleanly");
        return 0;
#else
        require(false, "native smoke test is unsupported on this platform");
#endif
    }
    managerPermissionCallbacksAreRestartSafe();
    everyCombinationMatchesExactlyAndLatchesItsAction();
#ifdef Q_OS_WIN
    globalMouseNativeActivationKeyTests();
    globalMouseNativePerformanceTests();
    globalMouseNativeStopFromWorkerThreadTests();
#endif
    multipleKeysMustBeHeldTogetherOnlyAtActivation();
    directButtonDragPreservesQtInputAndLatchesAction();
    suppressionAndCancellationPreserveInputPairs();
    selectionRetainsThePhysicalAnchorUntilReady();
    fullscreenSuppressionRespectsInputScope();
    importedGlobalMouseConflictsUseActionPriority();
    managerLoadsLiveSettingsAndCoalescesOnlyMovement();
    managerPacesSustainedMovementAndDeliversTerminalEventsImmediately();
    return 0;
}
